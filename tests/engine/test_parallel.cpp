// MT.1: unit-level parallelism — the task graph (build, rank), the worker pool (every task once and after its
// predecessors at every thread count, RtScope / FTZ on every worker, a stalled worker, shutdown and restart, no
// allocation after start), and THE DETERMINISM ORACLE: project scenarios (the engine fixture, merges, a hot swap, a
// topology swap with a zombie, PDC plans with growing lines, idle units, bus capture and an afterUnits reader, meters)
// rendered at 1, 2 and every-core threads with a randomised ready order and injected delays must match bit for bit.
// The app-level oracle over every project fixture is tests/app/test_parallel_playback.cpp.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/core/tap_ring.h"
#include "pq/core/time_warp.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/sample_slot.h"
#include "pq/engine/audio_workers.h"
#include "pq/engine/callback_stats.h"
#include "pq/engine/block_adapter.h"
#include "pq/engine/drum_seq.h"
#include "pq/engine/latency_plan.h"
#include "pq/engine/note_list.h"
#include "pq/engine/note_stage.h"
#include "pq/engine/parallel_gate.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/engine/sequence.h"
#include "pq/engine/source_taps.h"
#include "pq/engine/timeline.h"
#include "pq/graph/project.h"
#include "pq/graph/parse.h"
#include "pq/plugins/hosted_plugin.h"
#include "../plugins/plugin_test_util.h"
#include "idle_project_fixture.h"
#include "project_fixture.h"

namespace graph = pq::graph;
namespace eng = pq::engine;
using project_fixture::Options;
using project_fixture::Project;

namespace {

constexpr double kSr = 48000.0;
constexpr uint32_t kBlock = 64;

// ---- The pool on its own ------------------------------------------------------------------------------------------

struct Probe {
  const eng::TaskGraph* g = nullptr;
  std::atomic<uint64_t> clock{0};
  std::vector<uint64_t> start, end;
  std::vector<uint32_t> runs;
  std::atomic<uint32_t> badScope{0}, badFtz{0}, badOrder{0};
  std::atomic<uint32_t> byWorker[64] = {};
  uint32_t spin = 0;  // work per task (pause loops)
};

void probeTask(void* user, uint32_t t, uint32_t w) noexcept {
  Probe& p = *static_cast<Probe*>(user);
  p.start[t] = p.clock.fetch_add(1) + 1;
  if (!pq::inRtScope()) p.badScope.fetch_add(1);
  if (!pq::DenormalGuard::active()) p.badFtz.fetch_add(1);
  // Every predecessor finished before this task started.
  for (uint32_t s = 0; s < p.g->numTasks; ++s)
    for (uint32_t k = p.g->succBegin[s]; k < p.g->succBegin[s + 1]; ++k)
      if (p.g->succ[k] == t && (p.end[s] == 0 || p.end[s] > p.start[t])) p.badOrder.fetch_add(1);
  for (uint32_t i = 0; i < p.spin; ++i) _mm_pause();
  ++p.runs[t];
  p.byWorker[w].fetch_add(1);
  p.end[t] = p.clock.fetch_add(1) + 1;
}

eng::TaskGraph randomGraph(std::mt19937& rng, uint32_t n, double density) {
  std::vector<std::pair<uint32_t, uint32_t>> e;
  std::uniform_real_distribution<double> u(0.0, 1.0);
  for (uint32_t a = 0; a < n; ++a)
    for (uint32_t b = a + 1; b < n; ++b)
      if (u(rng) < density) e.emplace_back(a, b);
  return eng::TaskGraph::build(n, std::move(e));
}

std::unique_ptr<eng::AudioWorkers> pool(uint32_t threads, uint64_t chaos = 0, uint32_t delayUs = 0) {
  eng::AudioWorkers::Config c;
  c.threads = threads;
  c.realtime = false;
  c.chaosSeed = chaos;
  c.chaosMaxDelayMicros = delayUs;
  auto w = eng::AudioWorkers::create(c);
  REQUIRE(w.ok());
  return std::move(w.value());
}

}  // namespace

TEST_CASE("MT.1 task graph: edges merge, every edge goes forward, rank puts the critical path first") {
  const eng::TaskGraph g = eng::TaskGraph::build(5, {{0, 2}, {1, 2}, {0, 2}, {2, 4}, {3, 4}, {4, 1}, {2, 2}});
  CHECK(g.succ.size() == 4);  // (0,2) once; (4,1) and (2,2) dropped
  CHECK(g.pending == std::vector<uint32_t>{0, 0, 2, 0, 2});
  eng::TaskGraph r = g;
  const uint64_t cost[] = {1, 1, 1, 50, 1};
  const auto [total, critical] = r.rank(cost);
  CHECK(total == 54);
  CHECK(critical == 51);           // 3 → 4
  CHECK(r.rankTask[0] == 3);       // the longest remaining path first
  for (uint32_t t = 0; t < 5; ++t) CHECK(r.rankTask[r.taskRank[t]] == t);
}

TEST_CASE("MT.5 task graph: the tail chain (helpers leave a block once only it is unfinished)") {
  // 0..3 independent → 4 → 5 → 6: the chain 4, 5, 6 below the unique sink 6.
  CHECK(eng::TaskGraph::build(7, {{0, 4}, {1, 4}, {2, 4}, {3, 4}, {4, 5}, {5, 6}}).tail == 3);
  // 5 has two predecessors (4 and 3): the chain is 5, 6.
  CHECK(eng::TaskGraph::build(7, {{0, 4}, {1, 4}, {2, 4}, {3, 5}, {4, 5}, {5, 6}}).tail == 2);
  // Two sinks: no chain; the rule degenerates to "one task left".
  CHECK(eng::TaskGraph::build(4, {{0, 2}, {1, 3}}).tail == 1);
  CHECK(eng::TaskGraph::build(1, {}).tail == 1);
  // A pure chain: the whole graph.
  CHECK(eng::TaskGraph::build(4, {{0, 1}, {1, 2}, {2, 3}}).tail == 4);
  // Helpers leave at the tail, the caller runs it: every task still runs once, in order, at every thread count.
  for (const uint32_t threads : {2u, 4u}) {
    auto w = pool(threads, 9, 5);
    eng::TaskGraph g = eng::TaskGraph::build(12, {{0, 8}, {1, 8}, {2, 8}, {3, 8}, {4, 8}, {5, 8}, {6, 8}, {7, 8},
                                                  {8, 9}, {9, 10}, {10, 11}});
    REQUIRE(g.tail == 4);
    for (int round = 0; round < 50; ++round) {
      Probe p;
      p.g = &g;
      p.start.assign(12, 0);
      p.end.assign(12, 0);
      p.runs.assign(12, 0);
      p.spin = 300;
      w->run(g, {&probeTask, &p});
      for (uint32_t t = 0; t < 12; ++t) REQUIRE(p.runs[t] == 1);
      CHECK(p.badOrder.load() == 0);
    }
  }
}

// MT.5 (pq/engine/parallel_gate.h), with synthetic wall times: one block = one decide() + one judge().
namespace {
struct GateSim {
  eng::ParallelGate g;
  uint64_t block = 0;
  bool step(uint64_t serialTicks, uint64_t poolTicks, bool gateOpen = true, uint64_t budget = 1000000) {
    const bool pool = g.decide(block, gateOpen);
    const bool jump = g.judge(block, pool ? poolTicks : serialTicks, budget, gateOpen, 50);
    ++block;
    lastJump = jump;
    return pool;
  }
  uint32_t run(uint32_t blocks, uint64_t serialTicks, uint64_t poolTicks, bool gateOpen = true, uint64_t budget = 1000000) {
    uint32_t pool = 0;
    for (uint32_t i = 0; i < blocks; ++i) pool += step(serialTicks, poolTicks, gateOpen, budget) ? 1u : 0u;
    return pool;
  }
  bool lastJump = false;
};
}  // namespace

TEST_CASE("MT.5 parallel gate: trials, a fresh reference, re-trials, the overrun guard, load jumps") {
  using G = eng::ParallelGate;
  SUBCASE("a trial that wins stays on the pool; one that loses goes serial for the loss stretch") {
    GateSim s;
    CHECK(s.run(20, 1000, 0, false) == 0);    // gate closed: serial, the reference is measured
    CHECK(s.run(100, 1000, 500) == 100);      // wins (500 < 900)
    CHECK(s.g.stats().trials == 1);
    CHECK(s.g.stats().losses == 0);
    GateSim l;
    l.run(20, 1000, 0, false);
    CHECK(l.run(G::kTrialBlocks, 1000, 950) == G::kTrialBlocks);  // loses (950 > 900)
    CHECK(l.g.stats().losses == 1);
    CHECK(l.run(G::kLossBlocks, 1000, 950) == 0);
    CHECK(l.run(G::kTrialBlocks, 1000, 950) == G::kTrialBlocks);  // the next trial
    CHECK(l.g.stats().losses == 2);
    CHECK(l.run(2 * G::kLossBlocks, 1000, 950) == 0);             // doubled
  }
  SUBCASE("a loss stretch ends early when the serial path gets 50 % heavier than at the loss") {  // SI.3
    GateSim s;
    s.run(20, 1000, 0, false);
    s.run(G::kTrialBlocks, 1000, 950);
    CHECK(s.g.stats().losses == 1);
    CHECK(s.run(100, 1000, 950) == 0);
    CHECK(s.run(200, 1400, 950) == 0);         // 40 % heavier: the stretch goes on
    const uint32_t pool = s.run(100, 2000, 950);  // the EWMA passes 1500 within a few blocks: a trial at once
    CHECK(pool >= 90);
    CHECK(pool < 100);
    CHECK(s.g.stats().trials == 2);  // judged against the heavier serial path: it wins (950 < 0.9 × the EWMA)
    CHECK(s.g.stats().losses == 1);
  }
  SUBCASE("no fresh serial reference: a trial does not pass by default, it measures one first") {
    GateSim s;
    CHECK(s.run(G::kTrialBlocks, 1000, 950) == G::kTrialBlocks);  // gate open from the start: nothing to judge by
    CHECK(s.g.stats().trials == 0);
    CHECK(s.run(G::kSampleBlocks, 1000, 950) == 0);               // the sample
    CHECK(s.run(G::kTrialBlocks, 1000, 950) == G::kTrialBlocks);  // the trial, judged now: it loses
    CHECK(s.g.stats().trials == 1);
    CHECK(s.g.stats().losses == 1);
  }
  SUBCASE("a graph change and the period re-trial after a fresh sample") {
    GateSim s;
    s.run(20, 1000, 0, false);
    s.run(100, 1000, 500);
    s.g.retrial(s.block, false);  // a new graph: the load moved to the few-heavy-units shape
    CHECK(s.run(G::kSampleBlocks, 1000, 950) == 0);
    s.run(G::kTrialBlocks, 1000, 950);
    CHECK(s.g.stats().losses == 1);
    GateSim p;
    p.run(20, 1000, 0, false);
    p.run(G::kTrialBlocks, 1000, 500);
    CHECK(p.run(static_cast<uint32_t>(G::kRetrialEvery), 1000, 500) == G::kRetrialEvery);
    const uint64_t retrials = p.g.stats().retrials;
    CHECK(p.run(G::kSampleBlocks + 1, 1000, 500) <= 1);  // the period ran out: a sample
    CHECK(p.g.stats().retrials == retrials);
    CHECK(p.run(G::kTrialBlocks, 1000, 500) == G::kTrialBlocks);
    CHECK(p.g.stats().trials == 2);
  }
  SUBCASE("the overrun guard: late blocks on the pool send the graph serial for a back-off") {
    GateSim s;
    s.run(20, 1000, 0, false);
    s.run(G::kTrialBlocks, 1000, 500, true, 1500);
    CHECK(s.run(G::kLateBlocks - 1, 1000, 2500, true, 1500) == G::kLateBlocks - 1);  // late (> 2000 and > 1500)
    CHECK(s.g.stats().late == G::kLateBlocks - 1);
    CHECK(s.g.stats().backoffs == 0);
    CHECK(s.run(G::kLateWindow + 1, 1000, 500, true, 1500) == G::kLateWindow + 1);  // the window passes
    CHECK(s.run(G::kLateBlocks, 1000, 2500, true, 1500) == G::kLateBlocks);
    CHECK(s.g.stats().backoffs == 1);
    CHECK(s.run(G::kLossBlocks, 1000, 500, true, 1500) == 0);  // serial for the stretch
    CHECK(s.run(G::kTrialBlocks, 1000, 500, true, 1500) == G::kTrialBlocks);  // then a trial again
    // Within the budget, nothing is late (a slow but on-time pool block is no overrun).
    GateSim b;
    b.run(20, 1000, 0, false);
    b.run(G::kTrialBlocks, 1000, 500, true, 5000);
    b.run(100, 1000, 2500, true, 5000);
    CHECK(b.g.stats().late == 0);
  }
  SUBCASE("a serial block's load jump while the gate is closed asks for an immediate re-measure") {
    GateSim s;
    s.run(20, 40, 0, false);
    CHECK_FALSE(s.lastJump);
    s.step(45, 0, false);
    CHECK_FALSE(s.lastJump);  // not over twice the EWMA
    s.step(400, 0, false);
    CHECK(s.lastJump);
    GateSim q;
    q.run(20, 10, 0, false);
    q.step(30, 0, false);
    CHECK_FALSE(q.lastJump);  // twice the EWMA but under the threshold (50)
  }
}

// PX.3 (X1): on a device pool the gate also asks ParallelGate::loaded(): the serial EWMA ≥ `engage` to go parallel,
// the measured task costs on the pool ≥ `release` to stay. Synthetic times, budget (the block's period) 1000 ticks.
namespace {
struct LoadSim {
  eng::ParallelGate g;
  uint64_t block = 0;
  static constexpr uint64_t kPeriod = 1000, kEngage = 400, kRelease = 250;  // 40 % / 25 % of the period
  // `serialTicks`: the serial block's wall time; `poolTicks` / `poolTotal`: the pool's wall time and the graph's task
  // costs measured there. Returns the blocks that ran on the pool.
  uint32_t run(uint32_t blocks, uint64_t serialTicks, uint64_t poolTicks, uint64_t poolTotal) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < blocks; ++i, ++block) {
      const bool open = g.loaded(poolTotal, kEngage, kRelease);
      const bool pool = g.decide(block, open);
      (void)g.judge(block, pool ? poolTicks : serialTicks, kPeriod, open, kEngage);
      n += pool ? 1u : 0u;
    }
    return n;
  }
};
}  // namespace

TEST_CASE("PX.3 parallel gate: the pool engages only when the serial load nears the deadline, with hysteresis") {
  using G = eng::ParallelGate;
  SUBCASE("a light project (6 % of the period, the session scenario) never wakes the pool") {
    LoadSim s;
    CHECK(s.run(5000, 60, 20, 70) == 0);
    CHECK(s.g.stats().trials == 0);
  }
  SUBCASE("under the engage level (35 %) it stays serial however much the pool would win") {
    LoadSim s;
    CHECK(s.run(5000, 350, 100, 380) == 0);
  }
  SUBCASE("a heavy project (60 % of the period) goes parallel at once and stays there") {
    LoadSim s;
    const uint32_t pool = s.run(2000, 600, 350, 650);
    CHECK(pool >= 1990);  // the first block measures the serial EWMA, the second starts the trial
    CHECK(s.g.stats().trials == 1);
    CHECK(s.g.stats().losses == 0);
    CHECK(s.run(100, 600, 350, 650) == 100);
  }
  SUBCASE("a heavy project the pool does not speed up still loses its trial (the trial is kept)") {
    LoadSim s;
    CHECK(s.run(G::kTrialBlocks + 1, 600, 580, 650) == G::kTrialBlocks);
    CHECK(s.g.stats().losses == 1);
    CHECK(s.run(G::kLossBlocks, 600, 580, 650) == 0);
  }
  SUBCASE("hysteresis: on the pool it stays down to the release level, then measures a fresh serial EWMA") {
    LoadSim s;
    s.run(100, 600, 350, 650);
    CHECK(s.run(500, 300, 200, 300) == 500);  // 30 %: under engage, over release: stays parallel
    const uint64_t retrials = s.g.stats().retrials;
    CHECK(s.run(G::kSampleBlocks, 200, 150, 200) == 0);  // 20 %: leaves, the serial sample
    CHECK(s.g.stats().retrials == retrials + 1);
    CHECK(s.run(2000, 200, 150, 200) == 0);  // the fresh EWMA (20 %) is under engage: no flapping
    CHECK(s.run(2000, 500, 300, 550) >= 1980);  // the load came back over engage (the EWMA climbs): parallel again
  }
  SUBCASE("engage 0 (no deadline: offline pools, tests) asks nothing of the load") {
    eng::ParallelGate g;
    CHECK(g.loaded(0, 0, 0));
  }
}

// The big set of ticket 2026-12-24_12-35-59: every graph change played 8 blocks serially to measure them, at 150 % of the period.
namespace {
struct OverloadSim {
  eng::ParallelGate g;
  uint64_t block = 0;
  static constexpr uint64_t kPeriod = 1000, kEngage = 400, kRelease = 250;
  // As ProjectProgram's preamble and judgeTrial: `total` is what the tasks cost, `poolTicks` the block's wall time on the pool.
  uint32_t run(uint32_t blocks, uint64_t total, uint64_t poolTicks, uint64_t deadline = kPeriod) {
    uint32_t serial = 0;
    for (uint32_t i = 0; i < blocks; ++i, ++block) {
      g.load(total, deadline);
      const bool open = g.loaded(total, kEngage, kRelease);
      const bool pool = g.decide(block, open);
      (void)g.judge(block, pool ? poolTicks : total, kPeriod, open, kEngage);
      serial += pool ? 0u : 1u;
    }
    return serial;
  }
};
}  // namespace

TEST_CASE("parallel gate under overload: a graph change plays no serial block, a lost trial does not go serial") {
  using G = eng::ParallelGate;
  SUBCASE("150 % of the period, 60 % on the pool: 0 serial blocks after a change and after the period") {
    OverloadSim s;
    CHECK(s.run(100, 1500, 600) <= G::kSampleBlocks);  // the start
    for (const bool topology : {false, true}) {
      const uint64_t trials = s.g.stats().trials, losses = s.g.stats().losses;
      s.g.retrial(s.block, topology);
      CHECK(s.run(100, 1500, 600) == 0);
      CHECK(s.g.stats().trials == trials + 1);  // judged, against the costs
      CHECK(s.g.stats().losses == losses);
    }
    CHECK(s.run(static_cast<uint32_t>(G::kRetrialEvery) + 100, 1500, 600) == 0);
  }
  SUBCASE("a change that makes the song light takes the serial sample after the trial") {
    OverloadSim s;
    s.run(100, 1500, 600);
    s.g.retrial(s.block, true);
    CHECK(s.run(G::kTrialBlocks, 500, 490) == 0);  // (the change's block still knows the old costs only)
    CHECK(s.run(G::kSampleBlocks, 500, 490) == G::kSampleBlocks);
    CHECK(s.run(G::kTrialBlocks, 500, 490) == 0);
    CHECK(s.g.stats().losses == 1);  // 490 is not 10 % under 500, measured
    CHECK(s.run(100, 500, 490) == 100);
  }
  SUBCASE("over the period a lost trial and late blocks stay on the pool") {
    OverloadSim s;
    s.run(100, 1500, 1450);
    CHECK(s.g.stats().losses >= 1);
    CHECK(s.run(5000, 1500, 1450) == 0);
    s.run(100, 1500, 3500);  // late over twice the serial time
    CHECK(s.run(100, 1500, 3500) == 0);
  }
  SUBCASE("under 70 % and on an offline pool nothing changes: a change is measured serially") {
    OverloadSim s;
    s.run(100, 600, 300);
    s.g.retrial(s.block, false);
    CHECK(s.run(100, 600, 300) == G::kSampleBlocks);
    OverloadSim o;
    o.run(100, 1500, 600, 0);
    o.g.retrial(o.block, false);
    CHECK(o.run(100, 1500, 600, 0) == G::kSampleBlocks);
  }
  SUBCASE("the gate asks what the pool can win, not only the ratio") {
    CHECK(G::worth(1000, 600, 50));
    CHECK(G::worth(1000, 630, 50));        // 63 % critical, 370 to win: 7.0 ms serially instead of 4.4 ms
    CHECK_FALSE(G::worth(1000, 960, 50));  // 40 to win: less than the dispatch
    CHECK_FALSE(G::worth(1000, 1000, 0));
  }
}

TEST_CASE("MT.1 worker pool: every task runs once, after its predecessors, under RtScope and FTZ, at every thread count") {
  std::mt19937 rng(7);
  const uint32_t maxThreads = eng::AudioWorkers::logicalCores();
  for (const uint32_t threads : {1u, 2u, 3u, maxThreads}) {
    for (const uint64_t chaos : {uint64_t{0}, uint64_t{11}}) {
      CAPTURE(threads);
      CAPTURE(chaos);
      auto w = pool(threads, chaos, chaos ? 5 : 0);
      uint64_t helped = 0;
      for (int round = 0; round < 40; ++round) {
        const uint32_t n = 1 + static_cast<uint32_t>(rng() % 120);
        eng::TaskGraph g = randomGraph(rng, n, (rng() % 4) * 0.03);
        if (round % 3 == 0) {
          std::vector<uint64_t> cost(n);
          for (auto& c : cost) c = rng() % 100;
          (void)g.rank(cost);
        }
        Probe p;
        p.g = &g;
        p.start.assign(n, 0);
        p.end.assign(n, 0);
        p.runs.assign(n, 0);
        p.spin = 200;
        const uint64_t before = pq::alloc_trap::violationCount();
        {
          pq::RtScope rt;
          pq::DenormalGuard dg;
          w->run(g, {&probeTask, &p});
        }
        CHECK(pq::alloc_trap::violationCount() == before);  // no thread allocated
        for (uint32_t t = 0; t < n; ++t) REQUIRE(p.runs[t] == 1);
        CHECK(p.badOrder.load() == 0);
        CHECK(p.badScope.load() == 0);
        CHECK(p.badFtz.load() == 0);
        for (uint32_t k = 1; k < threads; ++k) helped += p.byWorker[k].load();
      }
      if (threads > 1) CHECK(helped > 0);  // the workers took part
      if (threads == 1) CHECK(w->stats().wakeCalls == 0);
    }
  }
}

TEST_CASE("MT.1 worker pool: a stalled worker delays only the task it holds; parked workers wake per block") {
  eng::AudioWorkers::Config c;
  c.threads = 4;
  c.realtime = false;
  c.stallWorker = 1;
  c.stallMicros = 30000;
  auto made = eng::AudioWorkers::create(c);
  REQUIRE(made.ok());
  auto& w = *made.value();
  eng::TaskGraph g = eng::TaskGraph::build(64, {});
  for (int block = 0; block < 3; ++block) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));  // the workers park
    Probe p;
    p.g = &g;
    p.start.assign(64, 0);
    p.end.assign(64, 0);
    p.runs.assign(64, 0);
    p.spin = 2000;
    const auto t0 = std::chrono::steady_clock::now();
    w.run(g, {&probeTask, &p});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    for (uint32_t t = 0; t < 64; ++t) REQUIRE(p.runs[t] == 1);
    // The block ends when the stalled worker's one task does (≥ 30 ms), not later: everything else ran meanwhile.
    CHECK(ms < 30.0 + 250.0);
  }
  CHECK(w.stats().parks > 0);
  CHECK(w.stats().wakeCalls > 0);
}

TEST_CASE("MT.1 worker pool: shutdown and restart, any number of times") {
  eng::TaskGraph g = eng::TaskGraph::build(16, {{0, 5}, {1, 5}, {5, 9}});
  for (int i = 0; i < 25; ++i) {
    auto w = pool(1 + static_cast<uint32_t>(i % 6));
    Probe p;
    p.g = &g;
    p.start.assign(16, 0);
    p.end.assign(16, 0);
    p.runs.assign(16, 0);
    if (i % 2 == 0) w->run(g, {&probeTask, &p});
    // destroyed here: parked or not, the threads join
  }
  CHECK(eng::AudioWorkers::autoThreads() >= 1);
  CHECK(eng::AudioWorkers::resolveThreads(0) == eng::AudioWorkers::autoThreads());
  CHECK(eng::AudioWorkers::resolveThreads(1000) == eng::AudioWorkers::logicalCores());
}

// ---- The determinism oracle ---------------------------------------------------------------------------------------

namespace {

eng::ProjectCompileOptions compileOptions(float silenceDb = -300.0f) {
  eng::ProjectCompileOptions o;
  o.sampleRate = kSr;
  o.maxBlockFrames = kBlock;
  o.voice.maxVoices = 8;
  o.voice.silenceDb = silenceDb;
  return o;
}

std::vector<eng::TimedNote> phrase(uint32_t k, bool shortNotes) {
  std::vector<eng::TimedNote> n;
  const float base = 110.0f * (1.0f + 0.125f * static_cast<float>(k % 8));
  const int64_t len = shortNotes ? 900 : 6000;
  n.push_back({0, len, base, 0.8f, 0.5f});
  n.push_back({700 + 13 * static_cast<int64_t>(k), len / 2, base * 1.5f, 0.6f, 0.5f});
  n.push_back({2500 + 7 * static_cast<int64_t>(k), len, base * 1.25f, 0.7f, 0.5f});
  return n;
}

// One render of a scenario: the device output, every bus's channel 0 per block, the captured bus and what an
// afterUnits reader saw; how many blocks ran on the pool.
struct Result {
  std::vector<float> out;
  std::vector<float> buses;
  std::vector<float> after;
  std::vector<float> captured;
  std::vector<eng::BusLevel> meters;
  uint64_t parallelBlocks = 0, idleBlocks = 0, fades = 0, zombieRuns = 0, lineCopies = 0;
  uint64_t violations = 0;
};

// VP.10b: a track's phrase plus per-note pressure / timbre ramps (every 512 samples, for each of its 3 note ids).
struct ExprSource {
  eng::NoteListSource notes;
  explicit ExprSource(const std::vector<eng::TimedNote>& n) : notes(n) {}
  static void produce(void* self, int64_t t, uint32_t frames, eng::EventBuffer& out) noexcept {  // RT-safe
    auto& s = *static_cast<ExprSource*>(self);
    s.notes.produce(t, frames, out);
    for (int64_t at = (t + 511) / 512 * 512; at < t + frames; at += 512)
      for (uint32_t id = 1; id <= 3; ++id) {
        const auto f = static_cast<uint32_t>(at - t);
        const float p = 0.5f + 0.5f * std::sin(0.0007f * static_cast<float>(at) + static_cast<float>(id));
        out.push(eng::noteExpression(eng::NoteEventKind::Pressure, f, id, p, 300));
        out.push(eng::noteExpression(eng::NoteEventKind::Timbre, f, id, 1.0f - p, id == 2 ? 0u : 200u));
      }
  }
};

struct Rig {
  std::unique_ptr<Project> proj;
  std::unique_ptr<idle_fixture::Project> idleProj;
  std::vector<std::unique_ptr<eng::NoteListSource>> notes;
  std::vector<std::unique_ptr<ExprSource>> expr;  // VP.10b (Options::expression)
  std::unique_ptr<eng::ProjectCompiler> compiler;
  std::unique_ptr<eng::Timeline> timeline;  // GR.4: the event source / hook of a timeline scenario (outlives program)
  std::unique_ptr<eng::ProjectProgram> program;
  int64_t time = 0;
  uint32_t block = kBlock;  // PX.8: the program's (and render's) block
  Result res;
  std::vector<float> in;  // a device input (track inputs)
};

void afterUnits(void* user, int64_t, uint32_t frames) noexcept {  // RT-safe: the recorder's place (RT.2)
  Rig& r = *static_cast<Rig*>(user);
  const float* x = r.program->recordSource(0, 0);
  for (uint32_t f = 0; f < frames; ++f) r.res.after.push_back(x != nullptr ? x[f] : -1.0f);  // (reserved)
}

// `idleTracks` > 0: the stdlib reverb/delay project (idle_project_fixture.h) instead, compiled to sleep.
std::unique_ptr<Rig> makeRig(const Options& o, eng::AudioWorkers* workers, bool shortNotes = false,
                             float silenceDb = -300.0f, uint32_t idleTracks = 0, uint32_t parallelMinMicros = 0,
                             uint32_t loadPercent = eng::ProjectConfig::kDefaultParallelLoadPercent, bool deadline = false,
                             uint32_t block = kBlock) {
  auto r = std::make_unique<Rig>();
  r->block = block;
  eng::ProjectCompileOptions co = compileOptions(silenceDb);
  co.maxBlockFrames = block;
  const graph::ProjectGraph* pg = nullptr;
  if (idleTracks > 0) {
    r->idleProj = idle_fixture::makeProject(idleTracks);
    REQUIRE(r->idleProj != nullptr);
    co.voice.releaseTimeoutMs = 60.0f;
    co.sleep = true;
    pg = &r->idleProj->graph;
  } else {
    r->proj = project_fixture::makeProject(o);
    REQUIRE(r->proj != nullptr);
    pg = &r->proj->graph;
  }
  r->compiler = std::make_unique<eng::ProjectCompiler>(co);
  auto b = r->compiler->build(*pg);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectBuild build = std::move(b.value());
  // RT.2: record source 0 is the master's bus (what afterUnits reads), as a recording track's cable would be.
  build.layout.busRecord.assign(build.layout.busWidth.size(), eng::kNoBusValue);
  build.layout.busRecord[build.layout.outputBus] = 0;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = block;
  pc.numOut = 2;
  pc.parallelMinMicros = parallelMinMicros;  // 0: every block on the pool
  pc.parallelLoadPercent = loadPercent;        // PX.3: with `deadline` (a device's pool)
  pc.afterUnits = {&afterUnits, r.get()};
  pc.numClipSlots = 4;
  for (uint32_t k = 0; k < (idleTracks > 0 ? idleTracks : o.numTracks); ++k) {
    if (o.expression && idleTracks == 0) {
      r->expr.push_back(std::make_unique<ExprSource>(phrase(k, shortNotes)));
      pc.eventSources.push_back({&ExprSource::produce, r->expr.back().get()});
      continue;
    }
    r->notes.push_back(std::make_unique<eng::NoteListSource>(idleTracks > 0 ? idle_fixture::chord(k) : phrase(k, shortNotes)));
    pc.eventSources.push_back(r->notes.back()->source());
  }
  auto prog = eng::ProjectProgram::create(pc, build.layout);
  REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? "" : prog.error().message));
  r->program = std::move(prog.value());
  r->program->setWorkers(workers, deadline);
  for (uint32_t u = 0; u < build.images.size(); ++u) {
    auto pub = r->program->publish(u, std::move(build.images[u]));
    REQUIRE_MESSAGE(pub.ok(), (pub.ok() ? "" : pub.error().message));
  }
  r->res.after.reserve(1 << 21);
  r->in.resize(block);
  return r;
}

void render(Rig& r, uint32_t frames, bool capture = false) {
  std::vector<float> l(r.block), rr(r.block), cap(frames + r.block);
  float* outs[2] = {l.data(), rr.data()};
  float* capCh[1] = {cap.data()};
  const eng::ProjectProgram::CaptureTap tap{r.program->layout().outputBus, 1, capCh};
  if (capture) r.program->setCapture({&tap, 1});
  const float* ins[1] = {r.in.data()};
  uint32_t done = 0;
  while (done < frames) {
    const uint32_t n = std::min(r.block, frames - done);
    for (uint32_t f = 0; f < n; ++f) r.in[f] = 0.25f * static_cast<float>(((r.time + f) % 97) - 48) / 48.0f;
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.in = ins;
    ab.numIn = 1;
    ab.frames = n;
    ab.frameTime = r.time;
    if (capture) r.program->setCaptureOffset(done);
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      r.program->process(ab);
    }
    r.res.violations += pq::alloc_trap::violationCount() - before;
    r.res.parallelBlocks += r.program->ranParallel() ? 1 : 0;
    r.res.out.insert(r.res.out.end(), l.begin(), l.begin() + n);
    r.res.out.insert(r.res.out.end(), rr.begin(), rr.begin() + n);
    for (uint32_t b = 0; b < r.program->numBuses(); ++b) {
      const float* x = r.program->bus(b, 0);
      r.res.buses.insert(r.res.buses.end(), x, x + n);
    }
    r.time += n;
    done += n;
  }
  if (capture) {
    r.program->setCapture({});
    r.res.captured.insert(r.res.captured.end(), cap.begin(), cap.begin() + frames);
  }
  r.program->collect();
}

void finish(Rig& r) {
  std::vector<uint32_t> buses;
  for (uint32_t b = 0; b < r.program->layout().busWidth.size(); ++b) buses.push_back(b);
  r.res.meters.resize(buses.size());
  r.program->readMeters(buses, r.res.meters);
  for (uint32_t u = 0; u < r.program->numUnits(); ++u) {
    r.res.idleBlocks += r.program->unitStats(u).idleBlocks;
    r.res.fades += r.program->unitStats(u).crossfades;
  }
  r.res.zombieRuns = r.program->stats().zombieRuns;
  r.res.lineCopies = r.program->stats().lineCopies;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), sizeof(float) * a.size()) == 0);
}

bool sameMeters(const std::vector<eng::BusLevel>& a, const std::vector<eng::BusLevel>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    // SW.B4: field by field, bits of each float (memcmp also compared BusLevel's padding bytes after `channels`).
    if (a[i].channels != b[i].channels || a[i].nonFinite != b[i].nonFinite ||
        std::memcmp(a[i].peak, b[i].peak, sizeof a[i].peak) != 0 ||
        std::memcmp(a[i].meanSquare, b[i].meanSquare, sizeof a[i].meanSquare) != 0)
      return false;
  return true;
}

// The oracle: `scenario(workers)` renders a project and returns its Result. Run at 1 thread (no pool), then at 2 and
// every logical core, each with two chaos seeds (random ready order, 0 … 30 µs before each task): bit for bit equal.
template <class F>
Result oracle(F&& scenario) {
  const Result ref = scenario(nullptr);
  CHECK(ref.violations == 0);
  CHECK(ref.parallelBlocks == 0);
  CHECK_FALSE(ref.out.empty());
  for (const uint32_t threads : {2u, eng::AudioWorkers::logicalCores()}) {
    for (const uint64_t seed : {uint64_t{3}, uint64_t{1001}}) {
      CAPTURE(threads);
      CAPTURE(seed);
      auto w = pool(threads, seed, 30);
      const Result r = scenario(w.get());
      CHECK(r.violations == 0);
      CHECK(r.parallelBlocks > 0);
      CHECK(sameBits(r.out, ref.out));
      CHECK(sameBits(r.buses, ref.buses));
      CHECK(sameBits(r.after, ref.after));
      CHECK(sameBits(r.captured, ref.captured));
      CHECK(sameMeters(r.meters, ref.meters));
      CHECK(r.idleBlocks == ref.idleBlocks);
      CHECK(r.fades == ref.fades);
      CHECK(r.zombieRuns == ref.zombieRuns);
      CHECK(r.lineCopies == ref.lineCopies);
    }
  }
  return ref;
}

void editLevel(Project& p, uint32_t track, double level) {
  graph::Patch& tp = *p.trackPatches[track];
  bool done = false;
  for (graph::NodeIndex n = 0; n < tp.nodeCount() && !done; ++n)
    if (tp.node(n).kind == graph::NodeKind::Const && tp.constant(n).literal == 0.15) {
      tp.constant(n) = graph::Constant::real(level);
      done = true;
    }
  REQUIRE(done);
}

// Removes track k from the graph (its wires go; later indices shift down).
void removeTrack(graph::ProjectGraph& g, uint32_t k) {
  std::erase_if(g.wires, [k](const graph::ProjectWire& w) { return w.from.track == k || w.to.track == k; });
  auto fix = [k](graph::ProjectPort& p) {
    if (p.track != graph::kNone && p.track > k) --p.track;
  };
  for (graph::ProjectWire& w : g.wires) {
    fix(w.from);
    fix(w.to);
  }
  fix(g.output);
  for (graph::ProjectPort& p : g.taps) fix(p);
  g.tracks.erase(g.tracks.begin() + k);
}

void publishTopology(Rig& r) {
  auto tb = r.compiler->rebuild(r.proj->graph, {});
  REQUIRE_MESSAGE(tb.ok(), (tb.ok() ? "" : tb.error().message));
  tb.value().layout.busRecord.assign(tb.value().layout.busWidth.size(), eng::kNoBusValue);
  tb.value().layout.busRecord[tb.value().layout.outputBus] = 0;
  auto st = r.program->publishTopology(tb.value().layout, std::move(tb.value().units));
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? "" : st.error().message));
}

void compensate(Rig& r, uint32_t track, int32_t delayFrames) {
  const auto lat = r.compiler->latencies();
  std::vector<int32_t> offset(r.program->numUnits(), 0);
  offset[r.compiler->partition().unitOf[track]] = -delayFrames;  // Track Delay (ProjectLink's mapping)
  REQUIRE(r.program->setCompensation(eng::planCompensation(r.program->layout(), lat, offset)).ok());
}

}  // namespace

// VP.4: plugin slots on the pool. Two tracks each through a pq_test_fx (VST3, CLAP), a third reading both through
// another (VST3), the master. Each scenario run makes its own instances (fresh state), so every thread count renders the
// same plugin history: bit for bit, never two calls of one instance at once (contended), once per block (calls).
Result pluginScenario(eng::AudioWorkers* w) {
  using pq::plugins::PluginFormat;
  const char* text = R"(
patch PA {
  param g = 0.3 [0..1]
  out out : audio global stereo
  out = plugin(0, 0, sine(phasor(220Hz)) * g, 0, 0, 1, g)
}
patch PB {
  out out : audio global stereo
  out = plugin(1, 0, sine(phasor(331Hz)) * 0.25)
}
patch PC {
  in in : audio global stereo
  out out : audio global stereo
  out = plugin(2, 0, in)
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  auto pr = graph::parseDetailed(text, "plugins.pqp");
  REQUIRE(pr.ok());
  std::vector<std::unique_ptr<pq::plugins::HostedPlugin>> hosts;
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap, PluginFormat::Vst3}) {
    auto h = pq::plugins::HostedPlugin::create(pqt::describeOne(pqt::fxPath(f)), kSr, kBlock);
    REQUIRE(h.ok());
    hosts.push_back(std::move(*h));
  }
  std::vector<std::atomic<eng::PluginSlot*>> slots(hosts.size());  // (Resources::plugins: atomics, VP.13a)
  for (size_t i = 0; i < hosts.size(); ++i) slots[i].store(&hosts[i]->slot());
  eng::Resources res;
  res.plugins = slots;
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "PA", patches[0].get(), graph::TrackRole::Audio, graph::kNone});
  g.tracks.push_back({2, "PB", patches[1].get(), graph::TrackRole::Audio, graph::kNone});
  g.tracks.push_back({3, "PC", patches[2].get(), graph::TrackRole::Group, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  using W = graph::WireKind;
  g.wires.push_back({{0, "out"}, {2, "in"}, W::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, W::Audio});
  g.wires.push_back({{2, "out"}, {3, "in"}, W::Audio});
  g.output = {3, "out"};
  eng::ProjectCompileOptions co = compileOptions();
  co.resources = &res;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result res2;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  int64_t time = 0;
  constexpr uint32_t kBlocks = 150;
  for (uint32_t k = 0; k < kBlocks; ++k) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = time;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    res2.violations += pq::alloc_trap::violationCount() - before;
    res2.parallelBlocks += program.ranParallel() ? 1 : 0;
    res2.out.insert(res2.out.end(), l.begin(), l.end());
    res2.out.insert(res2.out.end(), r.begin(), r.end());
    time += kBlock;
  }
  program.collect();
  for (auto& h : hosts) {
    CHECK(h->slot().calls() == kBlocks);
    CHECK(h->slot().contended() == 0);
  }
  float peak = 0.0f;
  for (float v : res2.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.1f);
  return res2;
}

TEST_CASE("VP.4 oracle: two plugin tracks and one reading both, on the pool") { oracle(pluginScenario); }

// VP.5: pitch out on the pool. Two instrument tracks, each pq_test_synth (VST3 in MPE, CLAP in Tuning) behind an event
// slot (a plain unit with events), their notes gliding (Pitch ramps every 512 frames: points every 32 frames) with
// pressure ramps, and a third (the CLAP synth in Raw) with plain notes; the master sums them. Fresh instances per run:
// bit for bit at every thread count, every block under RtScope (the translator allocates nothing).
struct GlideSource {
  eng::NoteListSource notes;
  float base;
  GlideSource(const std::vector<eng::TimedNote>& n, float b) : notes(n), base(b) {}
  static void produce(void* self, int64_t t, uint32_t frames, eng::EventBuffer& out) noexcept {  // RT-safe
    auto& s = *static_cast<GlideSource*>(self);
    s.notes.produce(t, frames, out);
    for (int64_t at = (t + 511) / 512 * 512; at < t + frames; at += 512)
      for (uint32_t id = 1; id <= 3; ++id) {
        const auto f = static_cast<uint32_t>(at - t);
        const float c = 80.0f * std::sin(0.0011f * static_cast<float>(at) + static_cast<float>(id));
        out.push(eng::notePitch(f, id, s.base * (1.0f + 0.25f * float(id - 1)) * std::exp2(c / 1200.0f), 300,
                                eng::RampShape::SCurve));
        out.push(eng::noteExpression(eng::NoteEventKind::Pressure, f, id, 0.5f + 0.4f * std::sin(0.0005f * float(at)), 200));
      }
  }
};

Result pitchOutScenario(eng::AudioWorkers* w) {
  using pq::plugins::PitchOutMode;
  using pq::plugins::PluginFormat;
  const char* text = R"(
patch S {
  out out : audio global stereo
  out = plugin(0, 0)
}
patch T {
  out out : audio global stereo
  out = plugin(1, 0)
}
patch R {
  out out : audio global stereo
  out = plugin(2, 0)
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  auto pr = graph::parseDetailed(text, "pitch_out.pqp");
  REQUIRE(pr.ok());
  std::vector<std::unique_ptr<pq::plugins::HostedPlugin>> hosts;
  const std::pair<PluginFormat, PitchOutMode> kinds[] = {
      {PluginFormat::Vst3, PitchOutMode::Mpe}, {PluginFormat::Clap, PitchOutMode::Tuning}, {PluginFormat::Clap, PitchOutMode::Raw}};
  for (const auto& [f, m] : kinds) {
    auto h = pq::plugins::HostedPlugin::create(pqt::describeOne(pqt::synthPath(f)), kSr, kBlock);
    REQUIRE(h.ok());
    (*h)->setPitchOut(m);
    hosts.push_back(std::move(*h));
  }
  std::vector<std::atomic<eng::PluginSlot*>> slots(hosts.size());  // (Resources::plugins: atomics, VP.13a)
  for (size_t i = 0; i < hosts.size(); ++i) slots[i].store(&hosts[i]->slot());
  eng::Resources res;
  res.plugins = slots;
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  for (uint32_t k = 0; k < 3; ++k) {
    graph::ProjectTrack t{k + 1, std::string(1, "STR"[k]), patches[k].get(), graph::TrackRole::Instrument, k};
    g.tracks.push_back(t);
  }
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompileOptions co = compileOptions();
  co.resources = &res;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  std::vector<std::unique_ptr<GlideSource>> sources;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  for (uint32_t k = 0; k < 3; ++k) {
    std::vector<eng::TimedNote> n{{0, 9000, 0.0f, 0.8f, 0.5f}, {700 + 13 * int64_t(k), 4000, 0.0f, 0.6f, 0.5f},
                                  {2500, 7000, 0.0f, 0.7f, 0.5f}};
    const float base = 196.0f * (1.0f + 0.1f * float(k));
    for (size_t i = 0; i < n.size(); ++i) n[i].hz = base * (1.0f + 0.25f * float(i));
    sources.push_back(std::make_unique<GlideSource>(n, base));
    pc.eventSources.push_back({&GlideSource::produce, sources.back().get()});
  }
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 200;  // 12 800 frames: every note has ended
  for (uint32_t k = 0; k < kBlocks; ++k) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  for (auto& h : hosts) {
    CHECK(h->slot().calls() == kBlocks);
    CHECK(h->slot().contended() == 0);
    CHECK(h->pitchOut().held() == 0);  // every note ended (none stuck)
    CHECK(h->pitchOut().dropped() == 0);
  }
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("VP.5 oracle: pitch out (MPE, Tuning, Raw) with gliding notes, on the pool") { oracle(pitchOutScenario); }

// SI.1: the widen atom on the pool. Three tracks, each noise through a `widen` whose g is a param that moves every few
// blocks (the compiler's ramp into its block input, the g = 0 fast path and the lines' cold start included), and a
// fourth reading two of them through another; the master sums. Each unit's lines are its own state: bit for bit.
Result widenScenario(eng::AudioWorkers* w) {
  const char* text = R"(
patch WA {
  param g = 0 [-2..2]
  out out : audio global stereo
  a = noise(seed: 11) * 0.3
  b = noise(seed: 12) * 0.3
  x = widen(a, b, g)
  out = pack(x, x.right)
}
patch WB {
  param g = 1 [-2..2]
  out out : audio global stereo
  a = noise(seed: 21) * 0.3
  x = widen(a, a, g)
  out = pack(x, x.right)
}
patch WC {
  param g = -0.5 [-2..2]
  in in : audio global stereo
  out out : audio global stereo
  x = widen(channel(in, 0), channel(in, 1), g)
  out = pack(x, x.right)
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  auto pr = graph::parseDetailed(text, "widen.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 240;
  const float steps[] = {0.0f, 1.0f, 2.0f, 0.0f, -1.5f, 0.4f};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 20 == 1)  // (after a block: the images are in) every unit's g: a different step of the list (0 among them: the
                      // lines empty and refill)
      for (uint32_t u = 0; u < 3; ++u) {  // (each patch's one param)
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 20 + u) % 6];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("SI.1 oracle: widen on three tracks and one reading two of them, g stepping (0 included), on the pool") { oracle(widenScenario); }

// TD.1: the transient atom on the pool. Three tracks of noise bursts through a `transient` whose threshold is a param
// stepping every few blocks (amount and bang out), a fourth detecting two of them; the master sums. Each unit's detector
// state is its own: bit for bit.
Result transientScenario(eng::AudioWorkers* w) {
  const char* text = R"(
patch WA {
  param g = 0.5 [0..1]
  out out : audio global stereo
  a = noise(seed: 11) * gate_to_real(phasor(4) < 0.1) * 0.5
  b = noise(seed: 12) * gate_to_real(phasor(5) < 0.1) * 0.5
  x = transient(a, b, g)
  out = pack(x, gate_to_real(x.bang))
}
patch WB {
  param g = 0.3 [0..1]
  out out : audio global stereo
  a = noise(seed: 21) * gate_to_real(phasor(3) < 0.05) * 0.4
  x = transient(a, a, g, focus: 3000)
  out = pack(x, gate_to_real(x.bang))
}
patch WC {
  param g = 0.7 [0..1]
  in in : audio global stereo
  out out : audio global stereo
  x = transient(channel(in, 0), channel(in, 1), g)
  out = pack(x, gate_to_real(x.bang))
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
 auto pr = graph::parseDetailed(text, "transient.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 240;
  const float steps[] = {0.5f, 0.2f, 0.9f, 0.0f, 0.6f, 0.4f};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 20 == 1)  // (after a block: the images are in) every unit's threshold: a different step of the list
      for (uint32_t u = 0; u < 3; ++u) {  // (each patch's one param)
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 20 + u) % 6];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("TD.1 oracle: transient on three tracks and one reading two of them, the threshold stepping, on the pool") { oracle(transientScenario); }

// DR.1: drum kits on the pool. Two instrument tracks whose voices each run every pad (a pad sounds when voice.key is
// its key: the Drum Sampler's shape, pq/document/drum_kit.h), a busy pattern over several pads per track (more notes
// than voices: stealing), each track with its own choke groups (VoiceConfig::choke through ProjectTrack::choke: the
// closed hat cuts the open hat; a pad that cuts itself), the master. The voice engines are per unit, so the chokes of
// one track never touch the other's: bit for bit at every thread count, and not the unchoked render.
struct DrumSource {
  struct Hit {
    int64_t at;
    int16_t key;
    float velocity;
  };
  std::vector<Hit> hits;  // by time
  int64_t length = 2400;  // each note's length
  size_t on = 0, off = 0;
  static void produce(void* self, int64_t t, uint32_t frames, eng::EventBuffer& out) noexcept {  // RT-safe
    auto& s = *static_cast<DrumSource*>(self);
    // (Offs before ons at the same frame, as a sequencer sends them.)
    for (; s.off < s.hits.size() && s.hits[s.off].at + s.length < t + frames; ++s.off)
      out.push(eng::noteOff(static_cast<uint32_t>(std::max<int64_t>(0, s.hits[s.off].at + s.length - t)), static_cast<uint32_t>(s.off + 1)));
    for (; s.on < s.hits.size() && s.hits[s.on].at < t + frames; ++s.on) {
      eng::NoteEvent e = eng::noteOn(static_cast<uint32_t>(std::max<int64_t>(0, s.hits[s.on].at - t)), static_cast<uint32_t>(s.on + 1),
                                     65.4f * static_cast<float>(s.hits[s.on].key - 35), s.hits[s.on].velocity);
      e.key = s.hits[s.on].key;
      out.push(e);
    }
  }
};

Result drumKitScenario(eng::AudioWorkers* w, bool choke) {
  const char* text = R"(
patch KitA {
  out out : audio global stereo
  g = gate_to_real(voice.gate) * voice.velocity
  k = voice.key
  kick = sine(phasor(60)) * gate_to_real(k == 36)
  snare = sine(phasor(190)) * gate_to_real(k == 37)
  hat = sine(phasor(4100)) * gate_to_real(k == 38)
  open = sine(phasor(3300)) * gate_to_real(k == 39)
  tom = sine(phasor(120)) * gate_to_real(k == 40)
  perc = sine(phasor(700)) * gate_to_real(k == 41)
  out = pack(voice_sum((kick + hat + tom) * g), voice_sum((snare + open + perc) * g))
}
patch KitB {
  out out : audio global stereo
  g = gate_to_real(voice.gate) * voice.velocity
  k = voice.key
  a = sine(phasor(90)) * gate_to_real(k == 36)
  b = sine(phasor(1500)) * gate_to_real(k == 45)
  c = sine(phasor(520)) * gate_to_real(k == 50)
  out = pack(voice_sum((a + c) * g), voice_sum((b + c) * g))
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  auto pr = graph::parseDetailed(text, "drums.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "KitA", patches[0].get(), graph::TrackRole::Instrument, 0});
  g.tracks.push_back({2, "KitB", patches[1].get(), graph::TrackRole::Instrument, 1});
  g.tracks.push_back({3, "M", patches[2].get(), graph::TrackRole::Master, graph::kNone});
  if (choke) {
    std::array<uint8_t, 128> a{}, b{};
    a[38] = 1;  // the hats
    a[39] = 1;
    b[45] = 2;  // a pad that cuts itself
    g.tracks[0].choke = std::make_shared<const std::array<uint8_t, 128>>(a);
    g.tracks[1].choke = std::make_shared<const std::array<uint8_t, 128>>(b);
  }
  for (uint32_t k = 0; k < 2; ++k) g.wires.push_back({{k, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.output = {2, "out"};
  eng::ProjectCompiler compiler(compileOptions(-90.0f));  // (8 voices per kit: the pattern steals)
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  // A bar of 16ths every 1500 samples: hats on every step (open on the last of each beat), kick / snare / tom / perc
  // over them; kit B: a pad retriggering itself faster than it rings, two others.
  DrumSource a, bsrc;
  for (int64_t s = 0; s < 64; ++s) {
    const int64_t at = s * 1500 + 3;
    a.hits.push_back({at, static_cast<int16_t>(s % 4 == 3 ? 39 : 38), s % 2 == 0 ? 0.8f : 0.5f});
    if (s % 8 == 0) a.hits.push_back({at, 36, 0.9f});
    if (s % 8 == 4) a.hits.push_back({at + 1, 37, 0.85f});
    if (s % 16 == 6) a.hits.push_back({at + 2, 40, 0.7f});
    if (s % 16 == 11) a.hits.push_back({at, 41, 0.6f});
    bsrc.hits.push_back({s * 1500 + 700, 45, 0.6f});
    if (s % 3 == 0) bsrc.hits.push_back({s * 1500 + 710, 36, 0.7f});
    if (s % 5 == 2) bsrc.hits.push_back({s * 1500 + 720, 50, 0.5f});
  }
  a.length = 5000;     // (the open hat still held when the next closed one comes)
  bsrc.length = 4000;  // (pad 45 still held at its next note)
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  pc.eventSources.push_back({&DrumSource::produce, &a});
  pc.eventSources.push_back({&DrumSource::produce, &bsrc});
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? "" : prog.error().message));
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 1600;  // the bar and its tails
  for (uint32_t k = 0; k < kBlocks; ++k) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("DR.1 oracle: two drum kits (every voice runs every pad, a busy pattern, stealing, choke groups per track) on the pool") {
  const Result ref = oracle([](eng::AudioWorkers* w) { return drumKitScenario(w, true); });
  const Result open = drumKitScenario(nullptr, false);
  CHECK_FALSE(sameBits(ref.out, open.out));  // the choke groups cut something
}

// DQ.1a: voice cones on the pool (pq/graph/schedule.h "Voice cones"). A keyed kit whose pads are cones — each pad a
// rise-triggered, z1-decayed envelope shaping a stateless tone, on its key — played by two tracks (busy, overlapping
// tails, stealing): a voice skips every pad it does not play once that pad's envelope has decayed. Bit for bit at every
// thread count; within 1e-6 of the same project with the cones off (a skipped pad's ≤ ε residue is flushed); and the
// cones did skip.
Result conesScenario(eng::AudioWorkers* w, bool cones, uint64_t* skips) {
  std::string text = "patch Kit {\n  out out : audio global stereo\n  k = voice.key\n";
  const int keys[6] = {36, 37, 38, 39, 40, 41};
  std::string left = "0", right = "0";
  for (int i = 0; i < 6; ++i) {
    const std::string n = std::to_string(i), key = std::to_string(keys[i]);
    text += "  e" + n + " = max(gate_to_real(rise(and(voice.gate, k == " + key + "))), z1(e" + n + ") * " +
            std::to_string(0.9990 + 0.0001 * i) + ")\n";
    text += "  p" + n + " = sin(e" + n + " * " + std::to_string(30 + 11 * i) + ") * e" + n + "\n";
    (i % 2 == 0 ? left : right) += " + p" + n;
  }
  text += "  out = pack(voice_sum((" + left + ") * voice.velocity), voice_sum((" + right + ") * voice.velocity))\n}\n";
  text += "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "cones.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& q : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(q)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "KitA", patches[0].get(), graph::TrackRole::Instrument, 0});
  g.tracks.push_back({2, "KitB", patches[0].get(), graph::TrackRole::Instrument, 1});
  g.tracks.push_back({3, "M", patches[1].get(), graph::TrackRole::Master, graph::kNone});
  for (uint32_t k = 0; k < 2; ++k) g.wires.push_back({{k, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.output = {2, "out"};
  eng::ProjectCompileOptions co = compileOptions(-90.0f);  // (8 voices per kit: the pattern steals)
  co.voiceCones = cones;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  DrumSource a, bsrc;
  for (int64_t st = 0; st < 48; ++st) {
    a.hits.push_back({st * 1100 + 5, static_cast<int16_t>(36 + (st * 5) % 6), st % 2 == 0 ? 0.8f : 0.5f});
    if (st % 3 == 0) a.hits.push_back({st * 1100 + 9, static_cast<int16_t>(36 + (st + 2) % 6), 0.6f});
    bsrc.hits.push_back({st * 1700 + 300, static_cast<int16_t>(36 + (st * 7 + 1) % 6), 0.7f});
  }
  a.length = 3000;
  bsrc.length = 900;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  pc.eventSources.push_back({&DrumSource::produce, &a});
  pc.eventSources.push_back({&DrumSource::produce, &bsrc});
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? "" : prog.error().message));
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  std::vector<const eng::ProgramImage*> images;
  for (uint32_t u = 0; u < b.value().images.size(); ++u) {
    images.push_back(b.value().images[u].image.get());
    REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  }
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 900;
  for (uint32_t k = 0; k < kBlocks; ++k) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  if (skips != nullptr) {
    *skips = 0;
    for (const eng::ProgramImage* im : images)
      if (const eng::SleepStats* ss = im->sleepStats()) *skips += ss->coneSkips;
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("DQ.1a oracle: keyed kits whose pads are voice cones (busy, overlapping tails, stealing) on the pool; as without the cones") {
  const Result ref = oracle([](eng::AudioWorkers* w) { return conesScenario(w, true, nullptr); });
  uint64_t skips = 0, none = 0;
  const Result on = conesScenario(nullptr, true, &skips);
  const Result off = conesScenario(nullptr, false, &none);
  CHECK(sameBits(on.out, ref.out));
  CHECK(skips > 100);  // (cones x voice groups x blocks found asleep: 587 at the time of writing)
  CHECK(none == 0);
  REQUIRE(on.out.size() == off.out.size());
  double worst = 0.0;
  for (size_t i = 0; i < on.out.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(on.out[i]) - off.out[i]));
  CHECK(worst < 1e-6);
}

// DR.3: Drum Sequencer stages on the pool. Two instrument tracks whose event sources each run a note-stage chain with
// a DrumSeqStage (as Engine::onSlot runs a slot's chain: on the worker that runs the unit) — a held gate note, the
// bar's pattern built by drumBar on that worker at every bar (≈ 45 KiB of its stack), played on the kit's keys. Each
// stage's state is its own; what they share is read-only during a block: one DrumSeqImage (the figure of a 3L 5s
// section, the kit), the tempo map, a region warp's pool. Track A plays straight 16ths, track B the section through
// the warp. Bit for bit at every thread count, RtScope on every block.
struct DrumSeqSource {
  eng::NoteStageChain chain{512};
  const pq::TempoMap* tempo = nullptr;
  pq::TimeWarp warp;
  pq::TimeWarp warpBar, warpBeat;  // GL.1: the groove's layers alone (the per-drum Follow)
  int64_t gateOn = 0, gateOff = 0;
  std::vector<float> params = {0.5f};  // DF.1: the stage's mapped slots (set between blocks, read-only in one)
  static void produce(void* self, int64_t t, uint32_t frames, eng::EventBuffer& out) noexcept {  // RT-safe
    auto& s = *static_cast<DrumSeqSource*>(self);
    s.chain.input().clear();
    if (s.gateOn >= t && s.gateOn < t + frames) s.chain.input().push(eng::noteOn(static_cast<uint32_t>(s.gateOn - t), 7, 261.6f, 0.9f));
    if (s.gateOff >= t && s.gateOff < t + frames) s.chain.input().push(eng::noteOff(static_cast<uint32_t>(s.gateOff - t), 7));
    const eng::ClockSegment seg{0, frames, true, t};  // the song plays from engine time 0
    eng::NoteStageBlock b;
    b.time = t;
    b.frames = frames;
    b.clock.tempo = s.tempo;
    b.clock.sampleRate = kSr;
    b.clock.bpm = 300.0;
    b.clock.segments = &seg;
    b.clock.numSegments = 1;
    b.clock.warp = s.warp;
    b.clock.warpBar = s.warpBar;
    b.clock.warpBeat = s.warpBeat;
    b.params = s.params;
    (void)s.chain.run(b, out);
  }
};

// DF.1 (`live`): live changes on the workers — A's Density slot moves (steps, then a ramp every block: the rate limit),
// B gets a new image mid-bar through its mailbox (another kit key, the section's steps 8 → 12), posted between blocks
// as the link does: each stage rebuilds its running bar from the playhead on the worker that runs it.
Result drumSeqScenario(eng::AudioWorkers* w, uint64_t* barsBuilt = nullptr, bool live = false, uint64_t* liveRebuilds = nullptr) {
  const char* text = R"(
patch KitA {
  out out : audio global stereo
  g = gate_to_real(voice.gate) * voice.velocity
  k = voice.key
  kick = sine(phasor(60)) * gate_to_real(k == 36)
  snare = sine(phasor(190)) * gate_to_real(k == 37)
  hat = sine(phasor(4100)) * gate_to_real(k == 38)
  open = sine(phasor(3300)) * gate_to_real(k == 39)
  tom = sine(phasor(120)) * gate_to_real(k == 40)
  crash = sine(phasor(700)) * gate_to_real(k == 41)
  out = pack(voice_sum((kick + hat + tom) * g), voice_sum((snare + open + crash) * g))
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  auto pr = graph::parseDetailed(text, "drumseq.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "KitA", patches[0].get(), graph::TrackRole::Instrument, 0});
  g.tracks.push_back({2, "KitB", patches[0].get(), graph::TrackRole::Instrument, 1});
  g.tracks.push_back({3, "M", patches[1].get(), graph::TrackRole::Master, graph::kNone});
  for (uint32_t k = 0; k < 2; ++k) g.wires.push_back({{k, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.output = {2, "out"};
  eng::ProjectCompiler compiler(compileOptions(-90.0f));
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  // The shared read-only data: 300 BPM (a bar is 38400 samples), a 3L 5s section played at L : s = 2 : 1, the kit.
  const pq::TempoPoint tp[] = {{0, 300.0}};
  const pq::TempoMap tempo = pq::TempoMap::create(tp).value();
  const pq::Ticks bar = pq::kTicksPerWhole;
  auto image = std::make_shared<eng::DrumSeqImage>();
  for (int r = 0; r <= static_cast<int>(eng::DrumRole::OpenHat); ++r) image->kit.key[static_cast<size_t>(r)] = static_cast<int16_t>(36 + r);
  image->kit.key[static_cast<size_t>(eng::DrumRole::Crash)] = 41;
  image->kit.toms = 1;
  image->kit.tomKey[0] = 40;
  auto straight = std::make_shared<eng::DrumSeqImage>(*image);  // track A: the kit, no section
  eng::DrumSeqSection sec;
  sec.start = 0;
  sec.end = 64 * bar;
  sec.period = bar;
  sec.n = 8;
  const uint8_t cls[8] = {0, 1, 1, 0, 1, 1, 0, 1};
  std::vector<pq::WarpNode> nodes;
  pq::Ticks at = 0;
  for (int k = 0; k < 8; ++k) {
    sec.src[static_cast<size_t>(k)] = k * bar / 8;
    sec.cls[static_cast<size_t>(k)] = cls[k];
    if (k > 0) nodes.push_back({sec.src[static_cast<size_t>(k)], at});
    at += (cls[k] == 0 ? 2 : 1) * (bar / 11);
  }
  image->sections.push_back(sec);
  pq::WarpPool pool;
  const pq::WarpRange range = pool.addWarp(std::vector<pq::WarpPiece>{{pool.addCycle(bar, nodes), 0, 64 * bar, 0}});
  DrumSeqSource a, bsrc;
  eng::DrumSeqParams pa, pb;
  pa.pattern.phrase = 2;  // (a fill and a crash inside the render)
  pb.pattern.phrase = 1;
  pb.pattern.feel = eng::DrumFeel::Push;
  pb.pattern.density = 1.6f;
  pb.pattern.seed = 11;
  std::vector<eng::DrumSeqStage::Mapping> mapA;
  if (live) mapA.push_back({eng::DrumSeqParamId::Density, 0, 2.0f, 0.0f});
  auto boxB = std::make_shared<eng::DrumSeqMailbox>();
  auto sa = std::make_unique<eng::DrumSeqStage>(pa, mapA, straight);
  auto sb = std::make_unique<eng::DrumSeqStage>(pb, std::vector<eng::DrumSeqStage::Mapping>{}, image, live ? boxB : nullptr);
  // B's next image: the open hat on the tom's key, the section's 12 equal steps
  auto nextB = std::make_unique<eng::DrumSeqImage>(*image);
  nextB->kit.key[static_cast<size_t>(eng::DrumRole::OpenHat)] = 40;
  nextB->sections[0].n = 12;
  for (int k = 0; k < 12; ++k) {
    nextB->sections[0].src[static_cast<size_t>(k)] = k * bar / 12;
    nextB->sections[0].cls[static_cast<size_t>(k)] = 0;
  }
  eng::DrumSeqStage* stages[2] = {sa.get(), sb.get()};
  REQUIRE(a.chain.add(std::move(sa)));
  REQUIRE(bsrc.chain.add(std::move(sb)));
  a.tempo = bsrc.tempo = &tempo;
  bsrc.warp = pool.view(range);
  // GL.1: the 3L 5s is the beat layer here (the bar layer straight), so B's kick and snare (Follow Bar by default) play
  // on the written steps while its hats play warped: both step sets per bar, on the workers.
  bsrc.warpBeat = pool.view(range);
  a.gateOn = 100;  // mid-step: the rest of bar 0
  a.gateOff = 95000;
  bsrc.gateOn = 0;
  bsrc.gateOff = 90000;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  pc.eventSources.push_back({&DrumSeqSource::produce, &a});
  pc.eventSources.push_back({&DrumSeqSource::produce, &bsrc});
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? "" : prog.error().message));
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 1700;  // 2.8 bars: the gates end, the tails
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (live) {  // (between blocks: the UI / the link)
      if (k == 300 || k == 700) a.params[0] = k == 300 ? 0.8f : 0.3f;
      if (k >= 900 && k < 1100) a.params[0] = 0.3f + 0.002f * static_cast<float>(k - 900);
      if (k == 450 && nextB) boxB->post(std::move(nextB));
    }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  if (barsBuilt != nullptr) *barsBuilt = stages[0]->barsBuilt() + stages[1]->barsBuilt();
  if (liveRebuilds != nullptr) *liveRebuilds = stages[0]->liveRebuilds() + stages[1]->liveRebuilds();
  return out;
}

TEST_CASE("DR.3 oracle: two Drum Sequencer stages (bars built on the workers, a shared image / tempo map / warp) on the pool" *
          doctest::test_suite("shelved")) {  // OPT K (pq/views/shelved.h)
  oracle([](eng::AudioWorkers* w) { return drumSeqScenario(w); });
  uint64_t bars = 0;
  (void)drumSeqScenario(nullptr, &bars);
  CHECK(bars >= 5);  // drumBar ran on the audio path, several times per track
}

TEST_CASE("DF.1 oracle: Drum Sequencer live changes (a moving slot, a mid-bar image) rebuild on the pool" * doctest::test_suite("shelved")) {
  oracle([](eng::AudioWorkers* w) { return drumSeqScenario(w, nullptr, true); });
  uint64_t live = 0;
  const Result r = drumSeqScenario(nullptr, nullptr, true, &live);
  CHECK(r.violations == 0);
  CHECK(live >= 4);  // two steps + the image + the ramp (rate-limited)
}

// MB.1: the crossover atom on the pool. Three tracks of noise through a `crossover` (5 bands 24 dB, 3 bands 12 dB, a
// fourth reading two of them: 4 bands 6 dB) whose first frequency is a param stepping every few blocks (each step a
// 20 ms ramp: the per-sample design path); the master sums. Each unit's sections are its own: bit for bit.
Result threeUnits(eng::AudioWorkers* w, const char* text, const char* file, const std::array<float, 6>& steps);
Result crossoverScenario(eng::AudioWorkers* w) {
  const char* text = R"(
patch WA {
  param g = 300 [20..20000]
  out out : audio global stereo
  a = noise(seed: 11) * 0.5
  b = noise(seed: 12) * 0.5
  x = crossover(a, b, bands: 5, slope: 24, f1: g, f2: 800, f3: 2000, f4: 6000)
  out = pack(x.b1 + x.b3 * 0.5 + x.b5, x.b2r + x.b4r)
}
patch WB {
  param g = 1000 [20..20000]
  out out : audio global stereo
  a = noise(seed: 21) * 0.4
  x = crossover(a, a, bands: 3, slope: 12, f1: g, f2: 4000)
  out = pack(x.b1 - x.b2, x.b3r)
}
patch WC {
  param g = 500 [20..20000]
  in in : audio global stereo
  out out : audio global stereo
  x = crossover(channel(in, 0), channel(in, 1), bands: 4, slope: 6, f1: g, f2: 1500, f3: 5000)
  out = pack(x.b1 + x.b4, x.b2r * 0.5 + x.b3r)
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  return threeUnits(w, text, "crossover.pqp", {300.0f, 100.0f, 1200.0f, 50.0f, 700.0f, 400.0f});
}
// Three tracks (the third reads the other two) into a master (the file's fourth patch), each one's first param stepping through
// `steps`. (MC.1: shared by the crossover and the level_gain scenario.)
Result threeUnits(eng::AudioWorkers* w, const char* text, const char* file, const std::array<float, 6>& steps) {
  auto pr = graph::parseDetailed(text, file);
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 240;
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 20 == 1)  // (after a block: the images are in) every unit's first param: a different step of the list
      for (uint32_t u = 0; u < 3; ++u) {  // (each patch's one param)
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 20 + u) % 6];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("MB.1 oracle: crossover on three tracks and one reading two of them, a frequency stepping, on the pool") { oracle(crossoverScenario); }

// MC.1: the level_gain atom on the pool: three tracks (OTT's middle band, a gate reading its Peak, one reading both of them), the
// upper threshold a param that steps every few blocks; each unit's followers are its own: bit for bit.
Result levelGainScenario(eng::AudioWorkers* w) {
  const char* text = R"(
patch LA {
  param g = -30 [-80..0]
  out out : audio global stereo
  a = noise(seed: 11) * sine(phasor(3Hz)) * 0.5
  x = level_gain(a, a * 0.7, input: 1.8, above: g, aboveSlope: -0.985, below: -41.75, belowSlope: 0.76, attack: 0.02236, release: 0.28236)
  out = pack(x.out, x.right)
}
patch LB {
  param g = -20 [-80..0]
  out out : audio global stereo
  a = noise(seed: 21) * sine(phasor(5Hz)) * 0.4
  x = level_gain(a, a, above: 0, below: g, belowSlope: -2, attack: 0.001, release: 0.05, detector: 0)
  out = pack(x.out, x.right)
}
patch LC {
  param g = -24 [-80..0]
  in in : audio global stereo
  out out : audio global stereo
  x = level_gain(channel(in, 0), channel(in, 1), above: g, aboveSlope: -0.5, knee: 12, amount: 0.8)
  out = pack(x.out, x.right)
}
patch M {
  in in : audio global stereo
  out out : audio global stereo
  out = in
}
)";
  return threeUnits(w, text, "level_gain.pqp", {-30.0f, -12.0f, -50.0f, -24.0f, -6.0f, -40.0f});
}

TEST_CASE("MC.1 oracle: level_gain on three tracks and one reading two of them, a threshold stepping, on the pool") { oracle(levelGainScenario); }

// SL.1: what the lowering makes of a STEREO-LANE cable, on the pool — per unit a stereo pair fanned out to 4 stereo
// lanes (8 channels: L R L R …), the Matrix's Mix of 4 lanes on the left channels and on the right ones (the butterflies
// of (2i + e, 2j + e), Mix a param that moves every few blocks), one whole-sample delay on the 8 channels with a lane's
// time on both of its channels, a lane mask (lane 1's two channels pass around the delay) and Merge's fold-down. Two
// source tracks, a third doing the same to their sum, the master: each unit's 8 delay lines are its own state.
Result stereoLanesScenario(eng::AudioWorkers* w) {
  const char* body = R"(
  s = sin(mix * 0.7853981633974483)
  c = sqrt(max(1 - s * s, 0))
  x = (l, r, l, r, l, r, l, r)
  p0 = c * x[0] - s * x[2]
  p1 = c * x[1] - s * x[3]
  p2 = s * x[0] + c * x[2]
  p3 = s * x[1] + c * x[3]
  p4 = c * x[4] - s * x[6]
  p5 = c * x[5] - s * x[7]
  p6 = s * x[4] + c * x[6]
  p7 = s * x[5] + c * x[7]
  q0 = c * p0 + s * p6
  q1 = c * p1 + s * p7
  q6 = c * p6 - s * p0
  q7 = c * p7 - s * p1
  q2 = c * p2 - s * p4
  q3 = c * p3 - s * p5
  q4 = s * p2 + c * p4
  q5 = s * p3 + c * p5
  m = (q0, q1, q2, q3, q4, q5, q6, q7)
  d = delay_whole(m, (t0, t0, t1, t1, t2, t2, t3, t3), 20ms)
  y = (d[0], d[1], m[2], m[3], d[4], d[5], d[6], d[7])
  out = ((y[0] + y[2] + y[4] + y[6]) * 0.5, (y[1] + y[3] + y[5] + y[7]) * 0.5)
}
)";
  const std::string text =
      std::string("patch LA {\n  param mix = 1 [0..1]\n  out out : audio global stereo\n"
                  "  l = noise(seed: 31) * 0.3\n  r = noise(seed: 32) * 0.3\n"
                  "  t0 = 3ms\n  t1 = 1.1ms\n  t2 = 4.7ms\n  t3 = 2ms\n") + body +
      std::string("patch LB {\n  param mix = 0.4 [0..1]\n  out out : audio global stereo\n"
                  "  l = noise(seed: 41) * 0.3\n  r = noise(seed: 42) * 0.3\n"
                  "  t0 = 0.5ms\n  t1 = 6.3ms\n  t2 = 2.9ms\n  t3 = 9ms\n") + body +
      std::string("patch LC {\n  param mix = 0.7 [0..1]\n  in in : audio global stereo\n  out out : audio global stereo\n"
                  "  l = channel(in, 0)\n  r = channel(in, 1)\n"
                  "  t0 = 7ms\n  t1 = 0.2ms\n  t2 = 1.9ms\n  t3 = 5.2ms\n") + body +
      "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "stereo_lanes.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 240;
  const float steps[] = {1.0f, 0.0f, 0.55f, 1.0f, 0.2f, 0.8f};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 20 == 1)  // (after a block: the images are in) every unit's Mix: a different step of the list
      for (uint32_t u = 0; u < 3; ++u) {  // (each patch's one param)
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 20 + u) % 6];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.05f);
  return out;
}

TEST_CASE("SL.1 oracle: stereo lanes (4 lanes on 8 channels: the Mix per ear, per-lane delays, a lane mask, Merge) on the pool") {
  oracle(stereoLanesScenario);
}

// SL.3: what the lowering makes of a module bound to a left / right pair on a cable of STEREO LANES, on the pool — per
// unit a stereo pair fanned out to 4 stereo lanes at 4 levels, and per lane one INSTANCE on the lane's pair: a linked
// follower and its gain (a compressor's shape), widen (its own lines), side_band (SI.7: its cutoffs moved by g, 0 = off,
// so its filters come and go), and convolve on a sample slot of its own — every
// engine of the three units built on ONE kernel (dsp::ConvKernel: the IR's spectra are read by several workers at
// once, each engine's history is its own) — then the lanes packed and folded down. Two source tracks, a third doing the
// same to their sum, the master.
Result laneModulesScenario(eng::AudioWorkers* w) {
  auto unit = [](const char* name, const std::string& head, uint32_t firstSlot) {
    std::string t = std::string("patch ") + name + " {\n  param g = 0.6 [-2..2]\n" + head;
    for (uint32_t k = 0; k < 4; ++k) {
      const std::string i = std::to_string(k), lvl = std::to_string(1.0 / (1.0 + k));
      t += "  a" + i + " = l * " + lvl + "\n  b" + i + " = r * " + lvl + "\n";
      t += "  e" + i + " = follow(max(abs(a" + i + "), abs(b" + i + ")), 2ms, 60ms)\n";
      t += "  c" + i + " = 1 / (1 + 6 * e" + i + ")\n";
      t += "  w" + i + " = widen(a" + i + " * c" + i + ", b" + i + " * c" + i + ", g)\n";
      t += "  s" + i + " = side_band(w" + i + ", w" + i + ".right, 20 + 300 * abs(g), 20000 - 9000 * abs(g))\n";
      t += "  v" + i + " = convolve(" + std::to_string(firstSlot + k) + ", s" + i + ", s" + i + ".right)\n";
    }
    t += "  y = (v0, v0.right, v1, v1.right, v2, v2.right, v3, v3.right)\n";
    t += "  out = ((y[0] + y[2] + y[4] + y[6]) * 0.5, (y[1] + y[3] + y[5] + y[7]) * 0.5)\n}\n";
    return t;
  };
  const std::string text =
      unit("RA", "  out out : audio global stereo\n  l = noise(seed: 51) * 0.3\n  r = noise(seed: 52) * 0.3\n", 1) +
      unit("RB", "  out out : audio global stereo\n  l = noise(seed: 61) * 0.3\n  r = noise(seed: 62) * 0.3\n", 5) +
      unit("RC", "  in in : audio global stereo\n  out out : audio global stereo\n  l = channel(in, 0)\n  r = channel(in, 1)\n", 9) +
      "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "lane_modules.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  // The IR (a decaying noise, 0.3 s: several partition levels), prepared once; 12 slots, an engine each on that kernel.
  pq::dsp::ConvIr ir;
  ir.channels = 2;
  ir.rate = kSr;
  std::mt19937 rng(9);
  std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
  for (auto& ch : ir.ch) {
    ch.resize(14400);
    for (size_t i = 0; i < ch.size(); ++i) ch[i] = uni(rng) * std::exp(-6.9f * static_cast<float>(i) / 7200.0f) * 0.05f;
  }
  const std::shared_ptr<const pq::dsp::ConvKernel> kernel = pq::dsp::ConvKernel::build(ir);
  pq::EpochReclaimer reclaimer(1);
  std::vector<std::unique_ptr<pq::dsp::SampleSlot>> slots;
  std::vector<const pq::dsp::SampleSlot*> views{nullptr};
  for (uint32_t i = 0; i < 12; ++i) {
    slots.push_back(std::make_unique<pq::dsp::SampleSlot>());
    slots.back()->setConvolver(pq::dsp::ConvEngine::build(kernel), reclaimer);
    views.push_back(slots.back().get());
  }
  CHECK(kernel.use_count() == 13);
  eng::Resources res;
  res.samples = views;
  eng::ProjectCompileOptions co = compileOptions();
  co.resources = &res;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 200;
  const float steps[] = {0.6f, 0.0f, 1.5f, -1.0f};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 25 == 1)  // (after a block: the images are in) every unit's widen g
      for (uint32_t u = 0; u < 3; ++u) {
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 25 + u) % 4];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  for (float v : out.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.01f);
  return out;
}

TEST_CASE("SL.3 oracle: a module per stereo lane (follower gain, widen, side_band, convolve: 12 engines on one kernel) on the pool") {
  oracle(laneModulesScenario);
}

// MX.7a: the n-signal analysis tap (trace_tap) on the pool. Three tracks, each a phasor and eight signals made from its
// own noise into its OWN watched ring of 9 channels (a unit writes only its tap), a fourth reading two of them into a
// ring of 28 channels (27 signals); the master sums. What the rings hold is part of the result: bit for bit, every
// channel the same frames, at every thread count.
Result traceTapScenario(eng::AudioWorkers* w) {
  auto taps9 = [](uint32_t slot, uint32_t seed) {
    std::string t = "  ph = phasor(" + std::to_string(100 + 37 * slot) + ")\n  n = noise(seed: " + std::to_string(seed) + ") * 0.3\n";
    t += "  t = trace_tap(" + std::to_string(slot) + ", ph";
    for (uint32_t i = 0; i < 8; ++i) t += ", n * " + std::to_string(i + 1) + " + ph";
    t += ")\n";
    return t;
  };
  std::string text;
  text += "patch TA {\n  out out : audio global stereo\n" + taps9(1, 11) + "  out = pack(n, n * ph)\n}\n";
  text += "patch TB {\n  out out : audio global stereo\n" + taps9(2, 12) + "  out = pack(n * ph, n)\n}\n";
  text += "patch TC {\n  in in : audio global stereo\n  out out : audio global stereo\n  l = channel(in, 0)\n  r = channel(in, 1)\n"
          "  t = trace_tap(3, l";
  for (uint32_t i = 0; i < 27; ++i) text += std::string(", ") + (i % 2 == 0 ? "l" : "r") + " * " + std::to_string(i + 2);
  text += ")\n  out = pack(l * 0.5, r * 0.5)\n}\n";
  text += "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "trace_tap.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  constexpr uint32_t kBlocks = 60;
  constexpr uint32_t kFrames = kBlocks * kBlock;
  const uint32_t cap = std::bit_ceil(std::max(2u * kFrames, 4u * kBlock));  // (holds the whole render)
  pq::TapRing ra(9, cap, kBlock), rb(9, cap, kBlock), rc(28, cap, kBlock);
  std::vector<pq::TapRing*> rings = {nullptr, &ra, &rb, &rc};
  eng::Resources res;
  res.signalTaps = rings;
  for (pq::TapRing* r : {&ra, &rb, &rc}) r->addReader();
  eng::ProjectCompileOptions co = compileOptions();
  co.resources = &res;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  // The rings: every frame of every channel.
  std::vector<float> x(kFrames), first(kFrames);
  for (pq::TapRing* ring : {&ra, &rb, &rc}) {
    const uint64_t n = ring->written();
    CHECK(n == kFrames);
    REQUIRE(n <= kFrames);
    for (uint32_t c = 0; c < ring->channels(); ++c) {
      REQUIRE(ring->read(c, 0, static_cast<uint32_t>(n), x.data()) == n);
      out.out.insert(out.out.end(), x.begin(), x.begin() + static_cast<std::ptrdiff_t>(n));
    }
    ring->removeReader();
  }
  // Aligned: TC's slot i is its first channel's frame times i + 2 (even i) — the same frame of the same signal.
  const uint32_t n = static_cast<uint32_t>(rc.written());
  REQUIRE(rc.read(0, 0, n, first.data()) == n);
  float peak = 0.0f;
  for (uint32_t f = 0; f < n; ++f) peak = std::max(peak, std::fabs(first[f]));
  CHECK(peak > 0.05f);
  for (const uint32_t i : {0u, 12u, 26u}) {
    REQUIRE(rc.read(1 + i, 0, n, x.data()) == n);
    uint32_t wrong = 0;
    for (uint32_t f = 0; f < n; ++f) wrong += x[f] != first[f] * static_cast<float>(i + 2);
    CHECK(wrong == 0);
  }
  return out;
}

TEST_CASE("MX.7a oracle: trace_tap (9 and 28 channels), each unit into its own watched ring, on the pool") { oracle(traceTapScenario); }

// MX.10: stateful Math on the pool — what a Math module with delays lowers to: a one-pole (A·B + z1(y)·(1 − B), y its own
// result) and a biquad typed as a difference equation (z1 chains on the input and on y) in each of two tracks fed gated
// noise (silent half the time: the tails decay through the subnormal range, flushed on every worker), a third reading
// both through another one-pole, the master; the coefficient B steps (a param). Every thread count: bit for bit; no
// subnormal sample out.
Result mathDelayScenario(eng::AudioWorkers* w) {
  auto unit = [](const char* name, const std::string& head) {
    std::string t = std::string("patch ") + name + " {\n  param b = 0.3 [0..1]\n" + head;
    t += "  y = x * b + z1(y) * (1 - b)\n";
    t += "  x1 = z1(x)\n  x2 = z1(x1)\n";
    t += "  q = 0.2 * x + 0.3 * x1 + 0.2 * x2 + 0.5 * z1(q) - 0.25 * z1(z1(q))\n";
    t += "  out = pack(y, q)\n}\n";
    return t;
  };
  const std::string text =
      unit("DA", "  out out : audio global stereo\n  x = noise(seed: 71) * 0.4 * (phasor(40) < 0.5)\n") +
      unit("DB", "  out out : audio global stereo\n  x = noise(seed: 72) * 0.4 * (phasor(55) < 0.5)\n") +
      unit("DC", "  in in : audio global stereo\n  out out : audio global stereo\n  x = channel(in, 0) + channel(in, 1)\n") +
      "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "math_delays.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 200;
  const float steps[] = {0.3f, 0.02f, 0.9f, 0.5f};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 25 == 1)  // (after a block: the images are in) every unit's b
      for (uint32_t u = 0; u < 3; ++u) {
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 25 + u) % 4];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  uint32_t subnormal = 0;
  for (float v : out.out) {
    peak = std::max(peak, std::fabs(v));
    subnormal += std::fpclassify(v) == FP_SUBNORMAL ? 1 : 0;
  }
  CHECK(peak > 0.01f);
  CHECK(subnormal == 0);
  return out;
}

TEST_CASE("MX.10 oracle: stateful Math (one-poles and biquads: z1 feedback on y and z1 chains) on three tracks, on the pool") {
  oracle(mathDelayScenario);
}

// MX.15: long delays on the pool — what a Math module's delay of n samples lowers to: a delay_whole whose time is a
// constant and whose `max` is 0 (its ring sized from that constant at link: pq/graph schedule.cpp maxDelayFramesOf), in
// feedback (combs of 100 and 37 samples) and feed-forward (a 3000-sample tap), in each of two tracks fed gated noise, a
// third reading both through a comb of its own, the master; the feedback gain steps (a param). Every thread count: bit
// for bit; no subnormal sample out.
Result mathLongDelayScenario(eng::AudioWorkers* w) {
  auto unit = [](const char* name, const std::string& head) {
    std::string t = std::string("patch ") + name + " {\n  param g = 0.5 [0..0.9]\n" + head;
    t += "  y = x + g * delay_whole(y, 100smp, 0)\n";
    t += "  q = x + 0.7 * delay_whole(q, 37smp, 0) + 0.25 * delay_whole(x, 3000smp, 0)\n";
    t += "  out = pack(y, q)\n}\n";
    return t;
  };
  const std::string text =
      unit("LA", "  out out : audio global stereo\n  x = noise(seed: 81) * 0.3 * (phasor(30) < 0.3)\n") +
      unit("LB", "  out out : audio global stereo\n  x = noise(seed: 82) * 0.3 * (phasor(45) < 0.3)\n") +
      unit("LC", "  in in : audio global stereo\n  out out : audio global stereo\n  x = channel(in, 0) + channel(in, 1)\n") +
      "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "math_long_delays.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  for (uint32_t k = 0; k < 3; ++k) g.wires.push_back({{k, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 200;
  const float steps[] = {0.5f, 0.1f, 0.85f, 0.3f};
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k % 25 == 1)
      for (uint32_t u = 0; u < 3; ++u) {
        const std::span<float> params = program.params(compiler.partition().unitOf[u]);
        REQUIRE(params.size() >= 1);
        params[0] = steps[(k / 25 + u) % 4];
      }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
  }
  program.collect();
  float peak = 0.0f;
  uint32_t subnormal = 0;
  for (float v : out.out) {
    peak = std::max(peak, std::fabs(v));
    subnormal += std::fpclassify(v) == FP_SUBNORMAL ? 1 : 0;
  }
  CHECK(peak > 0.01f);
  CHECK(subnormal == 0);
  return out;
}

TEST_CASE("MX.15 oracle: long delays (delay_whole of a constant time, max 0: combs in feedback, a 3000-sample tap) on "
          "three tracks, on the pool") {
  oracle(mathLongDelayScenario);
}

// SW.B4: a denormal storm. Four tracks of feedback combs whose state sits 37 decades down (x · 1e−37 in, y · 1e37 out:
// loud at the output, so nothing sleeps while the state is non-zero); after 300 blocks of noise the input stops and the
// state decays through the subnormal range (g = 0.99: ~60 k samples there without FTZ). `ftz`: the blocks as the engine
// runs them (FTZ / DAZ on the caller and on every worker: the state flushes to 0 at the bottom of the normal range); else
// the control, on this thread with FTZ / DAZ cleared and no pool. Returns each block's wall time (µs).
struct StormRun {
  std::vector<double> us;
  uint32_t loudAfterStop = 0;  // blocks after the input stopped whose output was still non-zero
};

StormRun denormalStorm(eng::AudioWorkers* w, bool ftz) {
  std::string text;
  for (int k = 0; k < 4; ++k) {
    text += "patch S" + std::to_string(k) + " {\n  param a = 0.3 [0..1]\n  out out : audio global stereo\n";
    text += "  x = noise(seed: " + std::to_string(90 + k) + ") * a * 1e-37\n";
    const int len[4] = {37, 41, 43, 47};
    for (int c = 0; c < 4; ++c)
      text += "  y" + std::to_string(c) + " = x + 0.99 * delay_whole(y" + std::to_string(c) + ", " +
              std::to_string(len[c] + 4 * k) + "smp, 0)\n";
    text += "  out = pack((y0 + y1) * 1e37, (y2 + y3) * 1e37)\n}\n";
  }
  text += "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
  auto pr = graph::parseDetailed(text, "denormal_storm.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  for (uint32_t k = 0; k < 4; ++k)
    g.tracks.push_back({k + 1, "S" + std::to_string(k), patches[k].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({5, "M", patches[4].get(), graph::TrackRole::Master, graph::kNone});
  for (uint32_t k = 0; k < 4; ++k) g.wires.push_back({{k, "out"}, {4, "in"}, graph::WireKind::Audio});
  g.output = {4, "out"};
  eng::ProjectCompiler compiler(compileOptions());
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kOn = 300, kBlocks = 1500;
  StormRun out;
  out.us.reserve(kBlocks);
  const unsigned saved = _mm_getcsr();
  if (!ftz) _mm_setcsr(saved & ~(pq::DenormalGuard::kFtz | pq::DenormalGuard::kDaz));
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (k == kOn)
      for (uint32_t u = 0; u < 4; ++u) program.params(compiler.partition().unitOf[u])[0] = 0.0f;
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const auto t0 = std::chrono::steady_clock::now();
    if (ftz) {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    } else {
      program.process(ab);
    }
    out.us.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
    if (k >= kOn) {
      bool loud = false;
      for (uint32_t i = 0; i < kBlock; ++i) loud |= l[i] != 0.0f || r[i] != 0.0f;
      out.loudAfterStop += loud ? 1 : 0;
    }
  }
  _mm_setcsr(saved);
  program.collect();
  return out;
}

// The median of v; the largest median of any 32-block window of us from `from` on.
double medianOf(std::vector<double> v) {
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
  return v[v.size() / 2];
}
double worstWindow(const std::vector<double>& us, size_t from) {
  double worst = 0.0;
  for (size_t i = from; i + 32 <= us.size(); i += 8)
    worst = std::max(worst, medianOf(std::vector<double>(us.begin() + static_cast<std::ptrdiff_t>(i),
                                                         us.begin() + static_cast<std::ptrdiff_t>(i + 32))));
  return worst;
}

TEST_CASE("SW.B4 denormal storm: a feedback decay through the subnormal range costs no more per block on the pool "
          "(FTZ / DAZ on the caller and every worker); without FTZ the same decay is measurably slower") {
  auto w = pool(2);
  const StormRun on = denormalStorm(w.get(), true);
  const StormRun off = denormalStorm(nullptr, false);
  const double onNormal = medianOf(std::vector<double>(on.us.begin() + 100, on.us.begin() + 300));
  const double onWorst = worstWindow(on.us, 300);
  const double offNormal = medianOf(std::vector<double>(off.us.begin() + 100, off.us.begin() + 300));
  const double offWorst = worstWindow(off.us, 300);
  MESSAGE("block µs, normal → worst 32-block window after the input stops: pool + FTZ " << onNormal << " → " << onWorst
          << " (output non-zero for " << on.loudAfterStop << " blocks); control without FTZ " << offNormal << " → "
          << offWorst << " (" << off.loudAfterStop << " blocks)");
  // FTZ: the state reaches 0 at the bottom of the normal range; the control carries it through the subnormals longer.
  CHECK(on.loudAfterStop < off.loudAfterStop);
  // The storm does not show on the pool: no 32-block window's median above 2× the normal block's (+ 5 µs of noise).
  CHECK(onWorst <= 2.0 * onNormal + 5.0);
  // The patch is a storm at all on this CPU (measured 2026-12-20: 3.9 µs with FTZ, 12.9 → 16.2 µs without). A warning
  // only: a CPU without subnormal assists would make it vacuous, not wrong.
  WARN(offWorst > 1.5 * onWorst);
}

// MX.19 (ProjectProgram "State reset"): a feedback loop that blows up and its reset, on the pool. Track A: y = x + g ·
// z1(y) on gated noise and a comb of 37 samples; B: the same comb on its own noise; C reads A and B through a one-pole
// and a biquad; the master M is a one-pole of its own; V runs A's loop PER VOICE (8 held notes). `mode` 0: no reset;
// 1: g = 1.5 from block 1 (A and V explode, C and M latch it), g = 0.5 at block 20 (its 20 ms ramp over by block 40;
// still exploded: the loops hold inf), at block 40 A's and V's every key reset and C's and M's every key as DOWNSTREAM
// keys (each taken only while that unit's output is non-finite: what the link sends for a reset of A's block), at
// block 70 C's and M's again (finite by then: not taken); 2: A fresh with g = 0.5 from its first block, without param
// ramps (the reference A's post-reset bus must equal). Result::buses = A's out bus channel 0 per block, ::after = B's,
// ::captured = C's.
static Result mathResetScenario(eng::AudioWorkers* w, int mode) {
  auto unit = [](const char* name, const std::string& head) {
    std::string t = std::string("patch ") + name + " {\n  param g = 0.5 [0..2]\n" + head;
    t += "  y = x + g * z1(y)\n";
    t += "  q = x + 0.7 * delay_whole(q, 37smp, 0)\n";
    t += "  out = pack(y, q)\n}\n";
    return t;
  };
  const std::string text =
      unit("RA", "  out out : audio global stereo\n  x = noise(seed: 91) * 0.3 * (phasor(30) < 0.5)\n") +
      unit("RB", "  out out : audio global stereo\n  x = noise(seed: 92) * 0.3 * (phasor(45) < 0.5)\n") +
      "patch RC {\n  param b = 0.3 [0..1]\n  in in : audio global stereo\n  out out : audio global stereo\n"
      "  x = channel(in, 0) + channel(in, 1)\n  y = x * b + z1(y) * (1 - b)\n"
      "  q = 0.2 * x + 0.5 * z1(q) - 0.25 * z1(z1(q))\n  out = pack(y, q)\n}\n"
      "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n"
      "  m = 0.5 * in + 0.5 * z1(m)\n  out = m\n}\n"
      // V: the same loop PER VOICE (8 notes held: every lane of a voice group explodes; the reset clears every group)
      "patch RV {\n  param g = 0.5 [0..2]\n  out out : audio global stereo\n"
      "  x = voice.velocity * 0.2\n  y = x + g * z1(y)\n  out = pack(y, y)\n}\n";
  auto pr = graph::parseDetailed(text, "math_reset.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "C", patches[2].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({4, "M", patches[3].get(), graph::TrackRole::Master, graph::kNone});
  g.tracks.push_back({5, "V", patches[4].get(), graph::TrackRole::Instrument, 0});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{2, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{4, "out"}, {3, "in"}, graph::WireKind::Audio});
  g.output = {3, "out"};
  // (Mode 2's fresh A without param ramps: a fresh image fades its params in from its ramps' start over 20 ms, which a
  // reset leaves alone — the ramps hold params, not signal, and are at rest at g = 0.5 by then.)
  eng::ProjectCompileOptions co = compileOptions();
  co.paramRamps = mode != 2;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  std::vector<eng::TimedNote> held;
  for (uint32_t i = 0; i < 8; ++i) held.push_back({int64_t(i) * 37, 1 << 20, 110.0f * float(i + 1), 0.4f + 0.05f * float(i), 0.5f});
  eng::NoteListSource notes(held);
  pc.eventSources.push_back(notes.source());
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  const uint32_t uv = compiler.partition().unitOf[4];
  const uint32_t ua = compiler.partition().unitOf[0], uc = compiler.partition().unitOf[2], um = compiler.partition().unitOf[3];
  auto busOf = [&](const char* key) {
    const auto& keys = program.layout().busKey;
    const auto it = std::find(keys.begin(), keys.end(), std::string(key));
    REQUIRE(it != keys.end());
    return static_cast<uint32_t>(it - keys.begin());
  };
  const uint32_t busA = busOf("1:out"), busB = busOf("2:out"), busC = busOf("3:out"), busV = busOf("5:out");
  bool vBroken = false, vAfter = true;  // V: non-finite before its reset; finite every block after it
  auto keysOf = [&](uint32_t u) {
    std::vector<uint64_t> k;
    for (const graph::StateEntry& e : program.lastPublished(u)->stateLayout().entries) k.push_back(e.key);
    return k;
  };
  Result out;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  constexpr uint32_t kBlocks = 100;
  for (uint32_t k = 0; k < kBlocks; ++k) {
    if (mode != 2 && (k == 1 || k == 20)) program.params(ua)[0] = program.params(uv)[0] = k == 1 ? 1.5f : 0.5f;
    if (mode == 1 && k == 40) {
      REQUIRE(program.resetState(ua, keysOf(ua)).ok());
      REQUIRE(program.resetState(uc, {}, keysOf(uc)).ok());
      REQUIRE(program.resetState(um, {}, keysOf(um)).ok());  // (the master latched it too)
      REQUIRE(program.resetState(uv, keysOf(uv)).ok());
    }
    if (mode == 1 && k == 70) {
      REQUIRE(program.resetState(uc, {}, keysOf(uc)).ok());
      REQUIRE(program.resetState(um, {}, keysOf(um)).ok());
    }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
    out.buses.insert(out.buses.end(), program.bus(busA, 0), program.bus(busA, 0) + kBlock);
    out.after.insert(out.after.end(), program.bus(busB, 0), program.bus(busB, 0) + kBlock);
    out.captured.insert(out.captured.end(), program.bus(busC, 0), program.bus(busC, 0) + kBlock);
    bool fin = true;
    for (uint32_t i = 0; i < kBlock; ++i) fin = fin && std::isfinite(program.bus(busV, 0)[i]);
    if (k >= 30 && k < 40) vBroken = vBroken || !fin;
    if (k >= 40) vAfter = vAfter && fin;
  }
  if (mode == 1) {
    CHECK(program.resetsTaken(ua) == 1);
    CHECK(program.resetsTaken(uc) == 2);
    CHECK(program.unitStats(ua).resets == 1);
    CHECK(program.unitStats(uc).resets == 2);
    CHECK(program.unitStats(uc).downstreamResets == 1);  // (block 70: C's output was finite: its state kept)
    CHECK(program.unitStats(um).downstreamResets == 1);  // (the master's likewise)
    CHECK(program.unitStats(ua).swaps == 1);             // (no image swapped: the reset is in place)
    CHECK(program.unitStats(uv).resets == 1);            // V: every voice group's lanes
    CHECK(program.voices(uv) != nullptr);
    CHECK(vBroken);
    CHECK(vAfter);
  }
  out.fades = program.unitStats(ua).resets;
  program.collect();
  return out;
}

static bool allFinite(const std::vector<float>& v, size_t from, size_t to) {
  for (size_t i = from; i < to && i < v.size(); ++i)
    if (!std::isfinite(v[i])) return false;
  return true;
}

TEST_CASE("MX.19 oracle: a Math-style feedback loop blows up, its state is reset in place (and what it fed, while that "
          "is non-finite) — the same bits at every thread count; afterwards A plays exactly as a fresh A, B never notices") {
  const Result reset = oracle([](eng::AudioWorkers* w) { return mathResetScenario(w, 1); });
  const Result none = mathResetScenario(nullptr, 0);
  const Result fresh = mathResetScenario(nullptr, 2);
  constexpr size_t at = 40 * kBlock, end = 100 * kBlock;
  // Blown up before the reset (inf / NaN in A, C and the output), still so after g went back to 0.5.
  CHECK_FALSE(allFinite(reset.buses, 30 * kBlock, at));
  CHECK_FALSE(allFinite(reset.captured, 30 * kBlock, at));
  CHECK_FALSE(allFinite(none.buses, 90 * kBlock, end));  // (without the reset it never recovers)
  // From the reset on: finite, A bit for bit what a fresh A plays from its first block, B untouched.
  CHECK(allFinite(reset.buses, at, end));
  CHECK(allFinite(reset.captured, at, end));
  CHECK(allFinite(reset.out, 2 * at, 2 * end));
  REQUIRE(fresh.buses.size() == end);
  size_t off = 0;
  for (size_t i = 0; i < end - at; ++i)
    if (std::memcmp(&reset.buses[at + i], &fresh.buses[i], sizeof(float)) != 0) {
      if (off++ == 0) MESSAGE("first frame off: " << i << " reset " << reset.buses[at + i] << " fresh " << fresh.buses[i]);
    }
  CHECK(off == 0);
  CHECK(sameBits(reset.after, none.after));
}

TEST_CASE("MT.1 oracle: the engine fixture (8 tracks, groups, a return, the master; bus capture, afterUnits)") {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{8, 3, -1, -1}, w);
    render(*r, 4000);
    render(*r, 6000, true);
    finish(*r);
    return r->res;
  });
  CHECK(ref.captured.size() == 6000);
}

// PX.8: the same at the app's large engine block (256-frame blocks in 256-frame images).
TEST_CASE("PX.8 oracle: the engine fixture at 256-frame blocks (bus capture, afterUnits)") {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{8, 3, -1, -1}, w, false, -300.0f, 0, 0, eng::ProjectConfig::kDefaultParallelLoadPercent, false,
                     eng::kEngineMaxBlockFrames);
    render(*r, 4000);
    render(*r, 6000, true);
    finish(*r);
    return r->res;
  });
  CHECK(ref.captured.size() == 6000);
}

TEST_CASE("MT.1 oracle: sidechain and modulation merges") {
  oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{8, 2, 5, 2}, w);
    render(*r, 9000);
    finish(*r);
    return r->res;
  });
}

// GR.4: the timeline as every track's event source and the block hook, its sequence warped per track (8th swing, a
// 3-beat cycle, one track unwarped), with curved notes, a clip loop, an arrangement loop and a locate: the events the
// preamble produces are the same at every thread count, so is everything rendered from them.
// GL.7: `perCycle` — the swing warp as a groove automation compiles it (doc::RegionWarps: one piece per cycle run, a
// table per distinct value): every beat its own piece, stepping through three swing amounts.
Result warpedTimelineScenario(eng::AudioWorkers* w, bool perCycle) {
  const pq::Ticks P = pq::kPpq;
  auto r = std::make_unique<Rig>();
  r->proj = project_fixture::makeProject(Options{6, 2, -1, -1});
  REQUIRE(r->proj != nullptr);
  r->compiler = std::make_unique<eng::ProjectCompiler>(compileOptions());
  auto b = r->compiler->build(r->proj->graph);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectBuild build = std::move(b.value());
  eng::TimelineConfig tc;
  tc.sampleRate = kSr;
  tc.maxBlockFrames = kBlock;
  tc.maxTracks = 6;
  r->timeline = std::make_unique<eng::Timeline>(tc);
  eng::SequenceBuildOptions so;
  const pq::WarpCycleId swing = so.warps.addCycle(P, std::vector<pq::WarpNode>{{P / 2, 2 * P / 3}});
  const pq::WarpCycleId three = so.warps.addCycle(3 * P, std::vector<pq::WarpNode>{{P, P / 2}, {2 * P, 5 * P / 2}});
  std::vector<pq::WarpPiece> swPieces{{swing, 0, 64 * P, 0}};
  if (perCycle) {
    swPieces.clear();
    pq::WarpCycleId amounts[3];
    for (int a = 0; a < 3; ++a) amounts[a] = so.warps.addCycle(P, std::vector<pq::WarpNode>{{P / 2, P / 2 + (a + 1) * P / 12}});
    for (pq::Ticks k = 0; k < 64; ++k) swPieces.push_back({amounts[k % 3], k * P, (k + 1) * P, 0});
  }
  const pq::WarpRange sw = so.warps.addWarp(swPieces);
  const pq::WarpRange tri = so.warps.addWarp(std::vector<pq::WarpPiece>{{three, 3 * P, 60 * P, 0}});
  std::vector<eng::TrackSequenceDesc> tracks(6);
  uint32_t id = 1;
  for (uint32_t k = 0; k < 6; ++k) {
    tracks[k].id = k + 1;
    tracks[k].noteWarp = k == 3 ? pq::WarpRange{} : (k % 2 == 0 ? sw : tri);
    eng::ClipDesc c;
    c.id = k + 1;
    c.start = 0;
    c.length = 16 * P;
    if (k == 4) {
      c.loopEnabled = true;
      c.loopStart = 0;
      c.loopEnd = 3 * P;
    }
    for (pq::Ticks t = 0; t < 16 * P; t += P / 2) {
      eng::NoteDesc n;
      n.id = id++;
      n.start = t + static_cast<pq::Ticks>(k) * P / 16;
      n.length = (k % 3 == 0) ? P / 3 : 3 * P / 4;
      n.hz = 110.0f * (1.0f + 0.125f * static_cast<float>(k)) * ((n.id % 3 == 0) ? 1.5f : 1.0f);
      if (n.id % 4 == 0) n.pitchCurve = {{n.start, 0.0f}, {n.start + P / 4, 80.0f}, {n.start + P / 2, -30.0f}};
      c.notes.push_back(n);
    }
    tracks[k].clips.push_back(std::move(c));
  }
  auto img = eng::SequenceImage::build(tracks, so);
  REQUIRE(img.ok());
  REQUIRE(r->timeline->publishSequence(std::move(img.value())));
  eng::TransportCommand loop;
  loop.kind = eng::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = P / 3;
  loop.loopEnd = 6 * P + P / 5;
  r->timeline->apply(loop);
  eng::TransportCommand play;
  play.kind = eng::TransportCommandKind::Play;
  play.tick = P / 4;
  r->timeline->apply(play);
  build.layout.busRecord.assign(build.layout.busWidth.size(), eng::kNoBusValue);
  build.layout.busRecord[build.layout.outputBus] = 0;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  pc.afterUnits = {&afterUnits, r.get()};
  pc.hook = r->timeline->blockHook();
  for (uint32_t k = 0; k < 6; ++k) pc.eventSources.push_back(r->timeline->eventSource(k));
  auto prog = eng::ProjectProgram::create(pc, build.layout);
  REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? "" : prog.error().message));
  r->program = std::move(prog.value());
  r->program->setWorkers(w, false);
  for (uint32_t u = 0; u < build.images.size(); ++u) REQUIRE(r->program->publish(u, std::move(build.images[u])).ok());
  r->res.after.reserve(1 << 20);
  r->in.resize(kBlock);
  render(*r, 60000);
  eng::TransportCommand locate;
  locate.kind = eng::TransportCommandKind::Locate;
  locate.tick = 2 * P + P / 3;  // into swung / stretched notes: a chase
  REQUIRE(r->timeline->post(locate));
  render(*r, 40000);
  CHECK(r->timeline->stats().noteOns > 50);
  CHECK(r->timeline->stats().chasedNotes > 0);
  CHECK(r->timeline->stats().curveEvents > 0);
  finish(*r);
  return r->res;
}

TEST_CASE("GR.4 oracle: a timeline with region-warped tracks (swing, a 3-beat warp, curves, loops, a locate) on the pool") {
  const Result ref = oracle([](eng::AudioWorkers* w) { return warpedTimelineScenario(w, false); });
  CHECK(ref.violations == 0);
}

TEST_CASE("GL.7 oracle: a groove automation's per-cycle warp (a piece per beat, three swing tables) on the pool") {
  const Result ref = oracle([](eng::AudioWorkers* w) { return warpedTimelineScenario(w, true); });
  CHECK(ref.violations == 0);
}

TEST_CASE("MT.1 oracle: a hot swap while notes sound crossfades the same way at every thread count") {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{6, 3, -1, -1}, w);
    render(*r, 4000);
    editLevel(*r->proj, 2, 0.6);
    const uint32_t tracks[] = {2};
    auto upd = r->compiler->update(r->proj->graph, tracks);
    REQUIRE(upd.ok());
    REQUIRE(upd.value().size() == 1);
    REQUIRE(r->program->publish(upd.value()[0].unit, std::move(upd.value()[0].image)).ok());
    render(*r, 6000);
    finish(*r);
    return r->res;
  });
  CHECK(ref.fades == 1);
}

// VS.49: tracks A (y = x · param, by the param ramps) and B (`gain`, started at its target), x = 0.5, each with g → slot 10 and k → slot 12,
// and V, the same `gain` per voice under sixteen held notes (two voice groups and one to steal into), into the master M. At block 40 a new image of the three: g is linked to slot 11 (`moved`; else 10 as before), where 1 stands instead of 0.5; k
// stays in 12, which goes from 0.5 to 1 in the same block. Result::buses: A's channel 0 (g), captured: its channel 1 (k); after: B's g, then V's.
static Result ownSlotScenario(eng::AudioWorkers* w, bool moved) {
  const std::string head = "  param g = 0.5 [0..2]\n  param k = 0.5 [0..2]\n  out out : audio global stereo\n  x = (phasor(100) < 2) * 0.5\n";
  const std::string text = "patch A {\n" + head + "  out = pack(x * g, x * k)\n}\npatch B {\n" + head +
                           "  out = pack(gain(x, g, 20ms, 1), gain(x, k, 20ms, 1))\n}\n"
                           "patch M {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in * 0.5\n}\n"
                           "patch V {\n  param g = 0.5 [0..2]\n  param k = 0.5 [0..2]\n  out out : audio global stereo\n"
                           "  x = gate_to_real(voice.gate) * 0.03125\n  out = pack(gain(x, g, 20ms, 1), gain(x, k, 20ms, 1))\n}\n";
  auto pr = graph::parseDetailed(text, "own_slots.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
  std::vector<std::unique_ptr<graph::Patch>> patches;
  for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  g.library = &lib;
  g.tracks.push_back({1, "A", patches[0].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({2, "B", patches[1].get(), graph::TrackRole::Instrument, graph::kNone});
  g.tracks.push_back({3, "M", patches[2].get(), graph::TrackRole::Master, graph::kNone});
  g.tracks.push_back({4, "V", patches[3].get(), graph::TrackRole::Instrument, 0});
  g.wires.push_back({{0, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{1, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.wires.push_back({{3, "out"}, {2, "in"}, graph::WireKind::Audio});
  g.output = {2, "out"};
  eng::ProjectCompileOptions co = compileOptions();
  co.voice.maxVoices = 16;
  eng::ProjectCompiler compiler(co);
  const auto links = [](uint32_t slot) {
    return std::vector<eng::ProjectParamLink>{{0, "g", slot}, {0, "k", 12}, {1, "g", slot}, {1, "k", 12}, {3, "g", slot}, {3, "k", 12}};
  };
  compiler.setParamLinks(links(10));
  auto b = compiler.build(g);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  pc.parallelMinMicros = 0;
  pc.numProjectParams = 16;
  std::vector<eng::TimedNote> held;
  for (uint32_t i = 0; i < 16; ++i) held.push_back({0, 1 << 20, 110.0f + 10.0f * static_cast<float>(i), 0.8f, 0.5f});
  eng::NoteListSource notes(held);
  pc.eventSources.push_back(notes.source());
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = **prog;
  program.setWorkers(w);
  program.projectParams()[10] = program.projectParams()[12] = 0.5f, program.projectParams()[11] = 1.0f;
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  const auto busOf = [&](const char* key) {
    const auto& keys = program.layout().busKey;
    const auto it = std::find(keys.begin(), keys.end(), std::string(key));
    REQUIRE(it != keys.end());
    return static_cast<uint32_t>(it - keys.begin());
  };
  const uint32_t busA = busOf("1:out"), busB = busOf("2:out"), busV = busOf("4:out");
  Result out;
  std::vector<float> voices;
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  for (uint32_t k = 0; k < 80; ++k) {
    if (k == 40) {
      compiler.setParamLinks(links(11));
      const uint32_t dirty[] = {0, 1, 3};
      auto upd = compiler.update(g, dirty);
      REQUIRE_MESSAGE(upd.ok(), (upd.ok() ? "" : upd.error().message));
      for (eng::UnitUpdate& u : upd.value()) {
        CHECK_FALSE(u.unchanged);  // (the same circuit, other slots)
        if (moved) REQUIRE(program.publish(u.unit, std::move(u.image), eng::SwapPolicy{eng::SwapMode::Crossfade, 5.0f}).ok());
      }
      if (!moved) program.projectParams()[10] = 1.0f;
      program.projectParams()[12] = 1.0f;
    }
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = int64_t(k) * kBlock;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program.process(ab);
    }
    out.violations += pq::alloc_trap::violationCount() - before;
    out.parallelBlocks += program.ranParallel() ? 1 : 0;
    out.out.insert(out.out.end(), l.begin(), l.end());
    out.out.insert(out.out.end(), r.begin(), r.end());
    out.buses.insert(out.buses.end(), program.bus(busA, 0), program.bus(busA, 0) + kBlock);
    out.captured.insert(out.captured.end(), program.bus(busA, 1), program.bus(busA, 1) + kBlock);
    out.after.insert(out.after.end(), program.bus(busB, 0), program.bus(busB, 0) + kBlock);
    voices.insert(voices.end(), program.bus(busV, 0), program.bus(busV, 0) + kBlock);
  }
  out.after.insert(out.after.end(), voices.begin(), voices.end());
  for (uint32_t u = 0; u < program.numUnits(); ++u) out.fades += program.unitStats(u).crossfades;
  program.collect();
  return out;
}

TEST_CASE("VS.49 oracle: an image that reads another param starts at its value, the crossfade alone goes there; what it goes on reading moves on") {
  const Result r = oracle([](eng::AudioWorkers* w) { return ownSlotScenario(w, true); });
  CHECK(r.fades == 3);
  constexpr size_t at = 40 * kBlock, faded = at + 256;  // (5 ms: 240 frames)
  const std::span<const float> after(r.after);
  for (const std::span<const float> g : {std::span<const float>(r.buses), after.first(r.buses.size()), after.last(r.buses.size())}) {
    CHECK(g[at - 1] == 0.25f);
    float most = 0.0f;
    bool up = true;
    for (size_t f = at; f < faded; ++f) most = std::max(most, std::fabs(g[f] - g[f - 1])), up = up && g[f] >= g[f - 1] - 1e-6f;
    CHECK(up);
    CHECK(most < 0.003f);  // (0.25 over 240 frames; no step)
    for (size_t f = faded; f < g.size(); ++f)
      if (g[f] != 0.5f) {
        FAIL_CHECK("frame " << f - at << ": " << g[f]);
        break;
      }
  }
  CHECK(r.captured[faded] < 0.45f);  // k's ramp takes its 20 ms over the swap …
  CHECK(r.captured[faded] > 0.27f);
  CHECK(r.captured.back() == doctest::Approx(0.5f).epsilon(1e-5));
  const Result same = ownSlotScenario(nullptr, false);  // … as it does without one
  CHECK(same.captured[faded] == doctest::Approx(r.captured[faded]).epsilon(0.02));
}

TEST_CASE("MT.1 oracle: topology swaps (a re-route, a removed track fading out as a zombie)") {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{6, 2, -1, -1}, w);
    render(*r, 3000);
    for (graph::ProjectWire& wire : r->proj->graph.wires)  // track 1: group A → group B
      if (wire.from.track == 1 && wire.from.port == "out") wire.to.track = r->proj->groupB;
    publishTopology(*r);
    render(*r, 3000);
    removeTrack(r->proj->graph, 4);
    publishTopology(*r);
    render(*r, 6000);
    finish(*r);
    return r->res;
  });
  CHECK(ref.zombieRuns > 0);
}

TEST_CASE("MT.1 oracle: PDC plans (Track Delay), a delay that outgrows its ring, lines fading out") {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{6, 2, -1, -1}, w);
    render(*r, 2000);
    compensate(*r, 0, 200);
    render(*r, 3000);
    compensate(*r, 1, 9000);  // larger rings: the history copies over blocks (M6 review M2)
    render(*r, 6000);
    compensate(*r, 1, 0);
    render(*r, 3000);
    finish(*r);
    return r->res;
  });
  CHECK(ref.lineCopies + 1 > 0);
}

TEST_CASE("MT.1 oracle: track inputs (each thread's own table); voices that end") {
  oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{6, 2, -1, -1}, w, true, -90.0f);
    std::vector<std::vector<eng::UnitInput>> inputs(r->program->numUnits());
    inputs[r->compiler->partition().unitOf[1]].push_back({1, 0, 1});  // a live input keeps its unit awake
    inputs[r->compiler->partition().unitOf[4]].push_back({0, 0, 1});
    r->program->setUnitInputs(inputs);
    render(*r, 24000);
    finish(*r);
    return r->res;
  });
}

TEST_CASE("VP.10b oracle: per-note pressure / timbre (Pressure / Timbre events, param-rate voice signals, their ramps)") {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    Options o{6, 2, -1, -1};
    o.expression = true;
    auto r = makeRig(o, w);
    render(*r, 12000);
    finish(*r);
    return r->res;
  });
  CHECK(ref.violations == 0);
}

TEST_CASE("MT.1 oracle: the stdlib reverb/delay project falls asleep unit by unit the same way" * doctest::test_suite("slow")) {
  const Result ref = oracle([](eng::AudioWorkers* w) {
    auto r = makeRig(Options{}, w, false, -90.0f, 3);
    render(*r, 48000 * 9);
    finish(*r);
    return r->res;
  });
  CHECK(ref.idleBlocks > 0);
}

// MT.1b: the cost estimate only opens the gate; a trial on the pool that is not ≥ 10 % faster than the serial path
// sends the graph back to the serial path (1024 blocks, then 2048, …). Here every pool task waits a random
// 0 … 300 µs first (the oracle's injected delay) while the serial path runs undisturbed: every trial must lose.
// `perf` (SI.3): the exact counts hold only on a quiet machine. The gate judges real wall times, and it ends a loss
// stretch early when the serial EWMA rises 50 % above its value at the loss; this rig's serial block is ≈ 0.27 ms, so
// one ≈ 1.4 ms preemption (measured about every 16 ms beside a running DAW and other builds: +1.0 … 1.7 ms) is enough
// and the run shows 3 or 4 lost trials instead of 2. The schedule itself (loss stretch, doubling, the early end) is
// tested with synthetic times in "MT.5 parallel gate" above; this case is the wiring to the measured ones.
// PX.3: the wiring of the load condition to measured wall times (a device's pool: setWorkers(…, deadline = true)). This
// rig's serial block is ≈ 0.27 ms against a 1.33 ms period (64 frames at 48 kHz): ≈ 20 %. At 1 % it is a heavy
// project and the pool engages (a trial runs; whether it wins depends on the machine, so only the engagement is
// checked); at 90 % it is light and no block may run on the pool. Off a deadline pool, 90 % asks nothing.
TEST_CASE("PX.3 deadline load: the device's pool engages over the load level and never under it") {
  auto w = pool(4);
  auto heavy = makeRig(Options{8, 3, -1, -1}, w.get(), false, -300.0f, 0, 1, 1, true);
  render(*heavy, kBlock * 400);
  CHECK(heavy->res.violations == 0);
  CHECK(heavy->program->stats().parallelBlocks >= eng::ParallelGate::kTrialBlocks);
  auto light = makeRig(Options{8, 3, -1, -1}, w.get(), false, -300.0f, 0, 1, 90, true);
  render(*light, kBlock * 400);
  CHECK(light->program->stats().parallelBlocks == 0);
  auto offline = makeRig(Options{8, 3, -1, -1}, w.get(), false, -300.0f, 0, 1, 90, false);
  render(*offline, kBlock * 400);
  CHECK(offline->program->stats().parallelBlocks >= eng::ParallelGate::kTrialBlocks);
}

// AF.0 (AF.md finding 4): the engine runs blocks of 64 frames (something moves, a live input) and of 256 (PX.8); the
// costs were ticks per block, so the same graph read four times dearer in long blocks and the gate compared an average
// over both with limits of the current block.
TEST_CASE("AF.0 task costs: per frame, the same in 64- and 256-frame blocks and in a mix with short remainders") {
  auto w = pool(2);
  auto cost = [&](uint32_t device, uint32_t block) {  // the same song passage; the least of a few (a preemption only adds)
    double best = 1e30;
    for (int i = 0; i < 6; ++i) {
      auto r = makeRig(Options{8, 3, -1, -1}, w.get(), false, -300.0f, 0, 1000000,  // (the gate stays closed: serial)
                       eng::ProjectConfig::kDefaultParallelLoadPercent, false, eng::kEngineMaxBlockFrames);
      r->block = block;
      while (r->time < 19200) render(*r, device);
      best = std::min(best, r->program->stats().graphTicksPerFrame);
      float level = 0.0f;
      for (const float x : r->res.out) level = std::max(level, std::fabs(x));
      CHECK(level > 0.01f);
      CHECK(r->res.violations == 0);
    }
    return best;
  };
  const double at256 = cost(256, 256), at64 = cost(256, 64), mixed = cost(480, 256), remainder = cost(264, 256);
  CAPTURE(at256);
  CAPTURE(at64);
  CAPTURE(mixed);
  CAPTURE(remainder);
  REQUIRE(at256 > 0.0);
  for (const double c : {at64, mixed, remainder}) {
    CHECK(c < 2.0 * at256);
    CHECK(c > 0.5 * at256);
  }
}

// AF.1: every unit's cost for the UI thread, in % of the real-time period, measured with a pool and without one.
TEST_CASE("AF.1 costs per unit: told with and without a pool, their sum is the graph's and close to the wall time") {
  auto w = pool(2);
  for (eng::AudioWorkers* workers : {static_cast<eng::AudioWorkers*>(nullptr), w.get()}) {
    CAPTURE(workers != nullptr);
    double best = 1e30, sum = 0.0;  // (of a few: a preemption only adds)
    std::vector<float> units;
    for (int i = 0; i < 5; ++i) {
      auto r = makeRig(Options{8, 3, -1, -1}, workers, false, -300.0f, 0, 1000000);  // (the gate stays closed: serial)
      if (workers == nullptr) r->program->setWorkers(nullptr);  // (no chaos pool either)
      eng::ProjectProgram::Costs c;
      r->program->readCosts(c);
      CHECK(c.blocks == 0);
      render(*r, kBlock * 200);
      const auto a = std::chrono::steady_clock::now();
      render(*r, kBlock * 100);
      const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
      CHECK(r->res.violations == 0);
      r->program->readCosts(c);
      CHECK(c.blocks > 0);
      REQUIRE(c.units.size() == r->program->numUnits());
      double s = c.events;
      for (const float u : c.units) s += u;
      const double graph = 100.0 * r->program->stats().graphTicksPerFrame * 48000.0 / eng::tscFrequencyHz();
      CHECK(s == doctest::Approx(graph).epsilon(0.001));  // the tolerance: 0.1 % (float32 per unit)
      CHECK(s > 0.0);
      best = std::min(best, 100.0 * wall * 48000.0 / (kBlock * 100));
      if (sum == 0.0 || s < sum) sum = s, units = c.units;
    }
    MESSAGE("the graph's tasks " << sum << " %, the whole block with the test's checks " << best << " %");
    CHECK(sum < 1.5 * best);
    CHECK(sum > 0.2 * best);
    CHECK(*std::max_element(units.begin(), units.end()) > 0.0f);
  }
  uint64_t x = 0;
  const auto a = std::chrono::steady_clock::now();
  for (int i = 0; i < 1000000; ++i) x += eng::readTsc();
  MESSAGE("a time stamp: " << std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - a).count() * 1e-6 << " ns");
  CHECK(x != 0);
}

TEST_CASE("MT.1b threshold: a graph that is slower on the pool goes back to the serial path after its trial" *
          doctest::test_suite("perf")) {
  auto w = pool(4, 5, 300);
  auto r = makeRig(Options{8, 3, -1, -1}, w.get(), false, -300.0f, 0, 1);  // a 1 µs threshold: the gate opens
  render(*r, kBlock * 1600);
  const eng::ProjectStats& st = r->program->stats();
  constexpr uint64_t kTrial = eng::ParallelGate::kTrialBlocks;
  CHECK(r->res.violations == 0);
  CHECK(st.parallelLosses == 2);         // after the first trial, and again after the first 1024-block serial stretch
  CHECK(st.parallelBlocks == 2 * kTrial);  // only the two trials ran on the pool
  CHECK(r->res.parallelBlocks == 2 * kTrial);
}

// VS.1: the source taps (pq/engine/source_taps.h) while tracks are added, deleted, reordered and regrouped. Every track
// plays its own frequency with its own right / left ratio, so every single frame of a ring says whose sound it is: a
// slot's frames are its own track's (or silence before the track is in, after it is gone), never another's. The rings and
// the clock are part of the oracle: the same bits at every thread count, every block under RtScope.
namespace {

constexpr uint32_t kToneGroup = 100, kToneMaster = 200;
double toneL(uint32_t id) { return 0.02 + 0.01 * id; }
double toneRatio(uint32_t id) { return id % 2 == 0 ? 0.25 + 0.125 * id : -(0.3 + 0.11 * id); }  // distinct per track

struct ToneRig {
  struct Node {
    uint32_t id;
    bool inGroup;
  };
  std::vector<std::unique_ptr<graph::PatchFile>> files;
  std::vector<std::pair<uint32_t, const graph::Patch*>> patchOf;
  graph::PatchLibrary lib;
  std::unique_ptr<eng::ProjectCompiler> compiler;
  std::unique_ptr<eng::ProjectProgram> program;
  std::shared_ptr<eng::SourceClock> clock;
  struct Heard {
    uint32_t id;
    std::shared_ptr<eng::SourceTap> tap;
    uint64_t read = 0;
    std::vector<float> l, r;
  };
  std::vector<Heard> heard;
  std::vector<uint32_t> looked;
  std::shared_ptr<eng::AddedSolo> solo;  // VS.52
  eng::AddedPlan added;
  std::vector<eng::SourceClock::Piece> pieces;
  int64_t time = 0;
  Result res;

  const graph::Patch* patch(uint32_t id) {
    for (const auto& [i, p] : patchOf)
      if (i == id) return p;
    std::string text;
    if (id >= kToneGroup) {
      text = "patch B {\n  in in : audio global stereo\n  out out : audio global stereo\n  out = in\n}\n";
    } else {
      text = "patch T {\n  out out : audio global stereo\n  s = sine(phasor(" + std::to_string(150 + 97 * id) + "Hz))\n  out = pack(s * " +
             std::to_string(toneL(id)) + ", s * (" + std::to_string(toneL(id) * toneRatio(id)) + "))\n}\n";
    }
    auto pr = graph::parseDetailed(text, "tone.pqp");
    REQUIRE_MESSAGE(pr.ok(), text);
    files.push_back(std::make_unique<graph::PatchFile>(std::move(pr.file)));
    patchOf.emplace_back(id, &files.back()->patches[0]);
    return patchOf.back().second;
  }
  graph::ProjectGraph graphOf(const std::vector<Node>& nodes) {
    graph::ProjectGraph g;
    g.library = &lib;
    for (const Node& n : nodes) g.tracks.push_back({n.id, "T" + std::to_string(n.id), patch(n.id), graph::TrackRole::Audio, graph::kNone});
    const auto group = static_cast<uint32_t>(g.tracks.size());
    g.tracks.push_back({kToneGroup, "G", patch(kToneGroup), graph::TrackRole::Group, graph::kNone});
    g.tracks.push_back({kToneMaster, "M", patch(kToneMaster), graph::TrackRole::Master, graph::kNone});
    for (uint32_t k = 0; k < nodes.size(); ++k)
      g.wires.push_back({{k, "out"}, {nodes[k].inGroup ? group : group + 1, "in"}, graph::WireKind::Audio});
    g.wires.push_back({{group, "out"}, {group + 1, "in"}, graph::WireKind::Audio});
    g.output = {group + 1, "out"};
    return g;
  }
  // The publisher's numbers: not the ids, not the order, the same for a track in every layout.
  static uint32_t slotOf(uint32_t id) { return (id * 37u + 5u) % 251u; }
  static void views(eng::ProjectLayout& l) {
    l.busView.assign(l.busKey.size(), eng::kNoSourceSlot);
    for (size_t b = 0; b < l.busKey.size(); ++b)
      if (l.busKey[b].ends_with(":out")) l.busView[b] = slotOf(static_cast<uint32_t>(std::stoul(l.busKey[b])));
  }
  void start(const std::vector<Node>& nodes, eng::AudioWorkers* w) {
    compiler = std::make_unique<eng::ProjectCompiler>(compileOptions());
    auto b = compiler->build(graphOf(nodes));
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
    views(b.value().layout);
    eng::ProjectConfig pc;
    pc.sampleRate = kSr;
    pc.maxBlockFrames = kBlock;
    pc.numOut = 2;
    pc.parallelMinMicros = 0;
    auto prog = eng::ProjectProgram::create(pc, b.value().layout);
    REQUIRE(prog.ok());
    program = std::move(prog.value());
    program->setWorkers(w);
    for (uint32_t u = 0; u < b.value().images.size(); ++u) {
      const auto st = program->publish(u, std::move(b.value().images[u]));
      REQUIRE_MESSAGE(st.ok(), (st.ok() ? "" : st.error().message));
    }
  }
  void change(const std::vector<Node>& nodes) {
    auto tb = compiler->rebuild(graphOf(nodes), {});
    REQUIRE_MESSAGE(tb.ok(), (tb.ok() ? "" : tb.error().message));
    views(tb.value().layout);
    auto st = program->publishTopology(tb.value().layout, std::move(tb.value().units));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? "" : st.error().message));
  }
  // Looks at these tracks: the ones it looked at already keep their rings.
  void look(const std::vector<uint32_t>& ids) {
    looked = ids;
    if (clock == nullptr) clock = std::make_shared<eng::SourceClock>();
    auto set = std::make_shared<eng::SourceTaps>();
    set->clock = clock;
    set->solo = solo, set->added = added;
    for (const uint32_t id : ids) {
      auto it = std::find_if(heard.begin(), heard.end(), [&](const Heard& h) { return h.id == id && h.tap != nullptr; });
      if (it == heard.end()) it = heard.insert(heard.end(), {id, std::make_shared<eng::SourceTap>(8192u, kBlock), 0, {}, {}});
      set->taps.push_back({slotOf(id), it->tap});
    }
    for (Heard& h : heard)
      if (std::find(ids.begin(), ids.end(), h.id) == ids.end()) h.tap = nullptr;  // its ring stands still from here on
    program->setSourceTaps(std::move(set));
  }
  // VS.52: only what the group makes of `members` is heard, through the master, which hears `beside` too.
  void hearAdded(const std::vector<uint32_t>& members, const std::vector<uint32_t>& beside) {
    if (solo == nullptr) solo = std::make_shared<eng::AddedSolo>(kSr, kBlock);
    ++added.serial;
    added.members.clear(), added.through.assign(1, {{of(kToneGroup).tap}, of(kToneMaster).tap});
    for (const uint32_t id : members) added.members.push_back({of(id).tap, 0});
    for (const uint32_t id : beside) added.through[0].before.push_back(of(id).tap);
    added.after = of(kToneGroup).tap;
    look(looked);
  }
  // The level of a track's tone at the device, left, in the last `blocks` blocks.
  double atDevice(uint32_t id, size_t blocks = 100) const {
    const size_t n = blocks * kBlock, from = res.out.size() / (2 * kBlock) - blocks;
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < n; ++i) {
      const double w = 1.0 - std::cos(6.283185307179586 * static_cast<double>(i) / static_cast<double>(n)), a = 6.283185307179586 * (150 + 97 * id) / kSr * static_cast<double>(i);
      const double x = res.out[(from + i / kBlock) * 2 * kBlock + i % kBlock];
      re += w * x * std::cos(a), im += w * x * std::sin(a);
    }
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(n);
  }
  void close() {
    program->setSourceTaps(nullptr);
    clock = nullptr;
  }
  void block() {
    std::vector<float> l(kBlock), r(kBlock);
    float* outs[2] = {l.data(), r.data()};
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = time;
    const uint64_t before = pq::alloc_trap::violationCount();
    {
      pq::RtScope rt;
      pq::DenormalGuard dg;
      program->process(ab);
    }
    res.violations += pq::alloc_trap::violationCount() - before;
    res.parallelBlocks += program->ranParallel() ? 1 : 0;
    res.out.insert(res.out.end(), l.begin(), l.end());
    res.out.insert(res.out.end(), r.begin(), r.end());
    time += kBlock;
  }
  void run(uint32_t blocks) {
    for (uint32_t k = 0; k < blocks; ++k) {
      block();
      if (clock == nullptr) continue;
      const uint64_t end = clock->frame.load();
      eng::SourceClock::Piece p;
      while (clock->pieces.tryPop(p)) pieces.push_back(p);
      for (Heard& h : heard) {
        if (h.tap == nullptr || h.tap->origin.load() == eng::SourceTap::kNever) continue;
        const uint64_t to = end - h.tap->origin.load();
        const auto n = static_cast<uint32_t>(to - h.read);
        const size_t at = h.l.size();
        h.l.resize(at + n);
        h.r.resize(at + n);
        if (n == 0) continue;
        REQUIRE(h.tap->ring.read(0, h.read, n, h.l.data() + at) == n);
        REQUIRE(h.tap->ring.read(1, h.read, n, h.r.data() + at) == n);
        h.read = to;
      }
    }
    program->collect();
  }
  Heard& of(uint32_t id) {
    const auto it = std::find_if(heard.begin(), heard.end(), [&](const Heard& h) { return h.id == id; });
    REQUIRE(it != heard.end());
    return *it;
  }
  // The last `frames` frames of track `id`: its own tone at its own level (or silence).
  void check(uint32_t id, bool sounds, uint32_t frames = 640) {
    CAPTURE(id);
    const Heard& h = of(id);
    REQUIRE(h.l.size() >= frames);
    double sum = 0.0, tone = 0.0, quad = 0.0;
    const double w = 6.283185307179586 * (150 + 97 * id) / kSr;
    for (size_t i = h.l.size() - frames; i < h.l.size(); ++i) {
      sum += static_cast<double>(h.l[i]) * h.l[i];
      tone += h.l[i] * std::sin(w * static_cast<double>(i));
      quad += h.l[i] * std::cos(w * static_cast<double>(i));
    }
    if (!sounds) {
      CHECK(sum == 0.0);
      return;
    }
    const double power = sum / frames, level = toneL(id) * toneL(id) / 2.0;
    CHECK(power == doctest::Approx(level).epsilon(0.12));  // (not whole periods)
    CHECK(2.0 * (tone * tone + quad * quad) / (static_cast<double>(frames) * frames) == doctest::Approx(power).epsilon(0.12));
  }
  // Every frame it ever got is its own track's.
  void allItsOwn() {
    for (const Heard& h : heard) {
      if (h.id >= kToneGroup) continue;
      CAPTURE(h.id);
      size_t wrong = 0;
      for (size_t i = 0; i < h.l.size(); ++i) wrong += std::fabs(h.r[i] - toneRatio(h.id) * h.l[i]) > 2e-6 ? 1 : 0;
      CHECK(wrong == 0);
      res.buses.insert(res.buses.end(), h.l.begin(), h.l.end());
      res.buses.insert(res.buses.end(), h.r.begin(), h.r.end());
    }
  }
};

}  // namespace

TEST_CASE("VS.1 oracle: source taps never carry another track's sound while tracks come, go, move and are grouped") {
  oracle([](eng::AudioWorkers* w) {
    ToneRig r;
    r.start({{1, false}, {2, false}, {3, false}, {4, false}, {5, true}, {6, true}}, w);
    r.run(30);  // nobody looks
    r.look({1, 2, 3, 4, 5, 6, 7, kToneGroup});
    r.run(40);
    for (const uint32_t id : {1u, 2u, 3u, 4u, 5u, 6u}) r.check(id, true);
    r.check(7, false);  // not there yet
    // In front of the others (every bus index moves), one gone, one into the group, the order turned round.
    const std::vector<std::vector<ToneRig::Node>> edits = {
        {{7, false}, {1, false}, {2, false}, {3, false}, {4, false}, {5, true}, {6, true}},
        {{7, false}, {1, false}, {3, false}, {4, false}, {5, true}, {6, true}},
        {{7, false}, {1, false}, {3, true}, {4, false}, {5, true}, {6, true}},
        {{6, true}, {5, true}, {4, false}, {3, true}, {1, false}, {7, false}},
        {{6, false}, {4, true}, {3, true}, {2, false}, {1, false}, {7, false}},
    };
    for (const auto& nodes : edits) {
      r.change(nodes);
      r.run(40);
      for (uint32_t id = 1; id <= 7; ++id)
        r.check(id, std::any_of(nodes.begin(), nodes.end(), [&](const ToneRig::Node& n) { return n.id == id; }));
    }
    // One source less to look at: the others' rings go on.
    r.look({2, 3, 4});
    r.run(30);
    r.check(3, true);
    // Closed and opened again while it runs: new rings, a new clock.
    r.allItsOwn();
    r.close();
    r.run(20);
    r.heard.clear();
    r.look({1, 4, 6, kToneGroup});
    r.run(40);
    r.check(1, true);
    r.check(4, true);
    r.allItsOwn();
    CHECK(r.program->stats().topologySwitches == edits.size());
    r.res.zombieRuns = r.program->stats().zombieRuns;
    CHECK(r.res.zombieRuns > 0);
    return r.res;
  });
}

// Track 6 goes into the group, but the plan does not say so: its tone is what the group adds.
TEST_CASE("VS.52 oracle: only what a group adds is heard, made of the rings after the graph; the prints stay, and nobody's sound is another's") {
  const auto about = [](uint32_t id, double part) { return doctest::Approx(toneL(id)).epsilon(part).scale(0.0); };  // (Approx alone adds 1 to so quiet a level: silence would pass)
  oracle([&about](eng::AudioWorkers* w) {
    ToneRig r;
    r.start({{1, false}, {2, false}, {5, true}, {6, true}}, w);
    r.look({1, 2, 5, 6, kToneGroup, kToneMaster});
    r.run(120);
    for (const uint32_t id : {1u, 2u, 5u, 6u}) CHECK(r.atDevice(id) == about(id, 0.02));
    r.hearAdded({5}, {1, 2});
    r.run(400);
    CHECK(r.atDevice(6) == about(6, 0.1));
    for (const uint32_t id : {1u, 2u, 5u}) CHECK(r.atDevice(id) < 0.01 * toneL(6));
    // The order and who is where change under it: the rings are the tracks' own, and it goes on.
    r.change({{5, true}, {6, true}, {2, false}, {1, false}});
    r.run(200);
    CHECK(r.atDevice(6) == about(6, 0.1));
    for (const uint32_t id : {1u, 2u, 5u}) CHECK(r.atDevice(id) < 0.01 * toneL(6));
    for (const uint32_t id : {1u, 2u, 5u, 6u}) r.check(id, true);
    r.allItsOwn();
    // Closed from one block to the next.
    r.close();
    r.run(120);
    for (const uint32_t id : {1u, 2u, 5u, 6u}) CHECK(r.atDevice(id) == about(id, 0.02));
    return r.res;
  });
}

TEST_CASE("VS.1: the source clock: one piece per block, split at a jump; a silent source is known without reading it") {
  ToneRig r;
  r.start({{1, false}, {2, true}}, nullptr);
  r.look({1, 9});
  r.run(4);  // stopped
  REQUIRE(r.pieces.size() == 4);
  for (size_t i = 0; i < 4; ++i) {
    CHECK(r.pieces[i].frame == i * kBlock);
    CHECK(r.pieces[i].frames == kBlock);
    CHECK_FALSE(r.pieces[i].playing);
    CHECK(r.pieces[i].ticksPerFrame == 0.0);
  }
  r.pieces.clear();
  eng::TransportSnapshot& t = r.program->transport();
  t.playing = true;
  t.beat = 8.0;
  t.beatsPerFrame = 1.0 / 24000.0;
  r.run(2);
  t.jumpFrame = 20;  // a loop wrap inside the block
  t.jumpBeat = 4.0;
  t.jumpBeatsPerFrame = 1.0 / 24000.0;
  r.run(1);
  t.jumpFrame = eng::TransportSnapshot::kNoJump;
  t.beat = 4.0 + 44.0 / 24000.0;
  r.run(1);
  REQUIRE(r.pieces.size() == 5);
  constexpr auto kTicks = static_cast<double>(pq::kPpq);
  CHECK(r.pieces[0].tick == doctest::Approx(8.0 * kTicks));
  CHECK(r.pieces[0].ticksPerFrame == doctest::Approx(kTicks / 24000.0));
  CHECK(r.pieces[1].tick == doctest::Approx((8.0 + kBlock / 24000.0) * kTicks));
  CHECK(r.pieces[2].frames == 20);
  CHECK(r.pieces[3].frame == r.pieces[2].frame + 20);
  CHECK(r.pieces[3].frames == kBlock - 20);
  CHECK(r.pieces[3].tick == doctest::Approx(4.0 * kTicks));
  CHECK(r.pieces[3].playing);
  CHECK(r.pieces[4].tick == doctest::Approx(r.pieces[3].tick + 44.0 * kTicks / 24000.0));
  CHECK(r.clock->frame.load() == 8 * kBlock);
  CHECK(r.of(1).tap->loud.load() == 8 * kBlock);
  CHECK(r.of(9).tap->loud.load() == 0);  // no such track: silence, and the ring moves with the others
  CHECK(r.of(9).l.size() == 8 * kBlock);
  CHECK(r.res.violations == 0);
}

TEST_CASE("VS.1 perf: what the source taps of 16 stereo tracks cost the audio thread" * doctest::test_suite("perf")) {
  ToneRig r;
  std::vector<ToneRig::Node> nodes;
  std::vector<uint32_t> ids;
  for (uint32_t id = 1; id <= 16; ++id) {
    nodes.push_back({id, id > 8});
    ids.push_back(id);
  }
  r.start(nodes, nullptr);
  std::vector<float> l(kBlock), rr(kBlock);
  float* outs[2] = {l.data(), rr.data()};
  auto blocks = [&](std::vector<double>& ns) {  // (the blocks alone: no reading, nothing kept)
    for (int k = 0; k < 25; ++k) {
      constexpr int kRun = 20;  // (the clock ticks in steps of 100 ns)
      const auto t0 = std::chrono::steady_clock::now();
      for (int b = 0; b < kRun; ++b) {
        eng::AudioBlock ab;
        ab.out = outs;
        ab.numOut = 2;
        ab.frames = kBlock;
        ab.frameTime = r.time;
        r.program->process(ab);
        r.time += kBlock;
      }
      ns.push_back(std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / kRun);
      eng::SourceClock::Piece p;
      while (r.clock != nullptr && r.clock->pieces.tryPop(p)) {
      }
    }
    r.program->collect();
  };
  std::vector<double> closed, open, warm;
  blocks(warm);
  for (int k = 0; k < 20; ++k) {
    r.close();
    r.heard.clear();
    blocks(closed);
    r.look(ids);
    blocks(warm);  // the new rings' pages are touched
    r.look(ids);
    blocks(open);
  }
  auto median = [](std::vector<double>& v) {
    std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(v.size() / 2), v.end());
    return v[v.size() / 2];
  };
  const double a = median(closed), b = median(open), block = 1e9 * kBlock / kSr;
  std::printf("source taps, 16 stereo tracks, %u frames: %.0f ns a block closed, %.0f open: %.3f %% of a core\n", kBlock, a, b, 100.0 * (b - a) / block);
  CHECK(100.0 * (b - a) / block < 0.05);
}
