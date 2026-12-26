// CP.1: the audio CPU of a saved project with live notes held, as the window plays it (the computer keyboard into its
// armed track, transport stopped), headless: the engine's own work on this thread (parallel units off unless
// --parallel), no device. Prints % of one core (wall time of the blocks / their audio time) per phase:
//   idle          no notes: also this thread's CPU time, collect()'s share (the main thread's work in the app) and the
//                 dearest single call of each; PQ_BENCH_IDLE_TRACE=1: then 24 seconds one by one (what falls asleep late)
//   held N        N keys held (degrees 0, 7, 4, 5, 2, 9, 11, 12, … of equave 0); SW.J1: also this thread's own CPU
//                 time (QueryThreadCycleTime: not inflated by waits for a core on a busy machine)
//   release +k s  the seconds after the keys are let go (how long the voices and tails keep running); CP.4: with the
//                 voices still live, the unit blocks the idle-unit scan skipped and the output's peak in that second
// CP.4: the images and engine blocks are the app's for a device buffer of --block frames (PX.8: 256-frame images and
// engine blocks for 512; PQ_ENGINE_BLOCK caps the engine block as in the app).
// PQ_BENCH_SAMPLE=<file> (CX.1): the held phase also runs a sampling profile of this thread (pq_bench_sampler.h; resolve
// with build/<preset>/bench/pq_bench_patch_cpu.map: tools/bench/symbolize_samples.py), outside its timing; CP.3: and
// 2 s of the release tail after the release phases ("release tail").
// The live keys reach a track that listens (armed, or monitor In): a ticket project saved unarmed measures nothing held.
// DQ.1a: --play S plays the song instead (the transport from the project's loop start, looping as the project does) for
// S seconds after the idle phase: "playing" (what the control bar's meter shows while the song plays, headless).
// DQ.1b: with it the dearest block (the callback max), the spread of the block costs, where in the bar the dearest
// start (a per-bar spike shows as one phase) and the output's RMS (what played: a silent kit measures nothing); the
// samples are loaded before any phase (faster than real time, a pad whose sample still loads plays silence).
//   --paced: each block waits for its audio time (as a device callback does: the thread sleeps between blocks, its
//   caches go cold) and % is the blocks' own time / audio time: the control bar meter's figure (the callback mean /
//   period); unpaced, the blocks run back to back (hot caches: the engine's work alone).
// SW.J5: --edits N: what an edit costs until it plays, for the first N devices with params (in track order, nested
// ones too): the project opened in a DocumentStore with the link subscribed (its compile thread, debounce and background
// JIT, as the app), the engine running blocks back to back on this thread meanwhile. Per device: a knob edit
// (SetDeviceParam on its first param: the structural compiles and JIT images it caused, which should be none), then the
// device switched off and on again (SetDeviceActive: structural): ms from the dispatch until the compile published its
// program, until its first JIT image was published (the edit plays: a unit on a JIT image keeps it until then, LinkConfig::
// interpretBudget) and until the final (refined) one was, the JIT images built and their compile ms (a cache hit: none).
// OS.1: --loop-os N plays the project with Project::loopOversample = N (1, 2, 4, 8, 16: the A/B of the feedback-loop
// oversampling without editing the file); --steps "a b c" holds those degrees instead of the default order;
// PQ_BENCH_WAV=<file> records another `hold` seconds of the held keys (outside the timing) as a 32-bit float stereo WAV.
// CP.6: --sleep S (with --play): track sleep is on, as in the app (AF.3: Preferences -> Audio -> CPU). The song first plays S
// seconds in real time, in which the policy puts tracks to sleep by its own clock; then the phase "playing" is measured, and each
// track that costs anything is listed: asleep, or why it is not. --sleep-at T,P: the two thresholds (%; default 2,40: the
// app's); --show ID[,ID …]: these tracks are open in a view (the selected one is, in the app): they stay awake. The renders go
// to pq_bench_sleep in the temp folder and are found there by the next run.
// AU1225: --rest S (with --play): the transport stops after the phase and S seconds follow, one line each: what a stopped song
// still costs, its live voices and output peak; then the tracks that still cost anything (a unit that never goes to rest).
// Usage: pq_bench_patch_cpu <project dir> [--notes N] [--block FRAMES] [--hold S] [--release S] [--parallel] [--play S]
//        [--paced] [--sleep S] [--sleep-at T,P] [--show ID,…] [--rest S] [--edits N] [--loop-os N] [--steps "a b …"]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "pq/app/audio_output.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/audibility.h"
#include "pq/document/commands.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq_bench_sampler.h"  // (windows.h)

#include <intrin.h>   // SW.J1: __rdtsc
#include <timeapi.h>  // DQ.1b: --paced

using namespace pq;

namespace {

// SW.J5: --edits (the file comment).
int runEdits(const std::string& dir, uint32_t block, int maxDevices) {
  doc::DocumentStore store;
  if (const Status s = doc::openProject(dir, store); !s.ok()) {
    std::fprintf(stderr, "%s\n", s.error().message.c_str());
    return 3;
  }
  app::LinkConfig c;
  c.sleepAfterMs = 0.0f;
  c.projectDir = dir;
  c.blockFrames = app::deviceImageBlock(block);
  const uint32_t engineBlock = app::deviceEngineBlock(block);
  c.parallelMinMicros = 1000000000u;
  auto made = app::ProjectLink::create(c, store.current());
  if (!made.ok()) {
    std::fprintf(stderr, "%s\n", made.error().message.c_str());
    return 4;
  }
  auto link = std::move(made.value());
  const doc::ListenerId sub = store.subscribe([&](const doc::StoreEvent& e) { link->onDocumentChange(e); });
  (void)link->waitForMetaTables();
  (void)link->waitForSamples(600.0);
  (void)link->waitForJit(600.0);
  DenormalGuard dg;
  std::vector<float> l(engineBlock), r(engineBlock);
  int64_t time = 0;
  auto runBlock = [&] {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, engineBlock, time});
    time += engineBlock;
    link->collect();
  };
  auto jitSettled = [](const app::JitStats& js) {
    return js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages;
  };
  for (int i = 0; i < 200; ++i) runBlock();
  struct Edit {
    double compiledMs = -1.0, firstMs = -1.0, jitMs = -1.0;  // from the dispatch; -1: never (no compile / JIT image)
    uint64_t compiles = 0, wanted = 0, built = 0;
    double compileMs = 0.0;
  };
  // Runs blocks until the edit's compile and JIT images are done (or `settleS` passed without one), from the dispatch.
  auto measure = [&](auto&& dispatch, double settleS) {
    Edit e;
    const uint64_t c0 = link->compilesPublished();
    const app::JitStats j0 = link->jitStats();
    const auto t0 = std::chrono::steady_clock::now();
    if (!dispatch()) return e;
    for (;;) {
      runBlock();
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      const uint64_t cn = link->compilesPublished();
      const app::JitStats js = link->jitStats();
      if (cn > c0 && e.compiledMs < 0.0) e.compiledMs = ms;
      if (js.published > j0.published && e.firstMs < 0.0) e.firstMs = ms;  // (the edit plays: its first JIT image)
      if (js.wanted > j0.wanted && jitSettled(js) && e.jitMs < 0.0) e.jitMs = ms;
      const bool done = (e.compiledMs >= 0.0 && (js.wanted == j0.wanted ? ms > 300.0 : e.jitMs >= 0.0)) || ms > settleS * 1e3;
      if (done) {
        e.compiles = cn - c0;
        e.wanted = js.wanted - j0.wanted;
        e.built = js.built - j0.built + (js.refined - j0.refined);
        e.compileMs = js.totalCompileMs - j0.totalCompileMs;
        return e;
      }
    }
  };
  std::vector<std::pair<doc::DeviceId, std::string>> devices;  // with their first param
  std::vector<std::string> names;
  doc::forEachDevice(*store.current(), [&](const doc::Device& d, const doc::Track& t) {
    if (static_cast<int>(devices.size()) >= maxDevices || d.params.empty() || !d.active) return;
    devices.emplace_back(d.id, d.params.front().name);
    names.push_back(t.name + " / " + (d.name.empty() ? d.patch : d.name));
  });
  std::printf("edits: %zu devices\n", devices.size());
  for (size_t i = 0; i < devices.size(); ++i) {
    const auto [id, param] = devices[i];
    const doc::Device* d = doc::findDevice(*store.current(), id).device;
    double v = 0.5;
    for (const doc::DeviceValue& dv : d->params)
      if (dv.name == param) v = dv.value;
    const double nv = v > 0.5 ? v - 0.1 : v + 0.1;
    const Edit knob = measure([&] { return store.dispatch(doc::SetDeviceParam{id, param, nv}).ok(); }, 1.0);
    (void)store.dispatch(doc::SetDeviceParam{id, param, v});
    const Edit off = measure([&] { return store.dispatch(doc::SetDeviceActive{id, false}).ok(); }, 60.0);
    const Edit on = measure([&] { return store.dispatch(doc::SetDeviceActive{id, true}).ok(); }, 60.0);
    std::printf("%-36.36s knob: %llu compiles %llu JIT | off: compiled %6.1f, first JIT %6.1f, final %6.1f ms (%llu built, %6.1f ms) | "
                "on: compiled %6.1f, first JIT %6.1f, final %6.1f ms (%llu built, %6.1f ms)\n",
                names[i].c_str(), static_cast<unsigned long long>(knob.compiles), static_cast<unsigned long long>(knob.wanted),
                off.compiledMs, off.firstMs, off.jitMs, static_cast<unsigned long long>(off.built), off.compileMs, on.compiledMs,
                on.firstMs, on.jitMs, static_cast<unsigned long long>(on.built), on.compileMs);
  }
  store.unsubscribe(sub);
  return 0;
}

// AQ: where --play starts. Songs often begin at bar 8, and a loop can be off, empty or far from any clip: from there the
// bench timed silence. An enabled loop with a clip that plays in it: its start, looping. Else the first clip that plays
// (active, with notes or a file, on a track that is heard), the loop off. No such clip: found = false.
struct PlayFrom {
  Ticks at = 0;
  bool loop = false, found = false;
};
PlayFrom playFrom(const doc::Project& p) {
  const doc::AudibilityMap heard = doc::computeAudibility(p);
  const doc::LoopRegion& lp = p.loop;
  PlayFrom r;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    const doc::TrackAudibility* a = heard.find(t.id);
    if (a == nullptr || !a->output) return;
    for (const doc::ClipSlot& c : t.clips) {
      if (!c.active() || (c.clip && c.clip->notes.empty())) continue;
      if (lp.enabled && c.start() < lp.end && c.start() + c.length() > lp.start) r.loop = true;
      if (!r.found || c.start() < r.at) r.at = c.start();
      r.found = true;
    }
  });
  if (r.loop) r.at = lp.start;
  return r;
}

// A 32-bit float stereo WAV of the interleaved frames `inter`.
void writeStereoWav(const char* wav, const std::vector<float>& inter, double rate) {
  std::ofstream f(wav, std::ios::binary);
  auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
  auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
  const auto bytes = static_cast<uint32_t>(inter.size() * sizeof(float));
  f.write("RIFF", 4);
  u32(36 + bytes);
  f.write("WAVEfmt ", 8);
  u32(16);
  u16(3);  // IEEE float
  u16(2);
  u32(static_cast<uint32_t>(rate));
  u32(static_cast<uint32_t>(rate) * 8);
  u16(8);
  u16(32);
  f.write("data", 4);
  u32(bytes);
  f.write(reinterpret_cast<const char*>(inter.data()), bytes);
  std::printf("wrote %s (%.1f s)\n", wav, static_cast<double>(inter.size() / 2) / rate);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: pq_bench_patch_cpu <project dir> [--notes N] [--block FRAMES] [--hold S] [--release S] [--parallel] [--play S] [--paced] [--sleep S]\n");
    return 2;
  }
  const std::string dir = argv[1];
  int notes = 1;
  uint32_t block = 1024;
  double hold = 4.0, releaseS = 30.0, play = 0.0;
  bool parallel = false, paced = false;
  double sleep = 0.0;              // CP.6 (0: every track plays live)
  double rest = 0.0;  // --rest
  app::ProjectLink::AutoSleep sleepAt{.on = true};
  std::vector<doc::TrackId> shown;
  int edits = 0;
  int loopOs = 0;           // OS.1 (0: the project's)
  std::vector<int> steps;  // OS.1 (empty: kSteps)
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--notes" && i + 1 < argc) notes = std::atoi(argv[++i]);
    else if (a == "--block" && i + 1 < argc) block = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
    else if (a == "--hold" && i + 1 < argc) hold = std::atof(argv[++i]);
    else if (a == "--release" && i + 1 < argc) releaseS = std::atof(argv[++i]);
    else if (a == "--parallel") parallel = true;
    else if (a == "--play" && i + 1 < argc) play = std::atof(argv[++i]);
    else if (a == "--paced") paced = true;
    else if (a == "--rest" && i + 1 < argc) rest = std::atof(argv[++i]);
    else if (a == "--sleep" && i + 1 < argc) sleep = std::atof(argv[++i]);
    else if (a == "--sleep-at" && i + 1 < argc) {
      std::istringstream in(argv[++i]);
      char comma = 0;
      in >> sleepAt.trackPercent >> comma >> sleepAt.projectPercent;
    } else if (a == "--show" && i + 1 < argc) {
      std::istringstream in(argv[++i]);
      for (std::string id; std::getline(in, id, ',');) shown.push_back(doc::TrackId{static_cast<uint32_t>(std::strtoul(id.c_str(), nullptr, 10))});
    }
    else if (a == "--edits" && i + 1 < argc) edits = std::atoi(argv[++i]);
    else if (a == "--loop-os" && i + 1 < argc) loopOs = std::atoi(argv[++i]);
    else if (a == "--steps" && i + 1 < argc) {
      std::istringstream in(argv[++i]);
      for (int s; in >> s;) steps.push_back(s);
    }
  }
  if (edits > 0) return runEdits(dir, block, edits);
  auto loaded = doc::loadProject(dir);
  if (!loaded) {
    std::fprintf(stderr, "%s\n", loaded.error().message.c_str());
    return 3;
  }
  if (loopOs != 0) {  // OS.1
    if (!doc::validLoopOversample(static_cast<uint32_t>(loopOs))) {
      std::fprintf(stderr, "--loop-os is 1, 2, 4, 8 or 16\n");
      return 2;
    }
    auto p = std::make_shared<doc::Project>(*loaded->project);
    p->loopOversample = static_cast<uint8_t>(loopOs);
    loaded->project = std::move(p);
  }
  std::printf("feedback-loop oversampling: x%u\n", static_cast<unsigned>(loaded->project->loopOversample));
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.projectDir = dir;
  // CP.4: the app's geometry for a device buffer of `block` (PX.8): images of deviceImageBlock's block, the engine called
  // with deviceEngineBlock's (256 for 512 / 1024; 64 below 256), whole engine blocks per device block. Before CP.4 the
  // bench ran 64-frame images (LinkConfig's default) whatever the buffer.
  c.blockFrames = app::deviceImageBlock(block);
  const uint32_t engineBlock = app::deviceEngineBlock(block);
  if (!parallel) c.parallelMinMicros = 1000000000u;
  c.voiceCones = std::getenv("PQ_BENCH_NO_CONES") == nullptr;  // DQ.1a: A/B of the voice cones
  if (sleep > 0.0) {  // CP.6
    c.freeze = true;
    c.sleepDir = (std::filesystem::temp_directory_path() / "pq_bench_sleep").string();
  }
  const auto t0 = std::chrono::steady_clock::now();
  auto made = app::ProjectLink::create(c, loaded->project);
  if (!made.ok()) {
    std::fprintf(stderr, "%s\n", made.error().message.c_str());
    return 4;
  }
  auto link = std::move(made.value());
  (void)link->waitForMetaTables();
  // DQ.1b: the samples in memory first (a clip or pad whose sample still loads plays silence: the blocks, faster than
  // real time, would otherwise measure a kit that plays nothing), then the images published again with them
  const bool samplesDone = link->waitForSamples(600.0);
  const bool jitDone = link->waitForJit(600.0);
  if (!samplesDone) std::printf("samples: TIMEOUT (what plays may be silent)\n");
  const app::JitStats js = link->jitStats();
  std::printf("link + JIT: %.1f s (%s); JIT wanted %llu built %llu published %llu stale %llu errors %llu\n",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), jitDone ? "done" : "TIMEOUT",
              static_cast<unsigned long long>(js.wanted), static_cast<unsigned long long>(js.built),
              static_cast<unsigned long long>(js.published), static_cast<unsigned long long>(js.stale),
              static_cast<unsigned long long>(js.errors));
  DenormalGuard dg;
  std::vector<float> l(block), r(block);
  int64_t time = 0;
  // One device block of `block` frames, as the app's adapter runs it: engine blocks of engineBlock frames (a remainder,
  // when the buffer has no such divisor, as one shorter block: the bench only times it).
  auto processDevice = [&](float* const* ch) {
    for (uint32_t f = 0; f < block;) {
      const uint32_t n = std::min(engineBlock, block - f);
      float* sub[2] = {ch[0] + f, ch[1] + f};
      link->engine().process(engine::AudioBlock{nullptr, 0, sub, 2, n, time});
      time += n;
      f += n;
    }
  };
  float peak = 0.0f;  // CP.4: the output's peak over the last runFor (what a release tail still plays)
  // SW.J1: this thread's own CPU time over the last runFor, % of its audio time (QueryThreadCycleTime: the time-stamp
  // counter's ticks while the thread ran, over the counter's rate measured across the run): on a busy machine the
  // wall-clock figure includes the time the thread waited for a core; this one does not.
  double threadPct = 0.0;
  // AQ: collect() is the main thread's work in the app: its share of runFor's figure, and the dearest single call of each.
  double collectPct = 0.0, maxBlockMs = 0.0, maxCollectMs = 0.0;
  auto threadCycles = [] {
    ULONG64 t = 0;
    QueryThreadCycleTime(GetCurrentThread(), &t);
    return t;
  };
  auto runFor = [&](double seconds) {
    peak = 0.0f;
    const uint64_t blocks = std::max<uint64_t>(1, static_cast<uint64_t>(seconds * c.sampleRate / block));
    const ULONG64 cyc0 = threadCycles();
    const uint64_t tsc0 = __rdtsc();
    const auto a = std::chrono::steady_clock::now();
    double inCollect = 0.0;
    maxBlockMs = maxCollectMs = 0.0;
    for (uint64_t i = 0; i < blocks; ++i) {
      float* ch[2] = {l.data(), r.data()};
      const auto b0 = std::chrono::steady_clock::now();
      processDevice(ch);
      const auto b1 = std::chrono::steady_clock::now();
      link->collect();
      const double c1 = std::chrono::duration<double>(std::chrono::steady_clock::now() - b1).count();
      inCollect += c1;
      maxCollectMs = std::max(maxCollectMs, 1e3 * c1);
      maxBlockMs = std::max(maxBlockMs, 1e3 * std::chrono::duration<double>(b1 - b0).count());
      for (uint32_t k = 0; k < block; ++k) peak = std::max(peak, std::max(std::fabs(l[k]), std::fabs(r[k])));
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
    const double tscHz = static_cast<double>(__rdtsc() - tsc0) / std::max(wall, 1e-9);
    threadPct = 100.0 * static_cast<double>(threadCycles() - cyc0) / tscHz / (static_cast<double>(blocks * block) / c.sampleRate);
    collectPct = 100.0 * inCollect / (static_cast<double>(blocks * block) / c.sampleRate);
    return 100.0 * wall / (static_cast<double>(blocks * block) / c.sampleRate);
  };
  // SW.J9: a tiered compile (SW.J8: on by default) publishes a quick first image, then the final one. This link has no
  // compile thread: a final image delivered while no block ran is parked until a drain, and before SW.J9 the phases
  // below measured the quick tier (+40 % on the ticket 12-17_23-52-58). Blocks run and the link drains until every first
  // image has its final one (or it went stale / failed).
  for (int i = 0; i < 1000; ++i) {
    const app::JitStats s = link->jitStats();
    if (s.refined + s.refineStale + s.refineErrors >= s.firstImages) break;
    (void)runFor(0.05);
    (void)link->waitForJit(600.0);
  }
  {
    const app::JitStats s = link->jitStats();
    std::printf("final JIT images: %llu of %llu first images refined (stale %llu, errors %llu)\n",
                static_cast<unsigned long long>(s.refined), static_cast<unsigned long long>(s.firstImages),
                static_cast<unsigned long long>(s.refineStale), static_cast<unsigned long long>(s.refineErrors));
  }
  (void)runFor(2.0);
  std::printf("idle: %.2f %% of one core", runFor(3.0));
  std::printf(" (thread CPU time %.2f %%; collect %.2f %%, dearest %.2f ms; dearest block %.2f ms)\n", threadPct, collectPct, maxCollectMs,
              maxBlockMs);
  if (std::getenv("PQ_BENCH_IDLE_TRACE") != nullptr) {
    std::printf("idle, per second:");
    for (int k = 0; k < 24; ++k) (void)runFor(1.0), std::printf(" %.2f", threadPct);
    std::printf("\n");
  }
  if (play > 0.0) {
    const doc::LoopRegion& lp = loaded->project->loop;
    const PlayFrom from = playFrom(*loaded->project);
    if (!from.found) {
      std::fprintf(stderr, "--play: no clip of this project can sound (use --notes): nothing measured\n");
      return 5;
    }
    link->setLoop(views::TransportLoop{lp.start, lp.end, from.loop});
    link->play(from.at);
    const auto barOf = [&](Ticks t) {
      const BarBeatTick bb = loaded->project->timeline->sigMap.ticksToBarBeat(t);
      return static_cast<long long>(bb.bar + 1);
    };
    std::printf("play: from bar %lld%s\n", barOf(from.at),
                from.loop ? (", looping to bar " + std::to_string(barOf(lp.end))).c_str() : " (its first clip; the loop is off or holds none)");
    double worst = 0.0;
    std::vector<std::pair<double, Ticks>> costs;  // per block: seconds, the song tick at its start
    double energy = 0.0;                          // the left channel's, over the phase (what played: a sanity check)
    double ownSince = 0.0, audioSince = 0.0;      // CP.6: of the blocks since the policy last asked for the load (s)
    bool pace = paced || sleep > 0.0;
    auto playFor = [&](double seconds) {
      const uint64_t blocks = std::max<uint64_t>(1, static_cast<uint64_t>(seconds * c.sampleRate / block));
      costs.clear();
      costs.reserve(blocks);
      const auto a = std::chrono::steady_clock::now();
      const auto period = std::chrono::duration<double>(static_cast<double>(block) / c.sampleRate);
      double own = 0.0;
      for (uint64_t i = 0; i < blocks; ++i) {
        float* ch[2] = {l.data(), r.data()};
        if (pace)
          std::this_thread::sleep_until(a + std::chrono::duration_cast<std::chrono::steady_clock::duration>(period * static_cast<double>(i)));
        const Ticks at = link->playhead().tick;
        const auto b0 = std::chrono::steady_clock::now();
        processDevice(ch);
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - b0).count();
        worst = std::max(worst, dt);
        own += dt;
        ownSince += dt;
        audioSince += static_cast<double>(block) / c.sampleRate;
        costs.emplace_back(dt, at);
        for (uint32_t k = 0; k < block; ++k) energy += static_cast<double>(l[k]) * l[k];
        link->collect();
      }
      const double wall = pace ? own : std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
      return 100.0 * wall / (static_cast<double>(blocks * block) / c.sampleRate);
    };
    if (pace) timeBeginPeriod(1);  // sleep_until to the millisecond (the null device's waitable timer does better)
    (void)playFor(2.0);  // (the JIT's refined images, the voices of a looping bar in steady state)
    link->collect();
    using Link = app::ProjectLink;
    const auto asleep = [&] {
      size_t n = 0;
      doc::forEachTrack(*loaded->project, [&](const doc::Track& t, const doc::Track*) { n += link->trackSleep(t.id).state == Link::TrackSleepState::Asleep ? 1u : 0u; });
      return n;
    };
    size_t sleepers = 0;
    if (sleep > 0.0) {  // CP.6
      link->setInsideShown([&shown](std::vector<doc::TrackId>& out) { out.insert(out.end(), shown.begin(), shown.end()); });
      link->setEngineLoad([&] {
        const double x = audioSince > 0.0 ? 100.0 * ownSince / audioSince : -1.0;
        ownSince = audioSince = 0.0;
        return x;
      });
      link->setAutoSleep(sleepAt);
      const double before = playFor(sleep);
      sleepers = asleep();
      std::printf("track sleep on for %.0f s (thresholds %.1f / %.1f %%): %.2f %% of one core on the way; %zu tracks asleep\n", sleep,
                  static_cast<double>(sleepAt.trackPercent), static_cast<double>(sleepAt.projectPercent), before, sleepers);
      std::vector<Link::TrackAwake> why;  // (empty while a compile runs)
      for (int k = 0; k < 100 && why.empty(); ++k) {
        const auto now = link->readTrackAwake();
        why.assign(now.begin(), now.end());
        if (why.empty()) (void)playFor(0.05);
      }
      std::vector<Link::TrackCost> cost;
      for (const Link::TrackCost& x : link->readTrackCosts()) cost.push_back(x);
      std::sort(cost.begin(), cost.end(), [](const auto& x, const auto& y) { return x.percent > y.percent; });
      for (const Link::TrackCost& x : cost) {
        const doc::Track* t = doc::findTrackPtr(*loaded->project, x.track);
        const Link::TrackSleep s = link->trackSleep(x.track);
        if (t == nullptr || (x.percent < 0.05f && s.state == Link::TrackSleepState::Live)) continue;
        const bool sleeps = s.state == Link::TrackSleepState::Asleep;
        std::string text;
        for (const Link::TrackAwake& w : why)
          if (w.track == x.track && !sleeps)
            for (uint32_t k = 0; k < static_cast<uint32_t>(app::StayLive::Count); ++k)
              if ((w.why >> k & 1u) != 0) text += (text.empty() ? "" : ", ") + std::string(app::toText(static_cast<app::StayLive>(k)));
        std::printf("  %5.2f %% %s \"%s\" (%u)%s: %s%s%s\n", static_cast<double>(x.percent), sleeps ? "ASLEEP" : "live  ", t->name.c_str(), x.track.value,
                    t->mixer.mute ? " muted" : "", sleeps ? "now; its render took " : text.empty() ? "nothing keeps it awake" : text.c_str(),
                    sleeps ? (std::to_string(static_cast<int>(1e3 * s.renderSeconds)) + " ms").c_str() : "",
                    s.why.empty() ? "" : (" (" + s.why + ")").c_str());
      }
      pace = paced;
    }
    worst = 0.0;
    energy = 0.0;
    const double pct = playFor(play);
    if (sleep > 0.0 && asleep() != sleepers) std::printf("WARNING: %zu tracks sleep at the end of the measurement, %zu did at its start\n", asleep(), sleepers);
    if (!costs.empty())
      std::printf("bars measured: %lld - %lld\n", barOf(costs.front().second), barOf(costs.back().second));
    if (energy < 1e-8 * static_cast<double>(std::max<size_t>(1, costs.size()) * block))  // RMS under -80 dBFS
      std::printf("WARNING: the output is SILENT: this is not the song's cost\n");
    std::printf("playing%s: %.2f %% of one core; dearest block %.1f us = %.1f %% of its %.1f ms\n", paced ? " (paced)" : "", pct,
                worst * 1e6, 100.0 * worst / (block / c.sampleRate), 1e3 * block / c.sampleRate);
    {  // the spread of the block costs, and where in the bar the dearest ones start (a per-bar spike: one phase)
      std::vector<std::pair<double, Ticks>> sorted = costs;
      std::sort(sorted.begin(), sorted.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
      const auto q = [&](double f) {
        return sorted[std::min(sorted.size() - 1, static_cast<size_t>(f * static_cast<double>(sorted.size())))].first * 1e6;
      };
      std::printf("  block us: median %.1f, the dearest 1 %% from %.1f, 0.1 %% from %.1f; output RMS %.4f\n", q(0.5), q(0.01), q(0.001),
                  std::sqrt(energy / static_cast<double>(std::max<size_t>(1, costs.size()) * block)));
      const TimeSigMap& sig = loaded->project->timeline->sigMap;
      std::printf("  dearest blocks (us @ bar.percent):");
      for (size_t k = 0; k < std::min<size_t>(8, sorted.size()); ++k) {
        const BarBeatTick bb = sig.ticksToBarBeat(sorted[k].second);
        const Ticks b0 = sig.barToTicks(bb.bar), b1 = sig.barToTicks(bb.bar + 1);
        std::printf(" %.0f@%lld.%02d", sorted[k].first * 1e6, static_cast<long long>(bb.bar + 1),
                    static_cast<int>(100.0 * static_cast<double>(sorted[k].second - b0) / static_cast<double>(std::max<Ticks>(1, b1 - b0))));
      }
      std::printf("\n");
    }
    if (const char* out = std::getenv("PQ_BENCH_SAMPLE"); out != nullptr && *out != '\0') {
      bench::Sampler sampler;
      (void)playFor(play);
      sampler.write(out, "playing");
    }
    // AQ: PQ_BENCH_WAV with --play: the next `play` seconds of the song (outside the timing), from the same frame in every
    // run: the null test of an engine or kernel change on a real project.
    if (const char* wav = std::getenv("PQ_BENCH_WAV"); wav != nullptr && *wav != '\0') {
      std::vector<float> inter;
      for (uint64_t i = 0, n = std::max<uint64_t>(1, static_cast<uint64_t>(play * c.sampleRate / block)); i < n; ++i) {
        float* ch[2] = {l.data(), r.data()};
        processDevice(ch);
        link->collect();
        for (uint32_t k = 0; k < block; ++k) {
          inter.push_back(l[k]);
          inter.push_back(r[k]);
        }
      }
      writeStereoWav(wav, inter, c.sampleRate);
    }
    if (paced || sleep > 0.0) timeEndPeriod(1);
    if (rest > 0.0) {
      link->stop();
      const engine::ProjectProgram* prog = link->engine().program();
      for (int k = 0; k < static_cast<int>(rest); ++k) {
        (void)link->readTrackCosts();  // (the last read's list is of the seconds since the one before)
        const double cost = runFor(1.0);
        uint32_t live = 0, ran = 0;
        for (uint32_t u = 0; prog != nullptr && u < prog->numUnits(); ++u) {
          if (const engine::VoiceEngine* v = link->engine().program()->voices(u)) live += v->liveVoices();
          const uint64_t i0 = prog->unitStats(u).idleBlocks;
          float* ch[2] = {l.data(), r.data()};
          processDevice(ch);
          ran += prog->unitStats(u).idleBlocks == i0 ? 1u : 0u;
        }
        std::printf("stopped +%2d s: %.2f %% of one core; %u voices live, %u of %u units run, peak %.1f dBFS\n", k + 1, cost, live, ran,
                    prog != nullptr ? prog->numUnits() : 0u, 20.0 * std::log10(std::max(peak, 1e-12f)));
      }
      for (const Link::TrackCost& x : link->readTrackCosts()) {
        const doc::Track* t = doc::findTrackPtr(*loaded->project, x.track);
        if (t != nullptr && x.percent > 0.005f) std::printf("  %5.2f %% \"%s\" (%u)\n", static_cast<double>(x.percent), t->name.c_str(), x.track.value);
      }
    }
    return 0;
  }
  if (steps.empty()) steps = {0, 7, 4, 5, 2, 9, 11, 12, 14, 16, 17, 19, 21, 23, 24, 26, 28, 29, 31, 33, 35};
  const int kMaxNotes = static_cast<int>(steps.size());
  const std::vector<int>& kSteps = steps;
  for (int i = 0; i < notes && i < kMaxNotes; ++i) link->liveKey(0, kSteps[i], 100.0f, true);
  (void)runFor(0.5);
  {
    const double pct = runFor(hold);
    std::printf("held %d: %.2f %% of one core (thread CPU time %.2f %%)\n", std::min(notes, kMaxNotes), pct, threadPct);
  }
  if (const char* out = std::getenv("PQ_BENCH_SAMPLE"); out != nullptr && *out != '\0') {
    bench::Sampler sampler;
    (void)runFor(hold);
    sampler.write(out, "held " + std::to_string(std::min(notes, kMaxNotes)));
  }
  if (const char* wav = std::getenv("PQ_BENCH_WAV"); wav != nullptr && *wav != '\0') {  // OS.1
    const uint64_t blocks = std::max<uint64_t>(1, static_cast<uint64_t>(hold * c.sampleRate / block));
    std::vector<float> inter;
    inter.reserve(blocks * block * 2);
    for (uint64_t i = 0; i < blocks; ++i) {
      float* ch[2] = {l.data(), r.data()};
      processDevice(ch);
      link->collect();
      for (uint32_t k = 0; k < block; ++k) {
        inter.push_back(l[k]);
        inter.push_back(r[k]);
      }
    }
    writeStereoWav(wav, inter, c.sampleRate);
  }
  for (int i = 0; i < notes && i < kMaxNotes; ++i) link->liveKey(0, kSteps[i], 0.0f, false);
  // CP.4: with each release second the live voices (every unit) and the units the idle-unit scan skipped in it (what
  // still runs: voices that do not end, or a unit whose image never reports itself dormant)
  engine::ProjectProgram* prog = link->engine().program();
  auto idleBlocks = [&] {
    uint64_t n = 0;
    for (uint32_t u = 0; prog != nullptr && u < prog->numUnits(); ++u) n += prog->unitStats(u).idleBlocks;
    return n;
  };
  for (int k = 0; k < static_cast<int>(releaseS); ++k) {
    const uint64_t i0 = idleBlocks();
    const double pct = runFor(1.0);
    uint32_t live = 0;
    for (uint32_t u = 0; prog != nullptr && u < prog->numUnits(); ++u)
      if (engine::VoiceEngine* v = prog->voices(u)) live += v->liveVoices();
    std::printf("release +%2d s: %.2f %% of one core; %u voices live, %llu unit blocks idle, peak %.1f dBFS\n", k + 1, pct,
                live, static_cast<unsigned long long>(idleBlocks() - i0), 20.0 * std::log10(std::max(peak, 1e-12f)));
  }
  if (const char* out = std::getenv("PQ_BENCH_SAMPLE"); out != nullptr && *out != '\0' && releaseS > 0.0) {
    bench::Sampler sampler;  // CP.3: what the release tail runs (after the release phases)
    (void)runFor(2.0);
    sampler.write(out, "release tail");
  }
  return 0;
}
