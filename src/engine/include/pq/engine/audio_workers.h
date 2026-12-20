#pragma once

// MT.1 (docs/plans/MT.md; ARCHITECTURE "2. Threads" → "The audio task graph"): the audio worker pool and the block
// task scheduler. The work of one engine block is a DAG of tasks (TaskGraph: plain arrays, built OFF the audio thread
// and published with the topology like everything else). AudioWorkers::run executes one graph: the calling thread (the
// driver's audio callback, or the offline render loop) is worker 0 and works too; N − 1 pool threads help.
//
// ---- Scheduling -------------------------------------------------------------------------------------------------
// - Any thread runs any ready task; no task is bound to a thread. Ready tasks are taken critical-path-first: the
//   graph's `rankTask` order (TaskGraph::rank: longest remaining measured cost first), as bits of tagged 64-bit words
//   (32 ready bits + the block's 32-bit tag: a worker that is late for a block cannot take a task of the next one).
//   A completed task decrements its successors' counters (atomics); the one that reaches 0 sets the successor's bit.
// - The caller of run() never waits for a task that has not started: whenever one is ready it takes it itself. It
//   waits (spins) only while every unfinished task is running on another thread or depends on one that is. A parked,
//   preempted or stalled worker therefore never stalls a block for longer than the task it holds; a worker that never
//   wakes costs nothing but its share of the help (worst case: the caller runs everything, i.e. the serial speed).
// - MT.5 (review H1), the bound of that wait: a started task cannot be taken back (tasks write their unit's state in
//   place; running one twice is wrong), so the caller's wait on it lasts as long as the OS keeps its thread off a
//   core: the task's own time plus any preemption of the worker. Nothing here can cut that short. What bounds the
//   damage is the program's overrun guard (ProjectProgram, "Parallel units": a block whose graph took longer than
//   max(2 × the serial path's wall time, the block's real-time budget) counts as late, and kLateBlocks of them within
//   kLateWindow send the graph to the serial path for a back-off, as a lost trial does), plus the workers' priority:
//   time-critical (15, above every normal thread) and out of power throttling (EcoQoS), so only realtime-band (MMCSS)
//   threads of other processes can preempt one (Q316: measured with MMCSS neighbours in MT.5).
// - MT.5 (review M1): a pool thread leaves a block as soon as nothing is ready for it and only the graph's tail chain
//   is unfinished (TaskGraph::tail: at most one of those tasks can be ready at a time, and the caller stays to run
//   them), so helpers do not spin through the serial end of a block (groups → master → output).
// - Bit-identical output does not depend on this scheduler: tasks are deterministic and every buffer has one writer
//   per block (the integration contract, ARCHITECTURE "2. Threads"); only the order of independent tasks varies.
//
// ---- Threads and idle cost ------------------------------------------------------------------------------------
// - N − 1 threads made by create() (off the audio thread; nothing is allocated after it returns). Each runs under
//   an RtScope for its whole life (the allocation trap covers every task it runs), with FTZ / DAZ set, its own RtLog,
//   and (Config::realtime) THREAD_PRIORITY_TIME_CRITICAL (MT.0 §5, Q316: not MMCSS, which stalled a worker 2 ms beside
//   a busy process), and (SW.J8, pq/core/audio_stack.h) a stack created with kAudioThreadStackCommit committed and its
//   kAudioStackBytes pre-faulted before its first block (no stack page faults inside a task); offline pools run at normal priority (below normal, a helper preempted while it holds a task
//   stalls the render thread: seconds under a parallel build), above the background compiler's below-normal threads.
// - After a block a worker spins for at most Config::spinMicros (_mm_pause), and only while the caller's device
//   callback has more engine blocks to come (run()'s `more`) or the next run() is expected within that window (the
//   measured interval: offline renders call back to back); otherwise it parks at once on the block counter
//   (WaitOnAddress). A silent project with the workers parked costs no CPU.
// - The syscalls on the audio thread (the documented exception to CLAUDE.md rule 2): run() calls WakeByAddressSingle
//   at most kCallerWakes (2) times, only while a worker is parked and the block wants more threads; each woken worker
//   wakes up to kWakeFanout (2) more (a tree) until `want` threads take part. On the dispatch path, never inside a
//   per-sample loop; measured in docs/reviews/MT-measure.md §4 (2–4 µs per call) and bench/RESULTS.md (`mt/…`: MT.1b,
//   two wakes from the caller + the tree beat one + a chain by 10–20 % paced at 4–16 threads). Blocks below the
//   program's threshold never call run(). (MT.1b rejected a timed pre-wake: this machine's high-resolution waitable
//   timers fire 0.2–0.7 ms late, as long as a 64-frame period, so it degenerates into spinning across the gap.)
//
// ---- Tests --------------------------------------------------------------------------------------------------------
// Config::chaosSeed (the determinism oracle) makes every thread pick a RANDOM ready task instead of the best one and
// wait a random 0 … chaosMaxDelayMicros before running it; Config::stallWorker parks one worker inside its first task
// of every block for stallMicros (a preempted worker: the block must still complete).

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/core/rt_log.h"

namespace pq::engine {

// One block's task DAG. Task indices are a topological order (every edge goes from a lower to a higher index), so
// running the tasks in index order on one thread is a valid serial schedule (the program's serial path does exactly
// that). Built off the audio thread; immutable while a block runs except the rank arrays, which the audio thread
// rewrites between blocks (TaskGraph::rank).
struct TaskGraph {
  uint32_t numTasks = 0;
  std::vector<uint32_t> succBegin;  // numTasks + 1 offsets into succ
  std::vector<uint32_t> succ;       // successors (each list ascending, no duplicates)
  std::vector<uint32_t> pending;    // per task: its number of predecessors
  std::vector<uint32_t> rankTask;   // rank → task (critical path first); identity until rank() runs
  std::vector<uint32_t> taskRank;   // task → rank
  std::vector<uint64_t> path;       // scratch of rank(): the longest remaining cost from each task
  // MT.5: the length of the tail chain — the unique sink and its unique-predecessor chain upward (every other task is
  // an ancestor of the chain's head) — or 1 without a unique sink. While at most `tail` tasks are unfinished, every
  // one of them is in that chain, so at most one is ready at a time: helpers leave (run()).
  uint32_t tail = 1;

  // Non-RT. `edges` are (from, to) with from < to < n (others are ignored); duplicates are merged.
  static TaskGraph build(uint32_t n, std::vector<std::pair<uint32_t, uint32_t>> edges);
  // RT-safe (no allocation; the audio thread, between blocks): orders the tasks by their longest remaining path of
  // `cost` (per task, any unit) and returns {total cost, critical path cost}.
  std::pair<uint64_t, uint64_t> rank(std::span<const uint64_t> cost) noexcept;
};

struct TaskRunner {
  void (*fn)(void* user, uint32_t task, uint32_t worker) noexcept = nullptr;  // RT-safe
  void* user = nullptr;
};

class AudioWorkers {
public:
  // Tunable constants (MT.0 measures them; bench/RESULTS.md `mt/…` rows): how long a worker spins for an expected
  // block before it parks, and the most tasks one graph may have for this pool (more: the program runs it serially).
  static constexpr uint32_t kDefaultSpinMicros = 50;  // MT.0 §5
  static constexpr uint32_t kCallerWakes = 2;         // MT.1b: wake calls by the caller of run() per block, at most
  static constexpr uint32_t kWakeFanout = 2;          // MT.1b: wake calls by each woken worker, at most
  static constexpr uint32_t kAutoMaxThreads = 4;     // MT.0 §5: Auto = the audio thread + 3 workers at most
  static constexpr uint32_t kDefaultMaxTasks = 4096;
  // Cores kept for the UI and the compiler when the thread count is Auto.
  static constexpr uint32_t kReservedCores = 2;

  struct Config {
    uint32_t threads = 1;    // N: audio threads including the caller of run() (N − 1 pool threads); ≥ 1
    bool realtime = true;    // time-critical threads (the device); false: normal priority (offline renders)
    uint32_t spinMicros = kDefaultSpinMicros;
    uint32_t maxTasks = kDefaultMaxTasks;
    uint32_t logCapacity = 256;  // each worker's RtLog (power of two)
    // Tests: the determinism oracle and the stalled worker (see the file comment).
    uint64_t chaosSeed = 0;
    uint32_t chaosMaxDelayMicros = 0;
    uint32_t stallWorker = 0;  // 0: none; k ≥ 1: pool thread k
    uint32_t stallMicros = 0;
    // MT.5 (Q316): pool threads join MMCSS "Pro Audio" (AvSetMmThreadCharacteristics, priority high) instead of
    // THREAD_PRIORITY_TIME_CRITICAL (benches: pq_bench_mt --worker-mmcss). Off by default (Q316).
    bool mmcss = false;
  };
  struct Stats {
    uint64_t blocks = 0;        // run() calls
    uint64_t wakeCalls = 0;     // WakeByAddressSingle calls by the caller (≤ kCallerWakes per block)
    uint64_t helperTasks = 0;   // tasks run by pool threads (not the caller)
    uint64_t callerWaitTicks = 0;  // TSC ticks the caller spent waiting for running tasks
    uint64_t parks = 0;         // a pool thread went to sleep
  };

  // Non-RT. Starts threads − 1 threads (threads is clamped to [1, 64]). Errors: a thread could not start.
  static Result<std::unique_ptr<AudioWorkers>> create(const Config& config);
  // Non-RT. Stops and joins the threads (none may be inside run()).
  ~AudioWorkers();
  AudioWorkers(const AudioWorkers&) = delete;
  AudioWorkers& operator=(const AudioWorkers&) = delete;

  uint32_t threads() const noexcept { return threads_; }
  uint32_t maxTasks() const noexcept { return maxTasks_; }
  const Config& config() const noexcept { return cfg_; }

  // RT-safe. Runs every task of `g` exactly once, a task only after all its predecessors finished, on the calling
  // thread (worker 0) and the pool threads (workers 1 … N − 1), and returns once all have finished. One caller at a
  // time. A graph with more than maxTasks() tasks runs on the caller alone, in index order. `want`: the threads the
  // block can use (parked workers beyond it are not woken; spinning ones still help); `more`: the caller runs another
  // block right after this one (the same device callback), so the workers spin for it instead of parking.
  void run(const TaskGraph& g, TaskRunner runner, uint32_t want = 64, bool more = false) noexcept;

  // Any thread (approximate while blocks run).
  Stats stats() const noexcept;
  // Non-RT (benches): the CPU time the pool threads have used so far (their cycles at the TSC rate), in ns.
  uint64_t cpuNanos() const;
  // Worker `w`'s log (0: the caller of run(); its records come from run()). For an RtLogger (non-RT).
  RtLog& log(uint32_t w) noexcept { return *logs_[w]; }

  // Non-RT: cores of this machine (physical, logical), the Auto thread count (min(kAutoMaxThreads, physical −
  // kReservedCores), ≥ 1) and the most the Preferences offer (physical − 1).
  static uint32_t physicalCores();
  static uint32_t logicalCores();
  static uint32_t autoThreads();
  static uint32_t maxThreads();
  // A Preferences value (0 = Auto, else 1 … logicalCores()) as a thread count.
  static uint32_t resolveThreads(uint32_t setting);
  // MT.5, non-RT: `c` turned into the test builds' chaos pool (pq/core/parallel_test.h: its thread count, a fresh
  // chaos seed, its injected delay) when a test default is installed; true if it was. Callers apply it only to a
  // config with the ship defaults (no chaos seed of its own).
  static bool applyTestDefault(Config& c);

private:
  explicit AudioWorkers(const Config& config);
  void workerMain(uint32_t w) noexcept;
  // Takes and runs ready tasks of block `tag` until none is left for this thread. Returns at the block's end (the
  // caller) or as soon as no task is ready and this is a pool thread whose block is over.
  void work(uint32_t w, uint32_t tag, bool caller, uint64_t& rng) noexcept;
  static constexpr uint32_t kNone = 0xFFFFFFFFu, kStale = 0xFFFFFFFEu;
  uint32_t take(uint32_t tag, uint64_t* rng) noexcept;  // a rank, kNone (nothing ready now) or kStale (not its block)
  void complete(uint32_t task) noexcept;
  void chaosDelay(uint64_t& rng) const noexcept;

  Config cfg_;
  uint32_t threads_ = 1;
  uint32_t maxTasks_ = 0;
  // SW.J8: the pool threads (HANDLEs from _beginthreadex: a std::thread cannot commit its stack up front) and what
  // each was started with.
  struct Start {
    AudioWorkers* self = nullptr;
    uint32_t w = 0;
  };
  std::vector<void*> pool_;
  std::unique_ptr<Start[]> starts_;
  static unsigned __stdcall threadStart(void* start);
  std::vector<std::unique_ptr<RtLog>> logs_;
  uint64_t ticksPerMicro_ = 1;
  // Block state (written by the caller of run() before it publishes the block's tag; read by the workers after).
  const TaskGraph* graph_ = nullptr;
  TaskRunner runner_;
  std::atomic<uint32_t> words_{0};  // (a late worker may read the next block's value: atomic, relaxed)
  std::atomic<uint32_t> tail_{1};   // the graph's TaskGraph::tail (likewise; leaving early is always safe)
  std::unique_ptr<std::atomic<uint64_t>[]> ready_;    // maxTasks / 32 words: tag << 32 | ready bits (by rank)
  std::unique_ptr<std::atomic<uint32_t>[]> pending_;  // per task
  alignas(64) std::atomic<uint32_t> remaining_{0};    // tasks of the block not finished yet
  alignas(64) std::atomic<uint64_t> blockSeq_{0};     // the block's tag (low 32 bits) — the wake address
  alignas(64) std::atomic<uint32_t> parked_{0};       // pool threads asleep on blockSeq_
  std::atomic<uint64_t> nextBlockAt_{0};              // TSC of the expected next run() (0: unknown)
  std::atomic<bool> stop_{false};
  std::atomic<bool> more_{false};                     // the last block's `more`
  std::atomic<int32_t> wakeLeft_{0};                  // wakes left in the block's wake tree
  uint64_t firstAt_ = 0;                              // caller: when the current callback's first run() came
  uint64_t interval_ = 0;                             // caller: EWMA of the interval between callbacks (ticks)
  bool lastMore_ = false;                             // caller: the last run()'s `more`
  uint64_t callerRng_ = 0;
  // Stats (relaxed).
  std::atomic<uint64_t> blocks_{0}, wakeCalls_{0}, helperTasks_{0}, callerWait_{0}, parks_{0};
};

}  // namespace pq::engine
