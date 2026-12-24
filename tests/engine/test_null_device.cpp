#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/block_adapter.h"
#include "pq/engine/null_device.h"

using namespace pq::engine;

namespace {

// Device-level callback that checks the environment the runner sets up and the frames/time it is given.
// Atomics because the threaded tests read them from the test thread.
struct Probe {
  std::atomic<uint64_t> calls{0};
  std::atomic<uint64_t> frames{0};
  std::atomic<uint64_t> wrongTime{0};
  std::atomic<uint64_t> notRt{0};
  std::atomic<uint64_t> noFtz{0};
  std::atomic<uint32_t> lastFrames{0};
  std::atomic<uint32_t> threadId{0};
  int64_t nextTime = 0;
  bool allocate = false;
  // Optional: the TSC at the start of each callback, for the first `stampCap` callbacks (preallocated by the test).
  uint64_t* stamps = nullptr;
  uint64_t stampCap = 0;

  static void process(void* user, const AudioBlock& b) noexcept {
    auto& p = *static_cast<Probe*>(user);
    const uint64_t k = p.calls.fetch_add(1, std::memory_order_relaxed);
    if (k < p.stampCap) p.stamps[k] = readTsc();
    p.frames.fetch_add(b.frames, std::memory_order_relaxed);
    p.lastFrames.store(b.frames, std::memory_order_relaxed);
    p.threadId.store(GetCurrentThreadIdForTest(), std::memory_order_relaxed);
    if (b.frameTime != p.nextTime) p.wrongTime.fetch_add(1, std::memory_order_relaxed);
    p.nextTime = b.frameTime + b.frames;
    if (!pq::inRtScope()) p.notRt.fetch_add(1, std::memory_order_relaxed);
    if (!pq::DenormalGuard::active()) p.noFtz.fetch_add(1, std::memory_order_relaxed);
    // out = 2·in (or a constant for output-only streams).
    for (uint32_t c = 0; c < b.numOut; ++c)
      for (uint32_t i = 0; i < b.frames; ++i) b.out[c][i] = c < b.numIn ? 2.0f * b.in[c][i] : 0.5f;
    if (p.allocate) {
      int* leak = new int(1);
      delete leak;
    }
  }

  static uint32_t GetCurrentThreadIdForTest() noexcept {
    return static_cast<uint32_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
  }
};

StreamConfig config(uint32_t bufferFrames, uint32_t in, uint32_t out, uint32_t rate = 48000) {
  StreamConfig c;
  c.bufferFrames = bufferFrames;
  c.inputChannels = in;
  c.outputChannels = out;
  c.sampleRate = rate;
  return c;
}

}  // namespace

TEST_CASE("null device: enumerate and open errors") {
  NullDevice dev;
  auto list = dev.enumerate();
  REQUIRE(list.ok());
  REQUIRE(list->size() == 1);
  CHECK((*list)[0].isDefaultOutput);
  CHECK((*list)[0].outputChannels == kMaxChannels);

  Probe probe;
  const AudioCallback cb{&Probe::process, &probe};
  CHECK(dev.open(config(0, 0, 2), cb).error().code == pq::ErrorCode::InvalidArgument);
  CHECK(dev.open(config(64, 0, kMaxChannels + 1), cb).error().code == pq::ErrorCode::InvalidArgument);
  CHECK(dev.open(config(64, 0, 2), AudioCallback{}).error().code == pq::ErrorCode::InvalidArgument);
  StreamConfig bad = config(64, 0, 2);
  bad.outputDevice = 5;
  CHECK(dev.open(bad, cb).error().code == pq::ErrorCode::NotFound);
  CHECK(dev.start().error().code == pq::ErrorCode::InvalidArgument);  // nothing open

  auto info = dev.open(config(64, 0, 2, 0), cb);
  REQUIRE(info.ok());
  CHECK(info->sampleRate == 48000);  // 0 = default rate
  CHECK(dev.open(config(64, 0, 2), cb).error().code == pq::ErrorCode::InvalidArgument);  // already open
  dev.close();
  CHECK_FALSE(dev.isOpen());
  CHECK(dev.open(config(64, 0, 2), cb).ok());  // reopen after close
}

TEST_CASE("null device: manual mode delivers exact buffer sizes, frame times and data") {
  for (uint32_t bufferFrames : {1u, 37u, 64u, 480u}) {
    CAPTURE(bufferFrames);
    NullDevice dev;
    Probe probe;
    auto info = dev.open(config(bufferFrames, 1, 2), {&Probe::process, &probe});
    REQUIRE(info.ok());
    CHECK(info->bufferFrames == bufferFrames);
    CHECK(info->inputChannels == 1);
    CHECK(info->outputChannels == 2);

    for (uint32_t k = 0; k < 10; ++k) {
      for (uint32_t i = 0; i < bufferFrames; ++i) dev.input(0)[i] = static_cast<float>(k * bufferFrames + i);
      dev.processBlock();
      CHECK(probe.lastFrames.load() == bufferFrames);
      bool ok = true;
      for (uint32_t i = 0; i < bufferFrames; ++i) {
        ok = ok && dev.output(0)[i] == 2.0f * static_cast<float>(k * bufferFrames + i);
        ok = ok && dev.output(1)[i] == 0.5f;
      }
      CHECK(ok);
    }
    CHECK(probe.calls.load() == 10);
    CHECK(probe.frames.load() == 10ull * bufferFrames);
    CHECK(probe.wrongTime.load() == 0);
    CHECK(probe.notRt.load() == 0);
    CHECK(probe.noFtz.load() == 0);
    // The runner restores the caller's MXCSR afterwards.
    CHECK_FALSE(pq::DenormalGuard::active());

    const auto st = dev.stats().snapshot();
    CHECK(st.callbacks == 10);
    CHECK(st.frames == 10ull * bufferFrames);
    CHECK(st.xruns() == 0);
    CHECK(st.periodUs == doctest::Approx(1e6 * bufferFrames / 48000.0));
    CHECK(st.meanDurationUs > 0.0);
    CHECK(st.maxDurationUs >= st.meanDurationUs);
  }
}

TEST_CASE("null device: shorter blocks are delivered as asked, longer ones clamped to the buffer") {
  NullDevice dev;
  Probe probe;
  REQUIRE(dev.open(config(37, 0, 2), {&Probe::process, &probe}).ok());
  dev.processBlock(5);
  CHECK(probe.lastFrames.load() == 5);
  dev.processBlock(1000);
  CHECK(probe.lastFrames.load() == 37);
  CHECK(probe.wrongTime.load() == 0);
  CHECK(dev.stats().snapshot().frames == 42);
}

TEST_CASE("null device: backend xrun flags are counted") {
  NullDevice dev;
  Probe probe;
  REQUIRE(dev.open(config(64, 0, 2), {&Probe::process, &probe}).ok());
  dev.processBlock(0, true, false);
  dev.processBlock(0, false, true);
  dev.processBlock(0, true, true);
  dev.processBlock();
  const auto st = dev.stats().snapshot();
  CHECK(st.inputOverflows == 2);
  CHECK(st.outputUnderflows == 2);
  CHECK(st.xruns() == 4);
  CHECK(st.callbacks == 4);
}

TEST_CASE("null device: a callback slower than the buffer period counts as a deadline miss") {
  struct Slow {
    static void process(void*, const AudioBlock& b) noexcept {
      const uint64_t until = readTsc() + static_cast<uint64_t>(tscFrequencyHz() * 0.003);  // 3 ms > 1 ms period
      while (readTsc() < until) {
      }
      for (uint32_t c = 0; c < b.numOut; ++c)
        for (uint32_t i = 0; i < b.frames; ++i) b.out[c][i] = 0.0f;
    }
  };
  (void)tscFrequencyHz();  // calibrate outside the callback
  NullDevice dev;
  REQUIRE(dev.open(config(48, 0, 1), {&Slow::process, nullptr}).ok());  // 1 ms at 48 kHz
  dev.processBlock();
  const auto st = dev.stats().snapshot();
  CHECK(st.deadlineMisses == 1);
  CHECK(st.maxDurationUs > 2500.0);
  CHECK(st.maxDurationUs < 100000.0);
}

TEST_CASE("callback stats: a long callback, a gap and a device underrun are kept with their times; a normal one is not") {
  CallbackStats stats;
  stats.reset(480, 48000);  // 10 ms
  const double ms = tscFrequencyHz() / 1000.0;
  const uint64_t begin = readTsc() - static_cast<uint64_t>(5000.0 * ms);  // the stream began 5 s ago
  auto at = [&](double t) { return begin + static_cast<uint64_t>(t * ms); };
  double t = 0.0;
  const uint64_t violations = pq::alloc_trap::countRtViolations([&] {
    for (int k = 0; k < 20; ++k) {
      if (k == 15) t += 30.0;  // 40 ms after the one before it
      if (k == 10) t += 10.0;  // two periods: a driver's rhythm, nothing late
      const double inside = k == 7 ? 14.0 : 2.0;
      stats.record(at(t), at(t + inside), 480, false, k == 18);
      t += 10.0;
    }
  });
  CHECK(violations == 0);
  const CallbackStats::Snapshot s = stats.snapshot();
  CHECK(s.callbacks == 20);
  CHECK(s.deadlineMisses == 1);
  CHECK(s.lateCallbacks == 3);
  REQUIRE(s.numLate == 3);
  const double agoMs[3] = {5000.0 - 70.0, 5000.0 - 190.0, 5000.0 - 220.0}, inside[3] = {14.0, 2.0, 2.0}, gap[3] = {10.0, 40.0, 10.0};
  for (int i = 0; i < 3; ++i) {
    CAPTURE(i);
    CHECK(s.late[i].secondsAgo * 1000.0 >= agoMs[i] - 0.1);
    CHECK(s.late[i].secondsAgo * 1000.0 < agoMs[i] + 2000.0);  // (a busy machine between the two clock reads)
    CHECK(s.late[i].durationUs == doctest::Approx(inside[i] * 1000.0).epsilon(1e-4));
    CHECK(s.late[i].gapUs == doctest::Approx(gap[i] * 1000.0).epsilon(1e-4));
    CHECK(s.late[i].underflow == (i == 2));
  }
  const std::string text = describeLateCallbacks(s);
  CHECK(std::count(text.begin(), text.end(), '\n') == 3);
  CHECK(text.find("14.00 ms inside the callback, 10.00 ms after the one before it\n") != std::string::npos);
  CHECK(text.find("2.00 ms inside the callback, 40.00 ms after the one before it\n") != std::string::npos);
  CHECK(text.find("device underrun\n") != std::string::npos);
  // More than it keeps: the newest, oldest first. A new stream starts empty.
  for (int k = 0; k < 40; ++k, t += 20.0) stats.record(at(t), at(t + 11.0 + k), 480, false, false);
  const CallbackStats::Snapshot many = stats.snapshot();
  CHECK(many.lateCallbacks == 43);
  REQUIRE(many.numLate == CallbackStats::kLateKept);
  for (uint32_t i = 0; i < many.numLate; ++i) CHECK(many.late[i].durationUs == doctest::Approx((11.0 + 24.0 + i) * 1000.0).epsilon(1e-4));
  stats.reset(480, 48000);
  CHECK(stats.snapshot().numLate == 0);
  CHECK(describeLateCallbacks(stats.snapshot()).empty());
}

TEST_CASE("callback stats: a reader beside the audio thread never sees half a late callback") {
  CallbackStats stats;
  stats.reset(48, 48000);
  const auto unit = static_cast<uint64_t>(tscFrequencyHz() * 0.002);  // twice the period
  std::atomic<bool> done{false};
  std::thread writer([&] {  // each gap is twice the duration of the callback after it
    uint64_t start = 1;
    for (uint64_t k = 0; k < 200000; ++k) {
      const uint64_t dur = unit * (1 + k % 97);
      start += 2 * dur;
      stats.record(start, start + dur, 48, false, false);
    }
    done.store(true, std::memory_order_release);
  });
  uint64_t torn = 0;
  while (!done.load(std::memory_order_acquire)) {
    const CallbackStats::Snapshot s = stats.snapshot();
    for (uint32_t i = 0; i < s.numLate; ++i)
      if (s.late[i].gapUs != 0.0 && std::fabs(s.late[i].gapUs - 2.0 * s.late[i].durationUs) > 1e-6 * s.late[i].gapUs) ++torn;
  }
  writer.join();
  CHECK(torn == 0);
  CHECK(stats.snapshot().lateCallbacks == 200000);
}

TEST_CASE("null device: the callback path runs under RtScope (allocation trap)") {
  NullDevice dev;
  Probe probe;
  REQUIRE(dev.open(config(37, 2, 2), {&Probe::process, &probe}).ok());
  // Clean callback: no violations across the whole device → runner → engine path.
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (int k = 0; k < 20; ++k) dev.processBlock();
        }) == 0);
  // An allocating callback is caught, which proves the scope really covers the engine call. No outer RtScope
  // here: the runner opens its own.
  probe.allocate = true;
  pq::alloc_trap::ExpectViolations expect;
  dev.processBlock();
  CHECK(expect.count() == 2);  // the new and the delete
  probe.allocate = false;
}

TEST_CASE("null device + block adapter: odd device buffers reach the engine as fixed blocks, allocation-free") {
  struct Engine {
    uint64_t calls = 0;
    uint64_t wrongFrames = 0;
    static void process(void* user, const AudioBlock& b) noexcept {
      auto& e = *static_cast<Engine*>(user);
      ++e.calls;
      if (b.frames != 32) ++e.wrongFrames;
      for (uint32_t c = 0; c < b.numOut; ++c)
        for (uint32_t i = 0; i < b.frames; ++i) b.out[c][i] = b.in[c][i];
    }
  };
  for (uint32_t bufferFrames : {1u, 37u, 480u}) {
    CAPTURE(bufferFrames);
    Engine engine;
    BlockAdapter adapter;
    NullDevice dev;
    auto info = dev.open(config(bufferFrames, 2, 2), adapter.deviceCallback());
    REQUIRE(info.ok());
    REQUIRE(adapter.prepare({&Engine::process, &engine}, 2, 2, 32, info->bufferFrames));
    CHECK(adapter.directMode() == (bufferFrames == 480));
    const uint32_t callbacks = 9600 / bufferFrames;
    uint64_t bad = 0;
    const uint32_t latency = adapter.latencyFrames();
    CHECK(pq::alloc_trap::countRtViolations([&] {
            for (uint32_t k = 0; k < callbacks; ++k) {
              for (uint32_t c = 0; c < 2; ++c)
                for (uint32_t i = 0; i < bufferFrames; ++i)
                  dev.input(c)[i] = static_cast<float>(k * bufferFrames + i + 1);
              dev.processBlock();
              for (uint32_t c = 0; c < 2; ++c)
                for (uint32_t i = 0; i < bufferFrames; ++i) {
                  const uint32_t t = k * bufferFrames + i;
                  const float want = t < latency ? 0.0f : static_cast<float>(t - latency + 1);
                  if (dev.output(c)[i] != want) ++bad;
                }
            }
          }) == 0);
    CHECK(bad == 0);
    CHECK(engine.calls == callbacks * bufferFrames / 32);
    CHECK(engine.wrongFrames == 0);
  }
}

namespace {

// One threaded run of ~600 ms (T0.x-flake). The test thread's sleep and the device thread's wake-ups are up to
// the OS scheduler, which on a shared machine can be late by many milliseconds; the per-callback TSC stamps let
// the checks be stated in terms that late scheduling cannot break.
struct ThreadedRun {
  double elapsedS = 0;  // test thread: start() to stop() returned
  std::vector<uint64_t> stamps;
  uint64_t stamped = 0;  // valid entries of `stamps`
};

ThreadedRun runThreaded(NullDevice& dev, Probe& probe) {
  ThreadedRun r;
  r.stamps.assign(1u << 16, 0);  // 87 s of 64-frame callbacks: every callback of the run is stamped
  probe.stamps = r.stamps.data();
  probe.stampCap = r.stamps.size();
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(dev.start().ok());
  CHECK(dev.isRunning());
  CHECK(dev.start().error().code == pq::ErrorCode::InvalidArgument);  // already running
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  REQUIRE(dev.stop().ok());  // joins the device thread: its writes to `stamps` are visible below
  r.elapsedS = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  probe.stamps = nullptr;
  probe.stampCap = 0;
  r.stamped = std::min<uint64_t>(probe.calls.load(), r.stamps.size());
  return r;
}

}  // namespace

TEST_CASE("null device: threaded mode keeps the buffer cadence") {
  // Load-independent (T0.x-flake): a late wake-up delays callbacks but can never make them early, and the device
  // thread waits only when it is less than one period behind its absolute deadlines (otherwise it catches up at
  // once). So (1) no callback runs ahead of real time, and (2) in the second half of the run some callback is
  // within 2 periods of its deadline: the thread caught up at least once. A thread that sleeps a relative period
  // instead drifts further behind with every callback. The wall-clock rate check (calls ≈ elapsed / period, which
  // needs the thread to be scheduled on time) is the perf-labelled case below.
  for (uint32_t bufferFrames : {64u, 480u}) {
    CAPTURE(bufferFrames);
    NullDevice dev;
    Probe probe;
    REQUIRE(dev.open(config(bufferFrames, 0, 2), {&Probe::process, &probe}).ok());
    const uint64_t violationsBefore = pq::alloc_trap::violationCount();
    const ThreadedRun run = runThreaded(dev, probe);
    CHECK_FALSE(dev.isRunning());

    const double period = bufferFrames / 48000.0;
    const double expected = run.elapsedS / period;
    const auto calls = static_cast<double>(probe.calls.load());
    CAPTURE(expected);
    CAPTURE(calls);
    REQUIRE(run.stamped >= 2);
    REQUIRE(run.stamped == probe.calls.load());
    CHECK(calls <= expected * 1.05 + 3);  // never ahead of real time (plus the first, immediate callback)
    // Lag of callback k behind its deadline k·period, in periods, measured from the first callback.
    const double ticksPerPeriod = tscFrequencyHz() * period;
    auto lag = [&](uint64_t k) {
      return static_cast<double>(run.stamps[k] - run.stamps[0]) / ticksPerPeriod - static_cast<double>(k);
    };
    double minLag = 0, minLagLateHalf = 1e300;
    for (uint64_t k = 1; k < run.stamped; ++k) {
      minLag = std::min(minLag, lag(k));
      if (k >= run.stamped / 2) minLagLateHalf = std::min(minLagLateHalf, lag(k));
    }
    MESSAGE(bufferFrames << " frames: " << calls << " callbacks in " << run.elapsedS << " s (" << expected
                         << " periods); lag behind deadline (periods): min " << minLag << ", min in the second half "
                         << minLagLateHalf);
    CHECK(minLag >= -1.0);         // no callback a period or more ahead of its deadline
    CHECK(minLagLateHalf <= 2.0);  // caught up in the second half
    CHECK(probe.frames.load() == probe.calls.load() * bufferFrames);
    CHECK(probe.wrongTime.load() == 0);
    CHECK(probe.notRt.load() == 0);
    CHECK(probe.noFtz.load() == 0);
    CHECK(probe.threadId.load() != Probe::GetCurrentThreadIdForTest());
    CHECK(pq::alloc_trap::violationCount() == violationsBefore);
    CHECK(dev.stats().snapshot().callbacks == probe.calls.load());

    // Restart works and continues the stream's frame time. "Eventually" (T0.x-flake): the new thread's first
    // callback is immediate, but on a loaded machine the thread may not be scheduled for a while: up to 10 s.
    const uint64_t before = probe.calls.load();
    REQUIRE(dev.start().ok());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (probe.calls.load() == before && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(dev.stop().ok());
    CHECK(probe.calls.load() > before);
    CHECK(probe.wrongTime.load() == 0);
  }
}

TEST_CASE("null device (perf): threaded callback count tracks wall time" * doctest::test_suite("perf")) {
  // Moved out of the default suite (T0.x-flake): needs the device thread to be scheduled on time for most of the
  // 600 ms, which a machine busy with parallel builds does not guarantee. ctest -L perf.
  for (uint32_t bufferFrames : {64u, 480u}) {
    CAPTURE(bufferFrames);
    NullDevice dev;
    Probe probe;
    REQUIRE(dev.open(config(bufferFrames, 0, 2), {&Probe::process, &probe}).ok());
    const ThreadedRun run = runThreaded(dev, probe);
    const double expected = run.elapsedS / (bufferFrames / 48000.0);
    const auto calls = static_cast<double>(probe.calls.load());
    CAPTURE(expected);
    CAPTURE(calls);
    CHECK(calls >= expected * 0.8 - 3);
    CHECK(calls <= expected * 1.05 + 3);
  }
}
