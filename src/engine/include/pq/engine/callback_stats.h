#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

#include <intrin.h>

#include "pq/core/cache_line.h"

namespace pq::engine {

// Timestamp counter read on the audio thread: one `rdtsc` instruction, never a syscall. (QueryPerformanceCounter
// is a user-mode TSC read on invariant-TSC machines too, but that is an OS implementation detail; rdtsc is
// guaranteed.) Ticks are converted to time off the audio thread with tscFrequencyHz().
inline uint64_t readTsc() noexcept { return __rdtsc(); }  // RT-safe

// TSC ticks per second, calibrated once against QueryPerformanceCounter over ~20 ms on first call (blocks the
// caller for that long: call it off the audio thread, e.g. when opening a stream). Thread-safe: a caller during the
// calibration waits for it. Never reached from the audio thread (every reader sets up a stream, a pool or a report).
double tscFrequencyHz();

// PX.2: starts the calibration on a background thread now (main() of the app), so the first real reader (AudioOutput's
// constructor on the UI thread, ≈ 200 ms later) finds it done instead of sleeping ≈ 31 ms on the critical path.
void startTscCalibration();

// True if the CPU reports an invariant TSC (CPUID 0x80000007 EDX bit 8): constant rate across P-/C-states and
// synchronised across cores, so audio-thread timestamps are comparable even if the thread migrates.
bool tscIsInvariant();

// Per-stream callback statistics. One writer (the audio thread, via record()), any number of readers
// (snapshot()). Each counter is a relaxed atomic written with load+store, not a locked read-modify-write,
// because there is a single writer; a snapshot may mix values from adjacent callbacks, never torn values.
class CallbackStats {
public:
  // A callback that can be heard as a dropout, with its time: it took longer than a period, came more than kLateGapPeriods
  // after the one before it, or the backend flagged an output underflow.
  struct Late {
    double secondsAgo = 0;   // its start, before the snapshot
    double durationUs = 0;   // inside it
    double gapUs = 0;        // from the start of the callback before it to its own (0: the stream's first)
    bool underflow = false;  // the backend's flag
  };
  static constexpr uint32_t kLateKept = 16;
  static constexpr double kLateGapPeriods = 2.5;  // (a driver that hands out two buffers at a time has gaps of 2)

  struct Snapshot {
    uint64_t callbacks = 0;
    uint64_t frames = 0;
    uint64_t inputOverflows = 0;    // callbacks the backend flagged with an input overflow
    uint64_t outputUnderflows = 0;  // callbacks the backend flagged with an output underflow
    uint64_t deadlineMisses = 0;    // callbacks whose own duration exceeded one buffer period
    double periodUs = 0;            // buffer period = bufferFrames / sampleRate
    double meanDurationUs = 0;      // time spent inside the callback (the engine's work + adapter)
    double maxDurationUs = 0;
    double maxIntervalUs = 0;       // longest gap between the starts of consecutive callbacks
    double activeSeconds = 0;       // from the start of the first callback to the start of the last one
    bool timingReliable = false;    // false if the TSC is not invariant
    // Device wake-ups, recorded by backends that wait on a device clock (WASAPI) or get one per buffer switch
    // (ASIO: lateness against the driver's sample position, M0 review L2); zero for the others (RtAudio, NullDevice).
    // For WASAPI, outputUnderflows above then counts underrun episodes found by UnderrunTracker.
    uint64_t wakes = 0;
    uint64_t waitTimeouts = 0;      // device event waits that timed out
    int64_t maxLatenessFrames = 0;  // worst wake-up lateness vs the device schedule (UnderrunTracker)
    double maxLatenessUs = 0;
    int64_t minQueueFrames = -1;    // frames written ahead of the device clock position at a wake (-1: unknown)
    int64_t maxQueueFrames = -1;
    double meanQueueFrames = -1;    // mean of the above: the output latency measured on the device clock
    uint64_t restarts = 0;          // stream restarts to recover from an underrun (WASAPI exclusive)
    // T6.7b: a backend whose input and output run on separate clocks (WASAPI capture + render) measures the round trip:
    // frames from a sound reaching the input to the output frame the callback sees it next to (−1: not measured).
    int64_t roundTripFrames = -1;
    uint64_t inputDrops = 0;        // T6.7b: input frames dropped (a capture FIFO over its bound) or replaced by silence
    uint64_t lateCallbacks = 0;     // all of them since the stream opened; `late` holds the newest numLate, oldest first
    uint32_t numLate = 0;
    std::array<Late, kLateKept> late{};
    uint64_t xruns() const noexcept { return inputOverflows + outputUnderflows; }
  };

  // Off the audio thread, before the stream starts. Zeroes every counter and sets the deadline used for
  // deadlineMisses. Calibrates the TSC on first use (~20 ms).
  void reset(uint32_t bufferFrames, uint32_t sampleRate);

  // Records one callback that started at startTsc and ended at endTsc. RT-safe.
  void record(uint64_t startTsc, uint64_t endTsc, uint32_t frames, bool inputOverflow,
              bool outputUnderflow) noexcept {  // RT-safe
    const uint64_t prevStart = lastStartAtomic_.load(std::memory_order_relaxed);
    if (prevStart == 0) firstStartAtomic_.store(startTsc, std::memory_order_relaxed);
    lastStartAtomic_.store(startTsc, std::memory_order_relaxed);
    bump(callbacks_);
    frames_.store(frames_.load(std::memory_order_relaxed) + frames, std::memory_order_relaxed);
    if (inputOverflow) bump(inputOverflows_);
    if (outputUnderflow) bump(outputUnderflows_);
    const uint64_t dur = endTsc - startTsc;
    totalTicks_.store(totalTicks_.load(std::memory_order_relaxed) + dur, std::memory_order_relaxed);
    if (dur > maxTicks_.load(std::memory_order_relaxed)) maxTicks_.store(dur, std::memory_order_relaxed);
    if (dur > periodTicks_) bump(deadlineMisses_);
    uint64_t gap = 0;
    if (prevStart != 0) {
      gap = startTsc - prevStart;
      if (gap > maxGapTicks_.load(std::memory_order_relaxed)) maxGapTicks_.store(gap, std::memory_order_relaxed);
    }
    if (dur > periodTicks_ || gap > lateGapTicks_ || outputUnderflow) [[unlikely]] recordLate(startTsc, dur, gap, outputUnderflow);
  }

  // One device wake-up (before its write): lateness from UnderrunTracker, queue = frames written minus the
  // device clock position (-1 if unknown). RT-safe.
  void recordWake(int64_t latenessFrames, int64_t queueFrames, bool timedOut) noexcept {  // RT-safe
    bump(wakes_);
    if (timedOut) bump(waitTimeouts_);
    if (latenessFrames > maxLateness_.load(std::memory_order_relaxed))
      maxLateness_.store(latenessFrames, std::memory_order_relaxed);
    if (queueFrames >= 0) {
      const int64_t mn = minQueue_.load(std::memory_order_relaxed);
      if (mn < 0 || queueFrames < mn) minQueue_.store(queueFrames, std::memory_order_relaxed);
      if (queueFrames > maxQueue_.load(std::memory_order_relaxed)) maxQueue_.store(queueFrames, std::memory_order_relaxed);
      queueSum_.store(queueSum_.load(std::memory_order_relaxed) + queueFrames, std::memory_order_relaxed);
      bump(queueCount_);
    }
  }

  void recordRestart() noexcept { bump(restarts_); }  // RT-safe
  // T6.7b: the measured round trip (−1: unknown) and dropped input frames. RT-safe.
  void setRoundTrip(int64_t frames) noexcept { roundTrip_.store(frames, std::memory_order_relaxed); }
  int64_t roundTripNow() const noexcept { return roundTrip_.load(std::memory_order_relaxed); }  // RT-safe, any thread
  void setInputDrops(uint64_t frames) noexcept { inputDrops_.store(frames, std::memory_order_relaxed); }
  // Input overflows + output underflows so far, without a snapshot (AU.stream: the output's cold-start pre-roll
  // reads it on the audio thread). RT-safe, any thread.
  uint64_t xrunsNow() const noexcept {  // RT-safe
    return inputOverflows_.load(std::memory_order_relaxed) + outputUnderflows_.load(std::memory_order_relaxed);
  }

  // Any thread. Converts ticks to microseconds; the times of `late` count back from this call.
  Snapshot snapshot() const;

private:
  // The ring of late callbacks: twice what a snapshot takes, so its entries are not overwritten while it copies them (it checks).
  static constexpr uint32_t kLateRing = 2 * kLateKept;
  struct LateEntry {
    std::atomic<uint64_t> start{0}, duration{0}, gap{0}, underflow{0};
  };
  void recordLate(uint64_t start, uint64_t duration, uint64_t gap, bool underflow) noexcept;  // RT-safe

  static void bump(std::atomic<uint64_t>& a) noexcept {
    a.store(a.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }

  // Writer-only state.
  uint64_t periodTicks_ = ~0ull;
  uint64_t lateGapTicks_ = ~0ull;
  double periodUs_ = 0;
  double ticksPerUs_ = 1;
  double usPerFrame_ = 0;
  bool reliable_ = false;
  // Shared counters on their own cache line, away from whatever owns this object.
  alignas(kCacheLineSize) std::atomic<uint64_t> callbacks_{0};
  std::atomic<uint64_t> frames_{0};
  std::atomic<uint64_t> inputOverflows_{0};
  std::atomic<uint64_t> outputUnderflows_{0};
  std::atomic<uint64_t> deadlineMisses_{0};
  std::atomic<uint64_t> totalTicks_{0};
  std::atomic<uint64_t> maxTicks_{0};
  std::atomic<uint64_t> maxGapTicks_{0};
  std::atomic<uint64_t> firstStartAtomic_{0};
  std::atomic<uint64_t> lastStartAtomic_{0};
  std::atomic<uint64_t> wakes_{0};
  std::atomic<uint64_t> waitTimeouts_{0};
  std::atomic<int64_t> maxLateness_{0};
  std::atomic<int64_t> minQueue_{-1};
  std::atomic<int64_t> maxQueue_{-1};
  std::atomic<uint64_t> restarts_{0};
  std::atomic<int64_t> queueSum_{0};
  std::atomic<uint64_t> queueCount_{0};
  std::atomic<int64_t> roundTrip_{-1};  // T6.7b
  std::atomic<uint64_t> inputDrops_{0};
  std::atomic<uint64_t> lateCount_{0};
  std::array<LateEntry, kLateRing> late_;
};

// The late callbacks of a snapshot as lines of a report ("  - -12.3 s: ..."), oldest first; empty without any.
std::string describeLateCallbacks(const CallbackStats::Snapshot& s);

}  // namespace pq::engine
