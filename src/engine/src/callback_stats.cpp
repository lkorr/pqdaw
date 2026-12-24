#include "pq/engine/callback_stats.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <thread>

#include <windows.h>

namespace pq::engine {
namespace {

double calibrateTsc() {
  LARGE_INTEGER freq{}, q0{}, q1{};
  QueryPerformanceFrequency(&freq);
  // Pair each QPC read with the TSC read right after it; 20 ms keeps the error near 1e-5 (QPC ticks at 10 MHz).
  QueryPerformanceCounter(&q0);
  const uint64_t t0 = readTsc();
  Sleep(20);
  QueryPerformanceCounter(&q1);
  const uint64_t t1 = readTsc();
  const double seconds = static_cast<double>(q1.QuadPart - q0.QuadPart) / static_cast<double>(freq.QuadPart);
  return static_cast<double>(t1 - t0) / seconds;
}

}  // namespace

double tscFrequencyHz() {
  // A magic static: the first caller calibrates, concurrent callers wait for it (PX.2: startTscCalibration's thread is
  // normally that first caller, so later readers find the value ready).
  // Every caller is off the audio thread (output / device start, worker pool construction, stats reset, cpuNanos).
  // lint-static-ok: no audio-thread caller (above)
  static const double hz = calibrateTsc();
  return hz;
}

void startTscCalibration() {
  // PX.2 (X4): the calibration's Sleep(20) (≈ 31 ms with the 15.6 ms timer tick) used to run on the UI thread in
  // AudioOutput's constructor. Detached: it only sleeps and stores one double; the process may exit while it sleeps.
  std::thread([] { (void)tscFrequencyHz(); }).detach();
}

bool tscIsInvariant() {
  std::array<int, 4> r{};
  __cpuid(r.data(), 0x80000000);
  if (static_cast<unsigned>(r[0]) < 0x80000007u) return false;
  __cpuid(r.data(), 0x80000007);
  return (r[3] & (1 << 8)) != 0;
}

void CallbackStats::reset(uint32_t bufferFrames, uint32_t sampleRate) {
  ticksPerUs_ = tscFrequencyHz() * 1e-6;
  reliable_ = tscIsInvariant();
  periodUs_ = sampleRate ? 1e6 * bufferFrames / sampleRate : 0.0;
  periodTicks_ = sampleRate ? static_cast<uint64_t>(periodUs_ * ticksPerUs_) : ~0ull;
  lateGapTicks_ = sampleRate ? static_cast<uint64_t>(kLateGapPeriods * periodUs_ * ticksPerUs_) : ~0ull;
  usPerFrame_ = sampleRate ? 1e6 / sampleRate : 0.0;
  for (auto* a : {&callbacks_, &frames_, &inputOverflows_, &outputUnderflows_, &deadlineMisses_, &totalTicks_,
                  &maxTicks_, &maxGapTicks_, &firstStartAtomic_, &lastStartAtomic_, &lateCount_})
    a->store(0, std::memory_order_relaxed);
  for (auto* a : {&wakes_, &waitTimeouts_, &restarts_, &queueCount_}) a->store(0, std::memory_order_relaxed);
  queueSum_.store(0, std::memory_order_relaxed);
  maxLateness_.store(0, std::memory_order_relaxed);
  minQueue_.store(-1, std::memory_order_relaxed);
  maxQueue_.store(-1, std::memory_order_relaxed);
  roundTrip_.store(-1, std::memory_order_relaxed);  // T6.7b
  inputDrops_.store(0, std::memory_order_relaxed);
}

void CallbackStats::recordLate(uint64_t start, uint64_t duration, uint64_t gap, bool underflow) noexcept {  // RT-safe
  const uint64_t n = lateCount_.load(std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);  // a reader that sees what is written over an entry sees the count n too
  LateEntry& e = late_[n % kLateRing];
  e.start.store(start, std::memory_order_relaxed);
  e.duration.store(duration, std::memory_order_relaxed);
  e.gap.store(gap, std::memory_order_relaxed);
  e.underflow.store(underflow ? 1 : 0, std::memory_order_relaxed);
  lateCount_.store(n + 1, std::memory_order_release);
}

CallbackStats::Snapshot CallbackStats::snapshot() const {
  Snapshot s;
  s.callbacks = callbacks_.load(std::memory_order_relaxed);
  s.frames = frames_.load(std::memory_order_relaxed);
  s.inputOverflows = inputOverflows_.load(std::memory_order_relaxed);
  s.outputUnderflows = outputUnderflows_.load(std::memory_order_relaxed);
  s.deadlineMisses = deadlineMisses_.load(std::memory_order_relaxed);
  s.roundTripFrames = roundTrip_.load(std::memory_order_relaxed);  // T6.7b
  s.inputDrops = inputDrops_.load(std::memory_order_relaxed);
  s.periodUs = periodUs_;
  const double total = static_cast<double>(totalTicks_.load(std::memory_order_relaxed)) / ticksPerUs_;
  s.meanDurationUs = s.callbacks ? total / static_cast<double>(s.callbacks) : 0.0;
  s.maxDurationUs = static_cast<double>(maxTicks_.load(std::memory_order_relaxed)) / ticksPerUs_;
  s.maxIntervalUs = static_cast<double>(maxGapTicks_.load(std::memory_order_relaxed)) / ticksPerUs_;
  s.activeSeconds = static_cast<double>(lastStartAtomic_.load(std::memory_order_relaxed) -
                                        firstStartAtomic_.load(std::memory_order_relaxed)) /
                    (ticksPerUs_ * 1e6);
  s.timingReliable = reliable_;
  s.wakes = wakes_.load(std::memory_order_relaxed);
  s.waitTimeouts = waitTimeouts_.load(std::memory_order_relaxed);
  s.maxLatenessFrames = maxLateness_.load(std::memory_order_relaxed);
  s.maxLatenessUs = static_cast<double>(s.maxLatenessFrames) * usPerFrame_;
  s.minQueueFrames = minQueue_.load(std::memory_order_relaxed);
  s.maxQueueFrames = maxQueue_.load(std::memory_order_relaxed);
  s.restarts = restarts_.load(std::memory_order_relaxed);
  const uint64_t qn = queueCount_.load(std::memory_order_relaxed);
  if (qn) s.meanQueueFrames = static_cast<double>(queueSum_.load(std::memory_order_relaxed)) / static_cast<double>(qn);
  s.lateCallbacks = lateCount_.load(std::memory_order_acquire);
  const uint64_t now = readTsc();
  for (uint64_t i = s.lateCallbacks > kLateKept ? s.lateCallbacks - kLateKept : 0; i < s.lateCallbacks; ++i) {
    const LateEntry& e = late_[i % kLateRing];
    const uint64_t start = e.start.load(std::memory_order_relaxed), duration = e.duration.load(std::memory_order_relaxed);
    const uint64_t gap = e.gap.load(std::memory_order_relaxed);
    const bool underflow = e.underflow.load(std::memory_order_relaxed) != 0;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (lateCount_.load(std::memory_order_relaxed) - i >= kLateRing) continue;  // overwritten, or being so, while it was read
    Late& l = s.late[s.numLate++];
    l.secondsAgo = now > start ? static_cast<double>(now - start) / (ticksPerUs_ * 1e6) : 0.0;
    l.durationUs = static_cast<double>(duration) / ticksPerUs_;
    l.gapUs = static_cast<double>(gap) / ticksPerUs_;
    l.underflow = underflow;
  }
  return s;
}

std::string describeLateCallbacks(const CallbackStats::Snapshot& s) {
  std::string out;
  char b[200];
  for (uint32_t i = 0; i < s.numLate; ++i) {
    const CallbackStats::Late& l = s.late[i];
    std::snprintf(b, sizeof b, "  - %+.1f s: %.2f ms inside the callback, ", -l.secondsAgo, l.durationUs / 1000.0);
    out += b;
    if (l.gapUs > 0.0) {
      std::snprintf(b, sizeof b, "%.2f ms after the one before it", l.gapUs / 1000.0);
      out += b;
    } else {
      out += "the stream's first";
    }
    out += l.underflow ? ", device underrun\n" : "\n";
  }
  return out;
}

}  // namespace pq::engine
