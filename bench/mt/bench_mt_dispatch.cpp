// MT.0 (docs/plans/MT.md, docs/reviews/MT-measure.md): what dispatching one engine block to worker threads costs on
// this machine. Standalone (no engine code), so MT.1 can re-run it next to its pool.
//   prim/…    single-thread costs: an atomic decrement, resetting a 100-task dependency array (memcpy), a bounded MPMC
//             push + pop (Vyukov), a wake call with nobody waiting; and the cross-core cache-line round trip
//   wake/…    a parked thread woken by the "audio" thread: WaitOnAddress / WakeByAddressSingle, an auto-reset event,
//             a semaphore, and a spinning thread (_mm_pause): the latency from the signal to the woken thread running
//             (rdtsc on both sides; invariant TSC) and what the signalling call costs the audio thread. The audio thread
//             sleeps ~1.33 ms between wakes (a 64-frame period), so the parked thread really is parked (its core may
//             sleep too, as in the app). Both threads: THREAD_PRIORITY_TIME_CRITICAL, or MMCSS "Pro Audio" (critical)
//             in the "mmcss" rows. Not pinned (the app will not pin either).
//   pause     the latency of one _mm_pause on this CPU, and the CPU a spin window burns per block
//   forkjoin/ a whole block on a small pool (the audio thread is worker 0; N − 1 threads; one MPMC ready queue,
//             atomic dependency counters, critical-path order is irrelevant here): T independent tasks of c ns each,
//             back to back (workers hot) and one block per 1.33 ms period (workers park: spin window, then
//             WaitOnAddress; the audio thread wakes them with one WakeByAddressAll). Per block: the time, and the
//             overhead over the ideal T·c / N.
// --busy: everything again with a neighbour process burning every logical CPU at normal priority (a compile).
// Usage: pq_bench_mt_dispatch [--iters N] [--busy] [--busy-only] [--burn N (internal: the neighbour)]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// avrt.h needs windows.h first.
#include <avrt.h>
#include <immintrin.h>
#include <intrin.h>

#include "pq_bench.h"

#pragma comment(lib, "Synchronization.lib")
#pragma comment(lib, "Avrt.lib")

using namespace pq;

namespace {

double nsPerTick() {
  static const double v = 1.0 / bench::tscTicksPerNs();
  return v;
}
uint64_t ticks(double ns) { return static_cast<uint64_t>(ns * bench::tscTicksPerNs()); }

void spinFor(uint64_t t) {
  const uint64_t t0 = __rdtsc();
  while (__rdtsc() - t0 < t) _mm_pause();
}

struct alignas(64) PaddedAtomic {
  std::atomic<uint64_t> v{0};
};

// Thread placement for the audio-like threads.
void realtime(bool mmcss) {
  if (mmcss) {
    DWORD idx = 0;
    if (HANDLE h = AvSetMmThreadCharacteristicsW(L"Pro Audio", &idx)) AvSetMmThreadPriority(h, AVRT_PRIORITY_CRITICAL);
  } else {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  }
}

// A period sleep like an audio thread's (1.333 ms: a 64-frame block at 48 kHz).
struct Period {
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  ~Period() {
    if (timer) CloseHandle(timer);
  }
  void wait(double us = 1333.0) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(us * 10.0);
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
    else Sleep(1);
  }
};

void row(const std::string& name, std::vector<double> v, const char* unit = "ns") {
  const bench::Stats s = bench::summarize(std::move(v));
  std::printf("BENCH %-58s min %8.0f  median %8.0f  p99 %8.0f  max %9.0f %s\n", name.c_str(), s.minNs, s.medianNs, s.p99Ns, s.maxNs, unit);
}

// ---- a bounded MPMC queue (Vyukov) ------------------------------------------------------------------------------------

class Mpmc {
public:
  explicit Mpmc(uint32_t cap) : mask_(cap - 1), cells_(cap) {
    for (uint32_t i = 0; i < cap; ++i) cells_[i].seq.store(i, std::memory_order_relaxed);
  }
  bool push(uint32_t v) noexcept {  // RT-safe
    uint64_t pos = tail_.load(std::memory_order_relaxed);
    for (;;) {
      Cell& c = cells_[pos & mask_];
      const uint64_t seq = c.seq.load(std::memory_order_acquire);
      const int64_t d = static_cast<int64_t>(seq) - static_cast<int64_t>(pos);
      if (d == 0) {
        if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          c.v = v;
          c.seq.store(pos + 1, std::memory_order_release);
          return true;
        }
      } else if (d < 0) {
        return false;
      } else {
        pos = tail_.load(std::memory_order_relaxed);
      }
    }
  }
  bool pop(uint32_t& v) noexcept {  // RT-safe
    uint64_t pos = head_.load(std::memory_order_relaxed);
    for (;;) {
      Cell& c = cells_[pos & mask_];
      const uint64_t seq = c.seq.load(std::memory_order_acquire);
      const int64_t d = static_cast<int64_t>(seq) - static_cast<int64_t>(pos + 1);
      if (d == 0) {
        if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          v = c.v;
          c.seq.store(pos + mask_ + 1, std::memory_order_release);
          return true;
        }
      } else if (d < 0) {
        return false;
      } else {
        pos = head_.load(std::memory_order_relaxed);
      }
    }
  }

private:
  struct Cell {
    std::atomic<uint64_t> seq;
    uint32_t v;
  };
  const uint64_t mask_;
  std::vector<Cell> cells_;
  alignas(64) std::atomic<uint64_t> head_{0};
  alignas(64) std::atomic<uint64_t> tail_{0};
};

// ---- prim/ ------------------------------------------------------------------------------------------------------------

void prims() {
  std::atomic<int32_t> a{1 << 30};
  row("prim/atomic fetch_sub (uncontended, per op)", [&] {
    std::vector<double> v;
    for (int r = 0; r < 15; ++r) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < 100000; ++i) a.fetch_sub(1, std::memory_order_acq_rel);
      v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 100000);
    }
    return v;
  }());
  alignas(64) std::atomic<int32_t> counters[100];
  int32_t init[100];
  for (int i = 0; i < 100; ++i) init[i] = i % 3;
  row("prim/reset 100-task dependency array (memcpy 400 B)", [&] {
    std::vector<double> v;
    for (int r = 0; r < 15; ++r) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < 10000; ++i) {
        std::memcpy(static_cast<void*>(counters), init, sizeof init);
        bench::doNotOptimize(counters[i % 100]);
      }
      v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 10000);
    }
    return v;
  }());
  Mpmc q(256);
  row("prim/MPMC push + pop (one thread, per task)", [&] {
    std::vector<double> v;
    uint32_t x = 0;
    for (int r = 0; r < 15; ++r) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < 100000; ++i) {
        q.push(static_cast<uint32_t>(i));
        q.pop(x);
      }
      v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 100000);
    }
    bench::doNotOptimize(x);
    return v;
  }());
  std::atomic<uint32_t> word{0};
  row("prim/WakeByAddressSingle, nobody waiting", [&] {
    std::vector<double> v;
    for (int r = 0; r < 15; ++r) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < 10000; ++i) WakeByAddressSingle(&word);
      v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 10000);
    }
    return v;
  }());
  row("prim/WakeByAddressAll, nobody waiting", [&] {
    std::vector<double> v;
    for (int r = 0; r < 15; ++r) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < 10000; ++i) WakeByAddressAll(&word);
      v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 10000);
    }
    return v;
  }());
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  row("prim/SetEvent (auto-reset), nobody waiting", [&] {
    std::vector<double> v;
    for (int r = 0; r < 15; ++r) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < 10000; ++i) SetEvent(ev);
      v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 10000);
    }
    return v;
  }());
  CloseHandle(ev);
  // Cross-core round trip: two threads on different physical cores bounce one cache line.
  {
    const auto& topo = bench::cpuTopology();
    PaddedAtomic ping;
    constexpr int kN = 200000;
    std::thread t = bench::pinnedThread(topo.coreMask(4), [&] {
      for (int i = 0; i < kN; ++i) {
        while (ping.v.load(std::memory_order_acquire) != static_cast<uint64_t>(2 * i + 1)) _mm_pause();
        ping.v.store(2 * i + 2, std::memory_order_release);
      }
    });
    bench::pinCurrentThread(topo.coreMask(3));
    std::vector<double> v;
    const uint64_t t0 = __rdtsc();
    for (int i = 0; i < kN; ++i) {
      ping.v.store(2 * i + 1, std::memory_order_release);
      while (ping.v.load(std::memory_order_acquire) != static_cast<uint64_t>(2 * i + 2)) _mm_pause();
    }
    v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / kN);
    t.join();
    bench::pinCurrentThread(~0ull >> (64 - topo.logicalProcessors));
    row("prim/cross-core cache-line round trip (pinned, 2 physical cores)", v);
  }
}

// ---- wake/ ------------------------------------------------------------------------------------------------------------

enum class Mech { Address, Event, Semaphore, Spin };
const char* mechName(Mech m) {
  switch (m) {
    case Mech::Address: return "WaitOnAddress / WakeByAddressSingle";
    case Mech::Event: return "auto-reset event (SetEvent)";
    case Mech::Semaphore: return "semaphore (ReleaseSemaphore)";
    case Mech::Spin: return "spin (_mm_pause on an atomic)";
  }
  return "";
}

void wake(Mech m, bool mmcss, int iters, const char* tag) {
  alignas(64) std::atomic<uint32_t> word{0};
  alignas(64) std::atomic<uint64_t> sent{0};
  alignas(64) std::atomic<uint32_t> ack{0};
  std::atomic<bool> stop{false};
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HANDLE sem = CreateSemaphoreW(nullptr, 0, 1 << 20, nullptr);
  std::vector<double> lat(static_cast<size_t>(iters), 0.0), call;
  call.reserve(static_cast<size_t>(iters));
  std::thread worker([&] {
    realtime(mmcss);
    uint32_t seen = 0;
    for (int i = 0; i < iters; ++i) {
      switch (m) {
        case Mech::Address:
          while (word.load(std::memory_order_acquire) == seen) WaitOnAddress(&word, &seen, sizeof seen, INFINITE);
          break;
        case Mech::Event: WaitForSingleObject(ev, INFINITE); break;
        case Mech::Semaphore: WaitForSingleObject(sem, INFINITE); break;
        case Mech::Spin:
          while (word.load(std::memory_order_acquire) == seen) _mm_pause();
          break;
      }
      const uint64_t t1 = __rdtsc();
      seen = word.load(std::memory_order_acquire);
      lat[static_cast<size_t>(i)] = static_cast<double>(t1 - sent.load(std::memory_order_acquire)) * nsPerTick();
      ack.store(static_cast<uint32_t>(i + 1), std::memory_order_release);
    }
  });
  realtime(mmcss);
  Period period;
  for (int i = 0; i < iters; ++i) {
    period.wait();
    const uint64_t t0 = __rdtsc();
    sent.store(t0, std::memory_order_release);
    word.store(static_cast<uint32_t>(i + 1), std::memory_order_release);
    switch (m) {
      case Mech::Address: WakeByAddressSingle(&word); break;
      case Mech::Event: SetEvent(ev); break;
      case Mech::Semaphore: ReleaseSemaphore(sem, 1, nullptr); break;
      case Mech::Spin: break;
    }
    call.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick());
    while (ack.load(std::memory_order_acquire) != static_cast<uint32_t>(i + 1)) _mm_pause();
  }
  stop = true;
  worker.join();
  CloseHandle(ev);
  CloseHandle(sem);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
  const std::string base = std::string("wake/") + tag + (mmcss ? " mmcss " : " ") + mechName(m);
  lat.erase(lat.begin(), lat.begin() + std::min<size_t>(lat.size(), 20));  // warm-up
  row(base + ": latency", lat);
  row(base + ": signal call", call);
}

// ---- pause / spin -------------------------------------------------------------------------------------------------------

void pauses() {
  std::vector<double> v;
  for (int r = 0; r < 15; ++r) {
    const uint64_t t0 = __rdtsc();
    for (int i = 0; i < 100000; ++i) _mm_pause();
    v.push_back(static_cast<double>(__rdtsc() - t0) * nsPerTick() / 100000);
  }
  row("pause/one _mm_pause", v);
  std::printf("  a spin window of W us per block burns W / period of a core: 64 frames @ 48 kHz (1333 us): "
              "20 us = 1.5 %%, 50 us = 3.8 %%, 100 us = 7.5 %%; 1024 frames (21333 us): 20 us = 0.09 %%, 100 us = 0.47 %%\n");
}

// ---- forkjoin/ ----------------------------------------------------------------------------------------------------------

enum class WakeMode { All, Chain };

class Pool {
public:
  Pool(uint32_t threads, bool mmcss, double spinUs, WakeMode wm) : n_(threads), q_(1024), spin_(ticks(spinUs * 1000.0)), wm_(wm) {
    for (uint32_t i = 1; i < n_; ++i)
      th_.emplace_back([this, mmcss] {
        realtime(mmcss);
        started_.fetch_add(1);
        loop();
      });
    // Under a busy neighbour a new thread may wait seconds for its first quantum (before it raises its priority):
    // the rows measure running workers only.
    while (started_.load() != n_ - 1) Sleep(1);
  }
  ~Pool() {
    quit_.store(true);
    epoch_.fetch_add(1);
    WakeByAddressAll(&epoch_);
    for (auto& t : th_) t.join();
  }
  // One block: T independent tasks of `cost` ticks, run by the calling (audio) thread and the pool. Returns its ticks.
  uint64_t block(uint32_t tasks, uint64_t cost) {
    const uint64_t t0 = __rdtsc();
    cost_ = cost;
    remaining_.store(tasks, std::memory_order_relaxed);
    for (uint32_t i = 0; i < tasks; ++i) q_.push(i);
    epoch_.fetch_add(1);
    if (parked_.load() != 0) {
      const uint64_t w0 = __rdtsc();
      if (wm_ == WakeMode::All) WakeByAddressAll(&epoch_);
      else WakeByAddressSingle(&epoch_);  // each woken worker wakes the next one (Chain)
      wakeTicks_ += __rdtsc() - w0;
      ++wakes_;
    }
    work();
    while (remaining_.load(std::memory_order_acquire) != 0) _mm_pause();
    return __rdtsc() - t0;
  }
  // The workers' CPU since the last call, in TSC ticks (QueryThreadCycleTime: cycles of the core, ~ TSC on this CPU).
  uint64_t workerCycles() {
    uint64_t sum = 0;
    for (auto& t : th_) {
      ULONG64 c = 0;
      QueryThreadCycleTime(static_cast<HANDLE>(t.native_handle()), &c);
      sum += c;
    }
    const uint64_t d = sum - lastCycles_;
    lastCycles_ = sum;
    return d;
  }
  double wakeCallNs() const { return wakes_ ? static_cast<double>(wakeTicks_) * nsPerTick() / wakes_ : 0.0; }
  uint32_t workers() const { return n_ - 1; }

private:
  void work() {
    uint32_t t;
    while (q_.pop(t)) {
      spinFor(cost_);
      remaining_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }
  void loop() {
    uint32_t seen = epoch_.load();
    for (;;) {
      // Spin for the window, then park.
      const uint64_t t0 = __rdtsc();
      while (epoch_.load(std::memory_order_acquire) == seen && __rdtsc() - t0 < spin_) _mm_pause();
      bool slept = false;
      while (epoch_.load(std::memory_order_acquire) == seen) {
        parked_.fetch_add(1);
        if (epoch_.load(std::memory_order_acquire) == seen) {
          WaitOnAddress(&epoch_, &seen, sizeof seen, INFINITE);
          slept = true;
        }
        parked_.fetch_sub(1);
      }
      seen = epoch_.load(std::memory_order_acquire);
      if (quit_.load()) return;
      if (slept && wm_ == WakeMode::Chain && parked_.load() != 0) WakeByAddressSingle(&epoch_);
      work();
    }
  }
  const uint32_t n_;
  Mpmc q_;
  const uint64_t spin_;
  const WakeMode wm_;
  std::vector<std::thread> th_;
  alignas(64) std::atomic<uint32_t> epoch_{0};
  alignas(64) std::atomic<uint32_t> parked_{0};
  alignas(64) std::atomic<uint32_t> remaining_{0};
  uint64_t cost_ = 0;
  uint64_t wakeTicks_ = 0, wakes_ = 0, lastCycles_ = 0;
  std::atomic<bool> quit_{false};
  std::atomic<uint32_t> started_{0};
};

// One row: `perPeriod` blocks back to back every `periodUs` (0: no sleep at all, back to back), the pool's workers
// spinning `spinUs` before they park.
void fjRow(const char* tag, bool mmcss, uint32_t tasks, double taskNs, uint32_t threads, double periodUs, uint32_t perPeriod, double spinUs,
           WakeMode wm, int periods) {
  Pool pool(threads, mmcss, spinUs, wm);
  realtime(mmcss);
  Period period;
  std::vector<double> v;
  const uint64_t cost = ticks(taskNs);
  const uint64_t w0 = __rdtsc();
  (void)pool.workerCycles();
  for (int i = 0; i < periods; ++i) {
    if (periodUs > 0.0) period.wait(periodUs);
    uint64_t t = 0;
    for (uint32_t b = 0; b < perPeriod; ++b) t += pool.block(tasks, cost);
    if (i >= 10) v.push_back(static_cast<double>(t) * nsPerTick());
  }
  const double wall = static_cast<double>(__rdtsc() - w0);
  const double cpu = pool.workers() ? 100.0 * static_cast<double>(pool.workerCycles()) / wall / pool.workers() : 0.0;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
  const double ideal = perPeriod * std::ceil(static_cast<double>(tasks) / threads) * taskNs;
  char name[200];
  std::snprintf(name, sizeof name, "forkjoin/%s%s %ux%u x %.0f ns, %u thr, %s%s", tag, mmcss ? " mmcss" : "", perPeriod, tasks, taskNs, threads,
                periodUs == 0.0 ? "back to back" : periodUs < 2000.0 ? "64-frame period" : "1024-frame period",
                threads == 1 ? "" : spinUs >= 1e5 ? ", spin" : spinUs > 0.0 ? (wm == WakeMode::All ? ", spin 50us+park, wakeAll" : ", spin 50us+park, chain")
                                                                    : (wm == WakeMode::All ? ", park, wakeAll" : ", park, chain"));
  const bench::Stats s = bench::summarize(v);
  std::printf("BENCH %-86s med %8.0f p99 %8.0f ns; ideal %7.0f; over med %6.0f p99 %7.0f; wake call %5.0f ns; worker CPU %5.1f %%\n", name,
              s.medianNs, s.p99Ns, ideal, s.medianNs - ideal, s.p99Ns - ideal, pool.wakeCallNs(), cpu);
}

void forkjoin(const char* tag, bool mmcss, int iters) {
  // Per-task overhead, workers hot (no sleep between blocks).
  for (const uint32_t n : {1u, 2u, 4u, 7u}) fjRow(tag, mmcss, 100, 0.0, n, 0.0, 1, 1e6, WakeMode::All, iters * 4);
  for (const uint32_t n : {1u, 2u, 4u, 7u}) fjRow(tag, mmcss, 100, 2000.0, n, 0.0, 1, 1e6, WakeMode::All, iters * 2);
  // A 64-frame device: one block per 1.333 ms; workers park after the block (or spin 50 us first) and are woken.
  for (const uint32_t n : {2u, 4u, 7u})
    for (const WakeMode wm : {WakeMode::All, WakeMode::Chain}) fjRow(tag, mmcss, 100, 2000.0, n, 1333.0, 1, 0.0, wm, iters);
  for (const uint32_t n : {4u, 7u}) fjRow(tag, mmcss, 100, 2000.0, n, 1333.0, 1, 1e6, WakeMode::All, iters);  // spinning through the gap
  fjRow(tag, mmcss, 8, 2000.0, 4, 1333.0, 1, 0.0, WakeMode::All, iters);
  // The user's 1024-frame ASIO buffer: 16 engine blocks per callback, every 21.33 ms; spin 50 us between the
  // callback's blocks, park after its last.
  fjRow(tag, mmcss, 100, 2000.0, 1, 21333.0, 16, 0.0, WakeMode::All, iters / 8);
  for (const uint32_t n : {2u, 4u, 7u}) fjRow(tag, mmcss, 100, 2000.0, n, 21333.0, 16, 50.0, WakeMode::All, iters / 8);
  fjRow(tag, mmcss, 100, 2000.0, 7, 21333.0, 16, 0.0, WakeMode::All, iters / 8);
}

// ---- the busy neighbour -------------------------------------------------------------------------------------------------

int burn(int threads) {
  std::vector<std::thread> t;
  for (int i = 0; i < threads; ++i)
    t.emplace_back([i] {
      volatile double x = 1.0 + i;
      for (;;) x = std::sqrt(x * 1.0000001 + 0.5);
    });
  for (auto& th : t) th.join();
  return 0;
}

struct Neighbour {
  HANDLE job = nullptr;
  PROCESS_INFORMATION pi{};
  explicit Neighbour(int threads) {
    job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --burn " + std::to_wstring(threads);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
      std::fprintf(stderr, "cannot start the neighbour\n");
      std::exit(2);
    }
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    Sleep(500);
  }
  ~Neighbour() {
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(job);
  }
};

void all(const char* tag, int iters) {
  for (const bool mmcss : {false, true})
    for (const Mech m : {Mech::Address, Mech::Event, Mech::Semaphore, Mech::Spin}) wake(m, mmcss, iters, tag);
  for (const bool mmcss : {false, true}) forkjoin(tag, mmcss, iters);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  int iters = 2000;
  bool busy = false, busyOnly = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--burn" && i + 1 < argc) return burn(std::atoi(argv[++i]));
    if (a == "--iters" && i + 1 < argc) iters = std::max(50, std::atoi(argv[++i]));
    if (a == "--busy") busy = true;
    if (a == "--busy-only") busy = busyOnly = true;
  }
  std::printf("MT.0 dispatch: %s, %s build, %d logical processors, %zu physical cores; TSC %.3f GHz\n", bench::cpuBrand().c_str(),
              bench::presetName(), bench::cpuTopology().logicalProcessors, bench::cpuTopology().physicalCores.size(),
              bench::tscTicksPerNs());
  if (!busyOnly) {
    bench::SystemLoad load;
    prims();
    pauses();
    all("idle", iters);
    std::printf("  (system load during the idle rows: %.0f %%)\n", load.busyPercent());
  }
  if (busy) {
    Neighbour nb(bench::cpuTopology().logicalProcessors);
    bench::SystemLoad load;
    all("busy", iters);
    std::printf("  (system load during the busy rows: %.0f %%)\n", load.busyPercent());
  }
  return 0;
}
