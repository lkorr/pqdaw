#pragma once

// DO.1: a second copy of what the main device plays, on a shared-mode Windows output ("Stream Copy" in Preferences →
// Audio). Programs that share a window with its sound (Discord, OBS) capture what a process plays through Windows; they
// cannot hear an ASIO driver or an exclusive stream. With the copy on an output nobody listens to, the shared window has
// sound and the main device keeps its latency; only the copy is late (about kReserveSeconds).
//
// The main device's callback pushes its finished outputs 1/2 (push(): one load while the copy is off). A chunk ring
// hands them to the copy device's callback, which feeds a CaptureFifo: the two devices run on two clocks, and the FIFO
// follows the drift without a drop. While the main device is stopped the copy plays silence. A control thread, which
// exists only while a copy is configured, opens the device and opens it again when it is lost.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "pq/core/spsc_ring.h"
#include "pq/engine/audio_device.h"
#include "pq/engine/capture_fifo.h"

namespace pq::app {

class StreamCopy {
public:
  using CreateFn = std::function<Result<std::unique_ptr<engine::AudioDevice>>(engine::Backend)>;
  explicit StreamCopy(CreateFn create = {}) : create_(std::move(create)) {}  // null: engine::createAudioDevice
  ~StreamCopy() { configure({}, 0); }
  StreamCopy(const StreamCopy&) = delete;
  StreamCopy& operator=(const StreamCopy&) = delete;

  // Copies to WASAPI endpoint `endpointId` from now on; `rate`: the main stream's. Empty: off (the device is closed when
  // this returns). The device opens in the background. One non-audio thread.
  void configure(const std::string& endpointId, uint32_t rate);
  // The main device's audio thread: `frames` frames that start to play at `qpc100ns`. RT-safe.
  void push(const float* left, const float* right, uint32_t frames, uint64_t qpc100ns) noexcept {
    if (on_.load(std::memory_order_acquire)) pushOn(left, right, frames, qpc100ns);
  }
  bool running() const noexcept { return on_.load(std::memory_order_acquire); }
  // Why the configured copy does not run; empty while it runs, opens or is off. Any thread.
  std::string error() const;
  uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }  // chunks the full ring refused

  static constexpr double kReserveSeconds = 0.06;  // what the copy holds back: the jitter of both devices' callbacks

private:
  static constexpr uint32_t kChunk = 64, kChunks = 512;  // the ring: 32768 frames (0.68 s at 48 kHz)
  struct Chunk {
    uint64_t qpc = 0;
    uint32_t frames = 0;
    float x[2 * kChunk];  // interleaved
  };
  void pushOn(const float* left, const float* right, uint32_t frames, uint64_t qpc100ns) noexcept;  // RT-safe
  static void onCopy(void* self, const engine::AudioBlock& b) noexcept;                             // RT-safe
  void main(std::string endpoint, uint32_t rate);  // the control thread
  Status open(engine::AudioDevice& dev, const std::string& endpoint, uint32_t rate);

  CreateFn create_;
  std::atomic<bool> on_{false};
  std::atomic<uint64_t> dropped_{0};
  std::unique_ptr<SpscRing<Chunk>> ring_;  // made by the first configure(), then kept: the main callback may be in it
  std::atomic<double> hnsPerFrame_{0.0};
  uint32_t rate_ = 0;
  engine::CaptureFifo fifo_;  // the copy device's thread
  std::string endpoint_;
  std::thread thread_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool quit_ = false;
  std::string error_;
};

}  // namespace pq::app
