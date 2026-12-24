#pragma once

// MT.1b / MT.5: whether a graph that passes the cost estimate (ProjectProgram, "Parallel units") runs on the worker
// pool, decided from measured wall times. Plain integers, no clock of its own (the program passes TSC ticks per frame,
// AF.0, so blocks of 64 and of 256 frames share one average; "ticks" below), so
// tests drive it with synthetic times (tests/engine/test_parallel.cpp).
//
// - Trial (MT.1b): the first kTrialBlocks on the pool are judged against the serial path's EWMA: not ≥ 10 % faster
//   → serial for the loss stretch (kLossBlocks, doubling per loss in a row up to kLossBlocksMax; ended early by a
//   serial path 50 % heavier than at the loss).
// - Fresh reference (MT.5, review M2): a trial is only judged against a serial measurement of the same graph that is
//   at most kSerialFreshBlocks old. Without one it does not pass by default: the graph goes serial for kSampleBlocks
//   to measure one, then trials again.
// - Re-trial (MT.5, review M2): every graph or topology change (retrial()) and every kRetrialEvery blocks on the pool
//   take a fresh serial sample, then a new trial: a project whose load shifted is judged again.
// - Overrun guard (MT.5, review H1): after the trial, a block on the pool whose wall time exceeds max(2 × the serial
//   EWMA, the block's real-time budget) is late (a worker preempted while it held a task the audio thread waited
//   for); kLateBlocks of them within kLateWindow blocks send the graph serial for the loss stretch, as a lost trial.
// - Load jump (MT.5, review M5): a serial block over the threshold and over twice the serial EWMA while the cost
//   gate is closed asks the program to re-measure the task costs at once and re-rank (judge() returns true), instead
//   of waiting up to kMeasureEvery + kRankEvery blocks.
// - Deadline load (PX.3, X1): on a device pool the cost gate also asks loaded(): on the serial path, the serial wall
//   time's EWMA at least `engage` ticks (ProjectConfig::parallelLoadPercent of the block's real-time period); once on
//   the pool, the graph's measured task costs at least `release` (parallelReleasePercent: hysteresis). A light project
//   never pays the pool's wake-ups for headroom it does not need; one whose serial block nears the deadline still goes
//   parallel, through the trial above.
// - Overload (2026-12-24, load()): the serial samples above are played, not simulated: 8 blocks of a graph that needs the pool
//   to meet its deadline are 8 late blocks at every graph change. On a device pool, while the graph's task costs sum to at least
//   kHeavyPercent of the period, a change or the period starts the trial on the pool at once and judges it by that sum (the
//   serial path's time to within the costs' cold caches); if the load has fallen below by the trial's end, a sample is safe and
//   is taken then. While the sum is over the whole period, neither a lost trial nor the overrun guard goes serial: the serial
//   path is certain to be late.

#include <algorithm>
#include <cstdint>

namespace pq::engine {

class ParallelGate {
public:
  static constexpr uint32_t kTrialBlocks = 16;
  static constexpr uint64_t kLossBlocks = 1024, kLossBlocksMax = 65536, kSerialFreshBlocks = 512;
  static constexpr uint32_t kSampleBlocks = 8;
  static constexpr uint64_t kRetrialEvery = 65536;  // ≈ 87 s of 64-frame blocks at 48 kHz
  static constexpr uint32_t kLateBlocks = 4;
  static constexpr uint64_t kLateWindow = 1024;
  static constexpr uint64_t kHeavyPercent = 70;  // of the period: from here no serial sample

  struct Stats {
    uint64_t trials = 0;    // trials judged
    uint64_t losses = 0;    // trials that were not faster (then serial)
    uint64_t late = 0;      // blocks on the pool over the overrun bound
    uint64_t backoffs = 0;  // the guard sent the graph serial
    uint64_t retrials = 0;  // fresh samples started (a graph change, the period, a trial without a reference)
  };

  void reset() noexcept { *this = ParallelGate{}; }  // RT-safe

  // RT-safe: whether the measured costs promise anything on the pool: the work outside the critical path pays for the dispatch, by
  // the ratio (critical path <= 60 % of the total) or, one unit dominating, by its amount (>= `least`, the threshold of a graph's
  // work). The trial decides from there.
  static bool worth(uint64_t total, uint64_t critical, uint64_t least) noexcept {
    return critical * 10 <= total * 6 || (total > critical && total - critical >= least);
  }

  // RT-safe, before decide(): the graph's task costs as last ranked and the block's real-time budget (ticks; 0: no deadline, an
  // offline pool: the overload rule is off).
  void load(uint64_t total, uint64_t budget) noexcept {
    total_ = total;
    budget_ = budget;
  }

  // RT-safe, before the graph of block `block` (a running count): whether it runs on the pool, given the cost gate's
  // verdict. A block that starts a run on the pool starts a trial.
  bool decide(uint64_t block, bool gateOpen) noexcept {
    if (block < serialUntil_ && serialWall_ != 0 && lossSerialWall_ != 0 &&
        serialWall_ > lossSerialWall_ + lossSerialWall_ / 2) {  // the serial path got 50 % heavier than at the loss
      serialUntil_ = 0;
      lossBlocks_ = kLossBlocks;
    }
    // PX.3: leaving the pool because the gate closed (the load fell under the release level): the serial EWMA is as
    // old as the run on the pool, so measure a fresh one before loaded() reads it (no flapping on a stale value).
    if (pool_ && !gateOpen) sample(block);
    const bool pool = gateOpen && block >= serialUntil_;
    if (pool && !pool_ && !estimated_) trialN_ = 0, trialSum_ = 0;  // (an estimated trial has begun: judgeAgain)
    pool_ = pool;
    return pool;
  }

  // RT-safe, after that block's graph: its wall time and real-time budget (ticks), whether the gate was open, the
  // threshold (ticks). True: re-measure the task costs and re-rank now (a load jump).
  bool judge(uint64_t block, uint64_t ticks, uint64_t budget, bool gateOpen, uint64_t minTicks) noexcept {
    if (!pool_) {
      const bool jump = !gateOpen && serialWall_ != 0 && ticks > minTicks && ticks > 2 * serialWall_;
      serialWall_ = serialWall_ == 0 ? ticks : serialWall_ - serialWall_ / 8 + ticks / 8;
      serialWallAt_ = block;
      return jump;
    }
    if (trialN_ < kTrialBlocks) {
      trialSum_ += ticks;
      if (++trialN_ < kTrialBlocks) return false;
      if (estimated_) {  // begun without a serial sample: against the costs ranked since
        estimated_ = false;
        if (!heavy()) {  // the change made it light enough to measure
          sample(block + 1);
          return false;
        }
        serialWall_ = total_;
        serialWallAt_ = block;
      }
      if (serialWall_ == 0 || block - serialWallAt_ > kSerialFreshBlocks) {  // nothing recent to judge by: measure
        sample(block + 1);
        return false;
      }
      ++stats_.trials;
      if (trialSum_ * 10 > serialWall_ * 9 * kTrialBlocks) {
        lose(block);
        ++stats_.losses;
      } else {
        lossBlocks_ = kLossBlocks;
        retrialAt_ = block + kRetrialEvery;
        lateN_ = 0;
      }
      return false;
    }
    if (ticks > std::max(2 * serialWall_, budget)) {
      ++stats_.late;
      if (block - lateFrom_ > kLateWindow) lateFrom_ = block, lateN_ = 0;
      if (++lateN_ >= kLateBlocks) {
        lose(block);
        ++stats_.backoffs;
        return false;
      }
    }
    if (block >= retrialAt_) judgeAgain(block + 1);
    return false;
  }

  // RT-safe, before decide() of block `block`: the graph or the topology changed (`topology`: a new topology also
  // forgets the losses in a row).
  void retrial(uint64_t block, bool topology) noexcept {
    judgeAgain(block);
    if (topology) lossBlocks_ = kLossBlocks;
  }

  // RT-safe (PX.3): whether the load asks for the pool, before decide(). Serial (the last decide()): the serial EWMA
  // against `engage`; on the pool (no serial measurement there): `poolTotal`, the graph's task costs measured on the
  // pool, against `release` (≤ engage). engage 0: always.
  bool loaded(uint64_t poolTotal, uint64_t engage, uint64_t release) const noexcept {
    if (engage == 0) return true;
    return pool_ ? poolTotal >= release : serialWall_ >= engage;
  }

  const Stats& stats() const noexcept { return stats_; }
  bool trialDone() const noexcept { return pool_ && trialN_ >= kTrialBlocks; }

private:
  bool heavy() const noexcept { return budget_ != 0 && total_ * 100 >= budget_ * kHeavyPercent; }
  // A new trial from block `from`: after a serial sample, or (heavy) at once.
  void judgeAgain(uint64_t from) noexcept {
    sample(from);
    if (!heavy()) return;
    serialUntil_ = from;
    serialWall_ = total_;  // (what loaded() reads when the last block was serial; the trial is judged by the sum at its end)
    serialWallAt_ = from;
    trialN_ = 0, trialSum_ = 0;
    retrialAt_ = ~uint64_t{0};
    estimated_ = true;
  }
  void sample(uint64_t from) noexcept {  // blocks from … from + kSampleBlocks − 1 serial with a fresh EWMA, then a trial
    serialWall_ = 0;
    lossSerialWall_ = 0;
    serialUntil_ = from + kSampleBlocks;
    trialN_ = kTrialBlocks;  // (no trial in progress until the next run on the pool)
    estimated_ = false;
    ++stats_.retrials;
  }
  void lose(uint64_t block) noexcept {
    if (budget_ != 0 && total_ > budget_) {  // serial would be late for certain: on the pool, judged again after the stretch
      retrialAt_ = block + lossBlocks_;
      lossBlocks_ = std::min(lossBlocks_ * 2, kLossBlocksMax);
      lateN_ = 0;
      return;
    }
    serialUntil_ = block + 1 + lossBlocks_;
    lossSerialWall_ = serialWall_;
    lossBlocks_ = std::min(lossBlocks_ * 2, kLossBlocksMax);
    lateN_ = 0;
  }

  bool pool_ = false;          // the last decide()
  uint64_t serialWall_ = 0;    // EWMA of the serial graph's wall time (ticks)
  uint64_t serialWallAt_ = 0;  // the block it was last updated
  uint64_t trialSum_ = 0;
  uint32_t trialN_ = 0;
  uint64_t serialUntil_ = 0;   // serial until the block count reaches this
  uint64_t lossBlocks_ = kLossBlocks;
  uint64_t lossSerialWall_ = 0;
  uint64_t retrialAt_ = ~uint64_t{0};
  uint64_t lateFrom_ = 0;
  uint32_t lateN_ = 0;
  uint64_t total_ = 0, budget_ = 0;  // load()
  bool estimated_ = false;           // the trial running began without a serial sample
  Stats stats_;
};

}  // namespace pq::engine
