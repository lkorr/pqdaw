#include "pq/app/stream_copy.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "pq/engine/callback_stats.h"
#include "pq/engine/wasapi_device.h"

namespace pq::app {

std::string StreamCopy::error() const {
  std::lock_guard lock(mutex_);
  return error_;
}

void StreamCopy::configure(const std::string& endpointId, uint32_t rate) {
  if (endpointId == endpoint_ && (endpointId.empty() || rate == rate_)) return;
  if (thread_.joinable()) {
    {
      std::lock_guard lock(mutex_);
      quit_ = true;
    }
    cv_.notify_all();
    thread_.join();
  }
  endpoint_ = endpointId;
  rate_ = rate;
  quit_ = false;
  error_.clear();
  if (endpointId.empty()) return;
  if (!ring_) ring_ = std::make_unique<SpscRing<Chunk>>(kChunks);
  thread_ = std::thread([this, endpointId, rate] { main(endpointId, rate); });
}

void StreamCopy::setMain(uint32_t bufferFrames, bool running) {
  {
    std::lock_guard lock(mutex_);
    mainFrames_ = bufferFrames;
    paused_ = !running;
  }
  cv_.notify_all();
}

// A main buffer arrives whole: with less than one held back, the copy would run dry before each next one.
uint32_t StreamCopy::reserveFrames(uint32_t rate, uint32_t mainFrames) noexcept {
  return std::max(static_cast<uint32_t>(kReserveSeconds * rate), mainFrames + static_cast<uint32_t>(kJitterSeconds * rate));
}

void StreamCopy::pushOn(const float* left, const float* right, uint32_t frames, uint64_t qpc100ns) noexcept {
  const double hns = hnsPerFrame_.load(std::memory_order_relaxed);
  Chunk c;
  for (uint32_t at = 0; at < frames; at += c.frames) {
    c.frames = std::min(kChunk, frames - at);
    c.qpc = qpc100ns + static_cast<uint64_t>(static_cast<double>(at) * hns);
    for (uint32_t f = 0; f < c.frames; ++f) {
      c.x[2 * f] = left[at + f];
      c.x[2 * f + 1] = right[at + f];
    }
    if (!ring_->tryPush(c)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  }
}

void StreamCopy::onCopy(void* self, const engine::AudioBlock& b) noexcept {
  auto& s = *static_cast<StreamCopy*>(self);
  for (uint32_t i = 0; i < kChunks; ++i) {  // bounded: the main device may push meanwhile
    const Chunk* c = s.ring_->front();
    if (c == nullptr) break;
    s.fifo_.push(c->x, engine::SampleFormat::Float32, 2, c->frames, c->qpc);
    s.ring_->popFront();
  }
  const uint64_t now = b.hostTime != 0 ? static_cast<uint64_t>(b.hostTime) : engine::qpcNow100ns();
  float* out[2] = {b.out[0], b.out[1]};
  (void)s.fifo_.pull(out, b.frames, now);
}

Status StreamCopy::open(engine::AudioDevice& dev, const std::string& endpoint, uint32_t rate, uint32_t reserve) {
  engine::StreamConfig sc;
  sc.outputEndpointId = endpoint;
  sc.outputChannels = 2;
  sc.sampleRate = rate;  // (another rate than the device's is converted by Windows, outside this process)
  sc.bufferFrames = 480;
  auto info = dev.open(sc, {&StreamCopy::onCopy, this});
  if (!info) return info.error();
  if (info->outputChannels != 2 || info->sampleRate != rate)
    return Error{ErrorCode::Device, info->outputDeviceName + " does not take a stereo copy", {}};
  hnsPerFrame_.store(1e7 / rate, std::memory_order_relaxed);
  const uint32_t target = reserve + info->bufferFrames + engine::CaptureFifo::driftReserve(rate);
  fifo_.prepare(2, 4 * target, target, 2 * target + reserve, rate);
  while (ring_->front() != nullptr) ring_->popFront();  // what an earlier copy left (on_ is false: nobody pushes a new one)
  return dev.start();
}

bool StreamCopy::run(engine::AudioDevice& dev, uint32_t rate, uint32_t reserve) {
  std::unique_lock lock(mutex_);
  for (;;) {
    cv_.wait_for(lock, std::chrono::seconds(1), [&] { return quit_ || paused_ || reserveFrames(rate, mainFrames_) != reserve; });
    if (quit_) return false;
    if (reserveFrames(rate, mainFrames_) != reserve) return true;
    if (!paused_) {
      if (!dev.isRunning()) return false;
      continue;
    }
    // The main stream is suspended (it was silent before): the device stops, and what is still held goes: nothing old is
    // heard at the resume. on_ stays: what the main stream plays before this device runs again waits in the ring.
    lock.unlock();
    (void)dev.stop();
    if (auto* w = dynamic_cast<engine::WasapiDevice*>(&dev)) (void)w->prepareRestart();
    fifo_.reset();
    while (ring_->front() != nullptr) ring_->popFront();
    lock.lock();
    cv_.wait(lock, [this] { return quit_ || !paused_; });
    if (quit_) return false;
    if (reserveFrames(rate, mainFrames_) != reserve) return true;
    lock.unlock();
    const bool started = dev.start().ok();
    lock.lock();
    if (!started) return false;
  }
}

void StreamCopy::main(std::string endpoint, uint32_t rate) {
  // Opening, running and closing on one thread: a WasapiDevice holds COM on the one that opened it.
  std::string said;
  for (;;) {
    std::string why;
    uint32_t reserve = 0;
    {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [this] { return quit_ || !paused_; });
      if (quit_) return;
      reserve = reserveFrames(rate, mainFrames_);
    }
    bool again = false;  // only to open with another reserve
    auto dev = create_ ? create_(engine::Backend::Wasapi) : engine::createAudioDevice(engine::Backend::Wasapi);
    if (!dev) {
      why = dev.error().message;
    } else {
      if (Status st = open(**dev, endpoint, rate, reserve); st.ok()) {
        std::printf("pqdaw: audio: stream copy running\n");
        said.clear();
        {
          std::lock_guard lock(mutex_);
          error_.clear();
        }
        on_.store(true, std::memory_order_release);
        again = run(**dev, rate, reserve);
        on_.store(false, std::memory_order_release);
        why = "the stream copy's device was lost";
      } else {
        why = st.error().message;
      }
      (*dev)->close();
    }
    std::unique_lock lock(mutex_);
    if (quit_) return;
    if (again) continue;
    error_ = why;
    if (why != said) std::fprintf(stderr, "pqdaw: audio: stream copy: %s\n", why.c_str());
    said = why;
    if (cv_.wait_for(lock, std::chrono::seconds(2), [this] { return quit_; })) return;
  }
}

}  // namespace pq::app
