// MT.1: the audio worker pool and the block task scheduler (pq/engine/audio_workers.h describes the protocol).
#include "pq/engine/audio_workers.h"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <string>

#include <immintrin.h>
#include <process.h>

#include <windows.h>
#include <avrt.h>

#include "pq/core/audio_stack.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/parallel_test.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/callback_stats.h"


namespace pq::engine {

// ---- TaskGraph ------------------------------------------------------------------------------------------------------

TaskGraph TaskGraph::build(uint32_t n, std::vector<std::pair<uint32_t, uint32_t>> edges) {
  std::erase_if(edges, [n](const auto& e) { return e.first >= e.second || e.second >= n; });
  std::sort(edges.begin(), edges.end());
  edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  TaskGraph g;
  g.numTasks = n;
  g.succBegin.assign(static_cast<size_t>(n) + 1, 0);
  g.pending.assign(n, 0);
  for (const auto& [from, to] : edges) {
    ++g.succBegin[from + 1];
    ++g.pending[to];
  }
  for (uint32_t t = 0; t < n; ++t) g.succBegin[t + 1] += g.succBegin[t];
  g.succ.reserve(edges.size());
  for (const auto& e : edges) g.succ.push_back(e.second);  // sorted by (from, to): each list ascending
  g.rankTask.resize(n);
  g.taskRank.resize(n);
  for (uint32_t t = 0; t < n; ++t) g.rankTask[t] = g.taskRank[t] = t;
  g.path.assign(n, 0);
  // MT.5: the tail chain (TaskGraph::tail): from the unique sink up while the head has exactly one predecessor.
  uint32_t sinks = 0, sink = 0;
  for (uint32_t t = 0; t < n; ++t)
    if (g.succBegin[t + 1] == g.succBegin[t]) ++sinks, sink = t;
  g.tail = 1;
  if (sinks == 1)
    for (uint32_t h = sink; g.pending[h] == 1; ++g.tail) {
      uint32_t p = 0;
      while (!std::binary_search(g.succ.begin() + g.succBegin[p], g.succ.begin() + g.succBegin[p + 1], h)) ++p;
      h = p;
    }
  return g;
}

std::pair<uint64_t, uint64_t> TaskGraph::rank(std::span<const uint64_t> cost) noexcept {  // RT-safe
  uint64_t total = 0, critical = 0;
  for (uint32_t t = numTasks; t-- > 0;) {
    uint64_t after = 0;
    for (uint32_t k = succBegin[t]; k < succBegin[t + 1]; ++k) after = std::max(after, path[succ[k]]);
    const uint64_t c = t < cost.size() ? cost[t] : 0;
    path[t] = c + after;
    total += c;
    critical = std::max(critical, path[t]);
  }
  for (uint32_t t = 0; t < numTasks; ++t) rankTask[t] = t;
  const uint64_t* p = path.data();
  std::sort(rankTask.begin(), rankTask.end(), [p](uint32_t a, uint32_t b) { return p[a] != p[b] ? p[a] > p[b] : a < b; });
  for (uint32_t r = 0; r < numTasks; ++r) taskRank[rankTask[r]] = r;
  return {total, critical};
}

// ---- Cores --------------------------------------------------------------------------------------------------------

uint32_t AudioWorkers::logicalCores() { return std::max(1u, std::thread::hardware_concurrency()); }

uint32_t AudioWorkers::physicalCores() {
  DWORD len = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
  if (len == 0) return logicalCores();
  std::vector<uint8_t> buf(len);
  auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, info, &len)) return logicalCores();
  uint32_t cores = 0;
  for (DWORD off = 0; off < len;) {
    const auto* e = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + off);
    if (e->Relationship == RelationProcessorCore) ++cores;
    off += e->Size;
  }
  return std::max(1u, cores);
}

uint32_t AudioWorkers::autoThreads() {  // MT.0 §5: min(4, physical − 2)
  const uint32_t p = physicalCores();
  return std::min(kAutoMaxThreads, p > kReservedCores ? p - kReservedCores : 1u);
}

uint32_t AudioWorkers::maxThreads() { return std::max(1u, physicalCores() - 1); }

uint32_t AudioWorkers::resolveThreads(uint32_t setting) {
  return setting == 0 ? autoThreads() : std::clamp(setting, 1u, logicalCores());
}

bool AudioWorkers::applyTestDefault(Config& c) {  // MT.5 (pq/core/parallel_test.h)
  const ParallelTestDefault* d = parallelTestDefault();
  if (d == nullptr) return false;
  c.threads = std::max(d->threads, 1u);
  c.chaosSeed = nextParallelTestSeed();
  c.chaosMaxDelayMicros = d->chaosMaxDelayMicros;
  return true;
}

// ---- The pool -----------------------------------------------------------------------------------------------------

AudioWorkers::AudioWorkers(const Config& config) : cfg_(config) {
  threads_ = std::clamp(config.threads, 1u, 64u);
  maxTasks_ = std::max(32u, (config.maxTasks + 31u) & ~31u);
  ready_ = std::make_unique<std::atomic<uint64_t>[]>(maxTasks_ / 32);
  pending_ = std::make_unique<std::atomic<uint32_t>[]>(maxTasks_);
  for (uint32_t w = 0; w < maxTasks_ / 32; ++w) ready_[w].store(0, std::memory_order_relaxed);
  const uint32_t logCap = std::bit_ceil(std::max(config.logCapacity, 16u));
  for (uint32_t w = 0; w < threads_; ++w) logs_.push_back(std::make_unique<RtLog>(logCap));
  ticksPerMicro_ = std::max<uint64_t>(1, static_cast<uint64_t>(tscFrequencyHz() * 1e-6));
  callerRng_ = config.chaosSeed * 0x9E3779B97F4A7C15ull + 1;
}

Result<std::unique_ptr<AudioWorkers>> AudioWorkers::create(const Config& config) {
  std::unique_ptr<AudioWorkers> p(new AudioWorkers(config));
  p->starts_ = std::make_unique<Start[]>(p->threads_);
  p->pool_.reserve(p->threads_);
  for (uint32_t w = 1; w < p->threads_; ++w) {
    p->starts_[w] = {p.get(), w};
    // SW.J8: the stack's commit up front (dwStackSize without STACK_SIZE_PARAM_IS_A_RESERVATION is the commit; the
    // reserve is the executable's default or more); workerMain then makes it resident (prefaultStack).
    const uintptr_t h = _beginthreadex(nullptr, static_cast<unsigned>(kAudioThreadStackCommit), &AudioWorkers::threadStart,
                                       &p->starts_[w], 0, nullptr);
    if (h == 0) return Error{ErrorCode::Unknown, "audio workers: a thread did not start (error " + std::to_string(errno) + ")", {}};
    p->pool_.push_back(reinterpret_cast<void*>(h));
  }
  return p;
}

unsigned __stdcall AudioWorkers::threadStart(void* start) {
  const Start& s = *static_cast<const Start*>(start);
  s.self->workerMain(s.w);
  return 0;
}

AudioWorkers::~AudioWorkers() {
  stop_.store(true, std::memory_order_seq_cst);
  blockSeq_.fetch_add(1, std::memory_order_seq_cst);
  WakeByAddressAll(&blockSeq_);
  for (void* t : pool_) {
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
  }
}

AudioWorkers::Stats AudioWorkers::stats() const noexcept {
  Stats s;
  s.blocks = blocks_.load(std::memory_order_relaxed);
  s.wakeCalls = wakeCalls_.load(std::memory_order_relaxed);
  s.helperTasks = helperTasks_.load(std::memory_order_relaxed);
  s.callerWaitTicks = callerWait_.load(std::memory_order_relaxed);
  s.parks = parks_.load(std::memory_order_relaxed);
  return s;
}

uint64_t AudioWorkers::cpuNanos() const {  // non-RT: QueryThreadCycleTime (exact, unlike the 15.6 ms thread times)
  uint64_t cycles = 0;
  for (void* t : pool_) {
    ULONG64 c = 0;
    if (QueryThreadCycleTime(t, &c)) cycles += c;
  }
  return static_cast<uint64_t>(static_cast<double>(cycles) * 1e9 / tscFrequencyHz());
}

namespace {
uint64_t nextRandom(uint64_t& s) noexcept {  // RT-safe (xorshift64*)
  s ^= s >> 12;
  s ^= s << 25;
  s ^= s >> 27;
  return s * 0x2545F4914F6CDD1Dull;
}
}  // namespace

void AudioWorkers::chaosDelay(uint64_t& rng) const noexcept {  // RT-safe (tests)
  if (cfg_.chaosMaxDelayMicros == 0) return;
  const uint64_t until = readTsc() + nextRandom(rng) % (static_cast<uint64_t>(cfg_.chaosMaxDelayMicros) * ticksPerMicro_ + 1);
  while (readTsc() < until) _mm_pause();
}

uint32_t AudioWorkers::take(uint32_t tag, uint64_t* rng) noexcept {  // RT-safe
  const uint32_t words = words_.load(std::memory_order_relaxed);
  const uint32_t start = rng != nullptr && words > 1 ? static_cast<uint32_t>(nextRandom(*rng) % words) : 0u;
  for (uint32_t i = 0; i < words; ++i) {
    const uint32_t w = start + i < words ? start + i : start + i - words;
    uint64_t v = ready_[w].load(std::memory_order_acquire);
    for (;;) {
      if (static_cast<uint32_t>(v >> 32) != tag) return kStale;
      auto bits = static_cast<uint32_t>(v);
      if (bits == 0) break;
      uint32_t bit = static_cast<uint32_t>(std::countr_zero(bits));  // the highest-priority ready task
      if (rng != nullptr) {  // the oracle: any ready task
        const auto skip = static_cast<uint32_t>(nextRandom(*rng) % static_cast<uint32_t>(std::popcount(bits)));
        for (uint32_t k = 0; k < skip; ++k) bits &= bits - 1;
        bit = static_cast<uint32_t>(std::countr_zero(bits));
      }
      if (ready_[w].compare_exchange_weak(v, v & ~(uint64_t{1} << bit), std::memory_order_acq_rel, std::memory_order_acquire))
        return w * 32 + bit;
    }
  }
  return kNone;
}

void AudioWorkers::complete(uint32_t task) noexcept {  // RT-safe
  const TaskGraph& g = *graph_;
  for (uint32_t k = g.succBegin[task]; k < g.succBegin[task + 1]; ++k) {
    const uint32_t s = g.succ[k];
    if (pending_[s].fetch_sub(1, std::memory_order_acq_rel) == 1) {
      const uint32_t r = g.taskRank[s];
      ready_[r >> 5].fetch_or(uint64_t{1} << (r & 31), std::memory_order_release);
    }
  }
  remaining_.fetch_sub(1, std::memory_order_acq_rel);  // the task's last access to the block
}

void AudioWorkers::work(uint32_t w, uint32_t tag, bool caller, uint64_t& rng) noexcept {  // RT-safe
  const bool chaos = cfg_.chaosSeed != 0;
  bool stalled = false;
  uint64_t ran = 0, waitFrom = 0, waited = 0;
  for (;;) {
    const uint32_t r = take(tag, chaos ? &rng : nullptr);
    if (r == kStale) break;
    if (r == kNone) {
      const uint32_t left = remaining_.load(std::memory_order_acquire);
      if (left == 0) break;
      if (!caller) {
        if (static_cast<uint32_t>(blockSeq_.load(std::memory_order_relaxed)) != tag) break;
        // MT.5 (review M1): only the tail chain is unfinished; nothing more can become ready for a second thread (the
        // caller runs the rest). Leaving early is always safe: the caller alone completes any block.
        if (left <= tail_.load(std::memory_order_relaxed)) break;
      }
      if (caller && waitFrom == 0) waitFrom = readTsc();
      _mm_pause();
      continue;
    }
    if (waitFrom != 0) {
      waited += readTsc() - waitFrom;
      waitFrom = 0;
    }
    // A successful take proves the block `tag` is still running: graph_ and runner_ are its own.
    const uint32_t t = graph_->rankTask[r];
    if (chaos) chaosDelay(rng);
    if (!caller && !stalled && cfg_.stallWorker == w && cfg_.stallMicros != 0) {  // tests: a preempted worker
      stalled = true;
      RtTrapSuspend preempted;  // SW.B4: the simulated preemption is the test's, not the task's
      Sleep(std::max(1u, cfg_.stallMicros / 1000));
    }
    runner_.fn(runner_.user, t, w);
    complete(t);
    ++ran;
  }
  if (waitFrom != 0) waited += readTsc() - waitFrom;
  if (caller) {
    if (waited != 0) callerWait_.fetch_add(waited, std::memory_order_relaxed);
  } else if (ran != 0) {
    helperTasks_.fetch_add(ran, std::memory_order_relaxed);
  }
}

void AudioWorkers::run(const TaskGraph& g, TaskRunner runner, uint32_t want, bool more) noexcept {  // RT-safe
  const uint32_t n = g.numTasks;
  if (n == 0) return;
  // MT.5 (review L2): the expected start of the next callback, from the interval between callbacks' first blocks (the
  // gaps inside a multi-block callback are not averaged in: within one, `more` keeps the workers spinning anyway).
  if (!lastMore_) {
    const uint64_t now = readTsc();
    if (firstAt_ != 0) {
      const uint64_t d = now - firstAt_;
      interval_ = interval_ == 0 ? d : interval_ - interval_ / 8 + d / 8;
    }
    firstAt_ = now;
  }
  lastMore_ = more;
  if (!more && interval_ != 0) nextBlockAt_.store(firstAt_ + interval_, std::memory_order_relaxed);
  blocks_.fetch_add(1, std::memory_order_relaxed);
  if (n > maxTasks_ || threads_ == 1) {  // the caller alone, in index order (a topological order)
    for (uint32_t t = 0; t < n; ++t) runner.fn(runner.user, t, 0);
    return;
  }
  const uint64_t seq = blockSeq_.load(std::memory_order_relaxed) + 1;
  const auto tag = static_cast<uint32_t>(seq);
  for (uint32_t t = 0; t < n; ++t) pending_[t].store(g.pending[t], std::memory_order_relaxed);
  const uint32_t words = (n + 31) / 32;
  for (uint32_t w = 0; w < words; ++w) {
    uint32_t bits = 0;
    for (uint32_t k = 0; k < 32 && w * 32 + k < n; ++k)
      if (g.pending[g.rankTask[w * 32 + k]] == 0) bits |= 1u << k;
    ready_[w].store(uint64_t{tag} << 32 | bits, std::memory_order_relaxed);
  }
  remaining_.store(n, std::memory_order_relaxed);
  graph_ = &g;
  runner_ = runner;
  words_.store(words, std::memory_order_relaxed);
  tail_.store(g.tail, std::memory_order_relaxed);
  more_.store(more, std::memory_order_relaxed);
  // MT.0 §5 / MT.1b: wake only the workers the block can use, up to kCallerWakes from here, the rest in a tree (each
  // woken worker wakes up to kWakeFanout more): the wake latency (≈ 40 µs per hop on an idle machine) is paid
  // log-deep, not once per worker.
  wakeLeft_.store(static_cast<int32_t>(std::min(std::max(want, 1u), threads_) - 1), std::memory_order_relaxed);
  blockSeq_.store(seq, std::memory_order_seq_cst);  // publishes the block (release) — and the Dekker half of the wake
  for (uint32_t i = 0; i < kCallerWakes; ++i) {
    if (parked_.load(std::memory_order_seq_cst) == 0 || wakeLeft_.fetch_sub(1, std::memory_order_relaxed) <= 0) break;
    WakeByAddressSingle(&blockSeq_);  // the syscall exception (the file comment)
    wakeCalls_.fetch_add(1, std::memory_order_relaxed);
  }
  work(0, tag, true, callerRng_);
}

void AudioWorkers::workerMain(uint32_t w) noexcept {
  wchar_t name[48];
  swprintf_s(name, L"pqdaw audio worker %u", w);
  SetThreadDescription(GetCurrentThread(), name);
  // MT.0 §5 / Q316: time-critical, not MMCSS (MT.0: MMCSS stalled a worker 2 ms beside a busy process; MT.1b, an
  // MMCSS audio thread as in the app: MMCSS workers no faster idle or busy, p99 slightly worse). Offline
  // renders: normal priority, as the render thread (below normal, a helper preempted by any normal thread while it
  // holds a task stalls the render: measured, seconds under a parallel build); still above the compiler.
  HANDLE mmcss = nullptr;
  if (cfg_.realtime && cfg_.mmcss) {  // MT.5 option (Q316)
    DWORD index = 0;
    mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &index);
    if (mmcss != nullptr) AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_HIGH);
    else logs_[w]->log(1, "audio worker {}: no MMCSS (error {})", w, static_cast<uint32_t>(GetLastError()));
  }
  if (cfg_.realtime && mmcss == nullptr && !SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))
    logs_[w]->log(1, "audio worker {}: no time-critical priority (error {})", w, static_cast<uint32_t>(GetLastError()));
  // MT.5 (review H1 d): never power-throttled (EcoQoS would run a worker of a background / occluded window's process
  // on an efficiency schedule while it holds a task the audio thread waits for). Once per thread; harmless offline.
  THREAD_POWER_THROTTLING_STATE throttling{};
  throttling.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
  throttling.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
  throttling.StateMask = 0;
  if (!SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &throttling, sizeof throttling))
    logs_[w]->log(1, "audio worker {}: power throttling not opted out (error {})", w, static_cast<uint32_t>(GetLastError()));
  prefaultStack(kAudioStackBytes);  // SW.J8: resident before the first task (pq/core/audio_stack.h)
  {
    DenormalGuard denormals;
    RtScope rt;  // everything a task does here is realtime: the allocation trap watches it
    uint64_t rng = (cfg_.chaosSeed + w) * 0x9E3779B97F4A7C15ull + 1;
    uint64_t seen = blockSeq_.load(std::memory_order_acquire);
    const uint64_t spinTicks = static_cast<uint64_t>(cfg_.spinMicros) * ticksPerMicro_;
    uint64_t idleFrom = 0;
    bool woke = false;
    for (;;) {
      const uint64_t s = blockSeq_.load(std::memory_order_acquire);
      if (stop_.load(std::memory_order_relaxed)) break;
      if (s != seen) {
        seen = s;
        if (woke)  // the wake tree: up to kWakeFanout more workers
          for (uint32_t i = 0; i < kWakeFanout; ++i) {
            if (parked_.load(std::memory_order_relaxed) == 0 || wakeLeft_.fetch_sub(1, std::memory_order_relaxed) <= 0) break;
            WakeByAddressSingle(&blockSeq_);
          }
        woke = false;
        work(w, static_cast<uint32_t>(s), false, rng);
        idleFrom = readTsc();
        continue;
      }
      // Idle. Spin (≤ spinMicros) only while the audio thread's callback has more engine blocks to come, or the next
      // block is expected within the window (back-to-back offline blocks); else park at once.
      const uint64_t next = nextBlockAt_.load(std::memory_order_relaxed);
      const uint64_t now = readTsc();
      const bool soon = more_.load(std::memory_order_relaxed) ? now - idleFrom <= spinTicks
                                                               : next != 0 && now + spinTicks >= next && now <= next + spinTicks;
      if (spinTicks != 0 && soon) {
        _mm_pause();
        continue;
      }
      parked_.fetch_add(1, std::memory_order_seq_cst);
      parks_.fetch_add(1, std::memory_order_relaxed);
      if (blockSeq_.load(std::memory_order_seq_cst) == seen && !stop_.load(std::memory_order_seq_cst)) {
        RtTrapSuspend parked;  // SW.B4: parking between blocks is this loop's design, not a task's wait
        WaitOnAddress(&blockSeq_, &seen, sizeof(seen), INFINITE);
      }
      parked_.fetch_sub(1, std::memory_order_seq_cst);
      // MT.5 (review L1): a parked thread that finds a new block fans the wake out, whether a wake call woke it, it
      // never slept (the block came between parked_++ and WaitOnAddress: a wake call may have been spent on it), or
      // it returned spuriously (then the block has not changed: no fan-out, it parks again).
      woke = blockSeq_.load(std::memory_order_acquire) != seen;
    }
  }
  if (mmcss != nullptr) AvRevertMmThreadCharacteristics(mmcss);
}

}  // namespace pq::engine
