// CP.1: the audio CPU of a saved project with live notes held, as the window plays it (the computer keyboard into its
// armed track, transport stopped), headless: the engine's own work on this thread (parallel units off unless
// --parallel), no device. Prints % of one core (wall time of the blocks / their audio time) per phase:
//   idle          no notes
//   held N        N keys held (degrees 0, 7, 4, 5, 2, 9, 11, 12, … of equave 0)
//   release +k s  the seconds after the keys are let go (how long the voices and tails keep running)
// PQ_BENCH_SAMPLE=<file> (CX.1): the held phase also runs a sampling profile of this thread (pq_bench_sampler.h; resolve
// with build/<preset>/bench/pq_bench_patch_cpu.map: tools/bench/symbolize_samples.py), outside its timing.
// Usage: pq_bench_patch_cpu <project dir> [--notes N] [--block FRAMES] [--hold S] [--release S] [--parallel]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/serialize.h"
#include "pq_bench_sampler.h"

using namespace pq;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: pq_bench_patch_cpu <project dir> [--notes N] [--block FRAMES] [--hold S] [--release S] [--parallel]\n");
    return 2;
  }
  const std::string dir = argv[1];
  int notes = 1;
  uint32_t block = 1024;
  double hold = 4.0, releaseS = 30.0;
  bool parallel = false;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--notes" && i + 1 < argc) notes = std::atoi(argv[++i]);
    else if (a == "--block" && i + 1 < argc) block = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
    else if (a == "--hold" && i + 1 < argc) hold = std::atof(argv[++i]);
    else if (a == "--release" && i + 1 < argc) releaseS = std::atof(argv[++i]);
    else if (a == "--parallel") parallel = true;
  }
  auto lib = app::loadDeviceLibrary();
  doc::LoadOptions lo;
  if (lib.ok()) lo.devices = lib->get();
  auto loaded = doc::loadProject(dir, lo);
  if (!loaded) {
    std::fprintf(stderr, "%s\n", loaded.error().message.c_str());
    return 3;
  }
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.projectDir = dir;
  if (!parallel) c.parallelMinMicros = 1000000000u;
  const auto t0 = std::chrono::steady_clock::now();
  auto made = app::ProjectLink::create(c, loaded->project);
  if (!made.ok()) {
    std::fprintf(stderr, "%s\n", made.error().message.c_str());
    return 4;
  }
  auto link = std::move(made.value());
  (void)link->waitForMetaTables();
  const bool jitDone = link->waitForJit(600.0);
  const app::JitStats js = link->jitStats();
  std::printf("link + JIT: %.1f s (%s); JIT wanted %llu built %llu published %llu stale %llu errors %llu\n",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), jitDone ? "done" : "TIMEOUT",
              static_cast<unsigned long long>(js.wanted), static_cast<unsigned long long>(js.built),
              static_cast<unsigned long long>(js.published), static_cast<unsigned long long>(js.stale),
              static_cast<unsigned long long>(js.errors));
  DenormalGuard dg;
  std::vector<float> l(block), r(block);
  int64_t time = 0;
  auto runFor = [&](double seconds) {
    const uint64_t blocks = std::max<uint64_t>(1, static_cast<uint64_t>(seconds * c.sampleRate / block));
    const auto a = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < blocks; ++i) {
      float* ch[2] = {l.data(), r.data()};
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, block, time});
      time += block;
      link->collect();
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
    return 100.0 * wall / (static_cast<double>(blocks * block) / c.sampleRate);
  };
  (void)runFor(2.0);
  std::printf("idle: %.2f %% of one core\n", runFor(3.0));
  constexpr int kSteps[] = {0, 7, 4, 5, 2, 9, 11, 12, 14, 16, 17, 19, 21, 23, 24, 26, 28, 29, 31, 33, 35};
  constexpr int kMaxNotes = static_cast<int>(std::size(kSteps));
  for (int i = 0; i < notes && i < kMaxNotes; ++i) link->liveKey(0, kSteps[i], 100.0f, true);
  (void)runFor(0.5);
  std::printf("held %d: %.2f %% of one core\n", std::min(notes, kMaxNotes), runFor(hold));
  if (const char* out = std::getenv("PQ_BENCH_SAMPLE"); out != nullptr && *out != '\0') {
    bench::Sampler sampler;
    (void)runFor(hold);
    sampler.write(out, "held " + std::to_string(std::min(notes, kMaxNotes)));
  }
  for (int i = 0; i < notes && i < kMaxNotes; ++i) link->liveKey(0, kSteps[i], 0.0f, false);
  for (int k = 0; k < static_cast<int>(releaseS); ++k) std::printf("release +%2d s: %.2f %% of one core\n", k + 1, runFor(1.0));
  return 0;
}
