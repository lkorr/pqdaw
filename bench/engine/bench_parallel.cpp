// MT.1: unit-level parallelism (pq/engine/audio_workers.h, ProjectProgram "Parallel units"). Per 64-frame block at
// 48 kHz, JIT images, notes held:
//   mt/<project> <N>t back-to-back   blocks one after the other (an offline render): ns per block, median / p99
//   mt/<project> <N>t paced          one block per 1.333 ms (a 64-frame device): the workers park between blocks and
//                                    are woken per block (≤ 2 wake calls + the wake tree); ns per block, and the
//                                    workers' CPU in % of one core
//   mt/<project> <N>t paced 1024     one 1024-frame callback (16 engine blocks) per 21.33 ms (the user's ASIO buffer):
//                                    the workers spin between the callback's blocks and park after it; ns per block
//     projects: fixture30 (tests/engine/project_fixture.h: 30 FM tracks × 28 effects, a sidechain and a modulation
//     merge; the PERF-2026-11-09 §11 engine fixture), tracks64 (64 tracks × 8 effects), voices16 (4 tracks × 8
//     effects, 16-note chords at 16 voices: few, heavy units)
//   mt/dispatch <T> tasks <N>t <mode>  AudioWorkers::run of T empty tasks without edges against the same loop on the
//                                    caller: what a block pays for the dispatch (back-to-back: the workers spin; paced:
//                                    they park, so this includes the wake call)
//   mt/idle <N>t                     the idle stdlib project (tests/engine/idle_project_fixture.h, 30 tracks) after its
//                                    tails, paced for 3 s: ns per block, the workers' CPU (expected ≈ 0: a block under
//                                    the threshold never wakes them)
// N: 1, 2, 4 and every logical core. Release / ship build. Usage: pq_bench_mt [--blocks N] [--only <name part>]
//   [--modes 012] (back-to-back, paced, paced 1024) [--threads 1,4,…] [--mmcss] (the audio thread joins MMCSS "Pro
//   Audio" as a driver's thread does: Q316)
#include <immintrin.h>

#include <windows.h>
#include <avrt.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../../tests/engine/idle_project_fixture.h"
#include "../../tests/engine/project_fixture.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"
#include "pq/engine/audio_workers.h"
#include "pq/engine/callback_stats.h"
#include "pq/engine/note_list.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq_bench.h"

using namespace pq;
namespace e = pq::engine;

namespace {

constexpr double kSr = 48000.0;
constexpr uint32_t kBlock = 64;
constexpr uint32_t kCallback = 1024;  // the user's ASIO buffer
constexpr double kPeriodNs = 1e9 * kBlock / kSr;

uint32_t gBlocks = 3000;
std::string gOnly;
bool gMmcss = false;  // --mmcss: the audio thread joins MMCSS "Pro Audio" (as an ASIO / WASAPI driver thread does)
std::string gModes;  // --modes 012: back-to-back, paced, paced 1024 (default all)
std::vector<uint32_t> gThreads;  // --threads 1,2,4 (default 1, 2, 4, every logical core)

struct Rig {
  std::unique_ptr<project_fixture::Project> busy;
  std::unique_ptr<idle_fixture::Project> idle;
  std::vector<std::unique_ptr<e::NoteListSource>> notes;
  std::unique_ptr<e::ProjectProgram> program;
  std::vector<float> l = std::vector<float>(kCallback), r = std::vector<float>(kCallback);
  int64_t time = 0;
  void block(uint32_t frames = kBlock) {  // frames > kBlock: one device callback of frames / kBlock engine blocks
    float* ch[2] = {l.data(), r.data()};
    e::AudioBlock ab{nullptr, 0, ch, 2, frames, time};
    program->process(ab);
    time += frames;
  }
};

// voices: 0 = the fixture's 3-note chords at 8 voices; 16 = 16-note chords at 16 voices.
std::unique_ptr<Rig> makeRig(const project_fixture::Options* o, uint32_t voices, bool jit) {
  auto rig = std::make_unique<Rig>();
  const graph::ProjectGraph* g = nullptr;
  uint32_t tracks = 0;
  if (o != nullptr) {
    rig->busy = project_fixture::makeProject(*o);
    if (!rig->busy) std::exit(1);
    g = &rig->busy->graph;
    tracks = o->numTracks;
  } else {
    tracks = 30;
    rig->idle = idle_fixture::makeProject(tracks);
    if (!rig->idle) std::exit(1);
    g = &rig->idle->graph;
  }
  e::ProjectCompileOptions co;
  co.sampleRate = kSr;
  co.maxBlockFrames = kBlock;
  co.voice.maxVoices = voices == 16 ? 16 : 8;
  co.voice.silenceDb = o != nullptr ? -300.0f : -90.0f;
  co.sleep = true;
  if (jit) co.backend = compile::jitUnitBackend();
  e::ProjectCompiler compiler(co);
  auto b = compiler.build(*g);
  if (!b.ok()) {
    std::fprintf(stderr, "%s\n", b.error().message.c_str());
    std::exit(2);
  }
  e::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  for (uint32_t k = 0; k < tracks; ++k) {
    std::vector<e::TimedNote> n;
    if (o == nullptr) {
      n = idle_fixture::chord(k);
    } else {
      const uint32_t count = voices == 16 ? 16u : 3u;
      for (uint32_t i = 0; i < count; ++i)
        n.push_back({0, 48000 * 600, 110.0f * (1.0f + 0.125f * static_cast<float>(k % 8)) * (1.0f + 0.0625f * i), 0.5f, 0.5f});
    }
    rig->notes.push_back(std::make_unique<e::NoteListSource>(n));
    pc.eventSources.push_back(rig->notes.back()->source());
  }
  auto p = e::ProjectProgram::create(pc, b.value().layout);
  if (!p.ok()) std::exit(3);
  rig->program = std::move(p.value());
  for (uint32_t u = 0; u < b.value().images.size(); ++u)
    if (!rig->program->publish(u, std::move(b.value().images[u])).ok()) std::exit(4);
  const uint64_t warm = o == nullptr ? 48000 * 14 : 48000 / 2;  // the idle project: past every tail
  for (uint64_t t = 0; t < warm; t += kBlock) rig->block();
  return rig;
}

std::unique_ptr<e::AudioWorkers> pool(uint32_t threads) {
  if (threads <= 1) return nullptr;
  e::AudioWorkers::Config c;
  c.threads = threads;
  c.realtime = true;
  auto w = e::AudioWorkers::create(c);
  if (!w.ok()) std::exit(5);
  return std::move(w.value());
}

void waitUntil(uint64_t tsc) {
  while (e::readTsc() < tsc) _mm_pause();
}

struct Timing {
  bench::Stats perBlock;
  double workerCpuPercent = 0;  // of one core
  double parallelShare = 0;     // blocks that ran on the pool
};

template <class F>
Timing timeBlocks(F&& block, e::AudioWorkers* w, bool paced, uint32_t blocks, const e::ProjectProgram* prog,
                  uint32_t perCall = 1) {
  const double ticksPerNs = e::tscFrequencyHz() * 1e-9;
  const auto period = static_cast<uint64_t>(kPeriodNs * perCall * ticksPerNs);
  blocks = std::max(1u, blocks / perCall);
  for (int i = 0; i < 200; ++i) block();  // warm up (and rank the graph)
  std::vector<double> ns;
  ns.reserve(blocks);
  const uint64_t cpu0 = w != nullptr ? w->cpuNanos() : 0;
  const uint64_t par0 = prog != nullptr ? prog->stats().parallelBlocks : 0;
  const uint64_t start = e::readTsc();
  uint64_t next = start;
  for (uint32_t i = 0; i < blocks; ++i) {
    if (paced) waitUntil(next);
    const uint64_t t0 = e::readTsc();
    block();
    const uint64_t t1 = e::readTsc();
    ns.push_back(static_cast<double>(t1 - t0) / ticksPerNs / perCall);
    next += period;
  }
  const double wallNs = static_cast<double>(e::readTsc() - start) / ticksPerNs;
  Timing t;
  t.perBlock = bench::summarize(std::move(ns));
  if (w != nullptr) t.workerCpuPercent = 100.0 * static_cast<double>(w->cpuNanos() - cpu0) / wallNs;
  if (prog != nullptr) t.parallelShare = static_cast<double>(prog->stats().parallelBlocks - par0) / (blocks * perCall);
  return t;
}

bool wanted(const std::string& name) { return gOnly.empty() || name.find(gOnly) != std::string::npos; }

void projectRows(const char* label, const project_fixture::Options* o, uint32_t voices) {
  if (!wanted(std::string("mt/") + label)) return;
  const uint32_t maxThreads = e::AudioWorkers::logicalCores();
  double base[3] = {0, 0, 0};
  std::vector<uint32_t> list = gThreads.empty() ? std::vector<uint32_t>{1u, 2u, 4u, maxThreads} : gThreads;
  for (uint32_t& n : list) n = std::min(n, maxThreads);
  for (const uint32_t threads : list) {
    auto rig = makeRig(o, voices, true);
    auto w = pool(threads);
    rig->program->setWorkers(w.get());
    for (const uint32_t mode : {0u, 1u, 2u}) {  // back-to-back, paced (64-frame device), paced 1024 (ASIO 1024)
      if (!gModes.empty() && gModes.find(static_cast<char>('0' + mode)) == std::string::npos) continue;
      const uint32_t perCall = mode == 2 ? kCallback / kBlock : 1u;
      const Timing t = timeBlocks([&] { rig->block(perCall * kBlock); }, w.get(), mode != 0, gBlocks, rig->program.get(),
                                  perCall);
      static const char* const kMode[] = {" back-to-back", " paced", " paced 1024"};
      const std::string name = std::string("mt/") + label + " " + std::to_string(threads) + "t" + kMode[mode];
      if (threads == 1) base[mode] = t.perBlock.medianNs;
      bench::reportStats(name.c_str(), t.perBlock, "ns/block");
      std::printf("    %.2fx of 1 thread, %.1f %% of a core on the audio thread, workers %.1f %% of a core, %.0f %% of "
                  "blocks on the pool\n",
                  base[mode] / t.perBlock.medianNs, 100.0 * t.perBlock.medianNs / kPeriodNs, t.workerCpuPercent,
                  100.0 * t.parallelShare);
    }
    rig->program->setWorkers(nullptr);
  }
}

struct Empty {
  static void task(void*, uint32_t, uint32_t) noexcept {}
};

void dispatchRows() {
  if (!wanted("mt/dispatch")) return;
  const uint32_t maxThreads = e::AudioWorkers::logicalCores();
  for (const uint32_t tasks : {16u, 64u}) {
    const e::TaskGraph g = e::TaskGraph::build(tasks, {});
    {
      const Timing t = timeBlocks([&] { for (uint32_t k = 0; k < tasks; ++k) Empty::task(nullptr, k, 0); }, nullptr,
                                  false, gBlocks, nullptr);
      const std::string name = "mt/dispatch " + std::to_string(tasks) + " tasks serial loop";
      bench::reportStats(name.c_str(), t.perBlock, "ns/block");
    }
    for (const uint32_t threads : {2u, 4u, maxThreads}) {
      auto w = pool(threads);
      for (const bool paced : {false, true}) {
        const Timing t = timeBlocks([&] { w->run(g, {&Empty::task, nullptr}); }, w.get(), paced, gBlocks, nullptr);
        const std::string name = "mt/dispatch " + std::to_string(tasks) + " tasks " + std::to_string(threads) + "t" +
                                 (paced ? " paced" : " back-to-back");
        bench::reportStats(name.c_str(), t.perBlock, "ns/block");
        std::printf("    workers %.2f %% of a core\n", t.workerCpuPercent);
      }
    }
  }
}

void idleRows() {
  if (!wanted("mt/idle")) return;
  auto rig = makeRig(nullptr, 0, false);
  for (const uint32_t threads : {1u, e::AudioWorkers::logicalCores()}) {
    auto w = pool(threads);
    rig->program->setWorkers(w.get());
    const Timing t = timeBlocks([&] { rig->block(); }, w.get(), true, 2250, rig->program.get());  // 3 s
    const std::string name = "mt/idle " + std::to_string(threads) + "t paced";
    bench::reportStats(name.c_str(), t.perBlock, "ns/block");
    std::printf("    workers %.3f %% of a core, %.0f %% of blocks on the pool\n", t.workerCpuPercent, 100.0 * t.parallelShare);
    rig->program->setWorkers(nullptr);
  }
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--blocks") == 0 && i + 1 < argc) gBlocks = static_cast<uint32_t>(std::atoi(argv[++i]));
    else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) gOnly = argv[++i];
    else if (std::strcmp(argv[i], "--mmcss") == 0) gMmcss = true;
    else if (std::strcmp(argv[i], "--modes") == 0 && i + 1 < argc) gModes = argv[++i];
    else if (std::strcmp(argv[i], "--threads") == 0 && i + 1 < argc)
      for (const char* p = argv[++i]; *p != 0;) {
        gThreads.push_back(static_cast<uint32_t>(std::strtoul(p, const_cast<char**>(&p), 10)));
        if (*p == ',') ++p;
        else break;
      }
  }
  DenormalGuard dg;
  bench::pinCurrentThread(bench::cpuTopology().coreMask(1));
  bench::raisePriority();
  if (gMmcss) {
    DWORD task = 0;
    if (AvSetMmThreadCharacteristicsW(L"Pro Audio", &task) == nullptr) std::printf("MMCSS unavailable\n");
  }
  std::printf("pq_bench_mt (%s, %s): %u logical / %u physical cores, Auto = %u threads\n", bench::presetName(),
              bench::cpuBrand().c_str(), e::AudioWorkers::logicalCores(), e::AudioWorkers::physicalCores(),
              e::AudioWorkers::autoThreads());
  dispatchRows();
  const project_fixture::Options fixture30{30, 28, 3, 5}, tracks64{64, 8, -1, -1}, voices16{4, 8, -1, -1};
  projectRows("fixture30", &fixture30, 0);
  projectRows("tracks64", &tracks64, 0);
  projectRows("voices16", &voices16, 16);
  idleRows();
  return 0;
}
