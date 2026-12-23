// TB.2 (project tabs): AudioOutput::swapEngine, another project's engine under the running stream, and Engine::settle.
// The device is a driver the test pumps (one tick = one callback on the test's thread or a ticker's), so every state the
// swap can meet is entered on purpose: sounding, asleep, pre-roll, suspended, a driver that stopped calling back, the
// null device, a rate mismatch, an engine of another rate or block, an ASIO reset at the same time, several swaps, a
// closed output. Always: no driver restart unless the case needs one, no step in the output, nothing the audio thread may
// not do, and the old engine left alone the moment waitSwapped() returns (it is destroyed there).
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../engine/fake_asio_driver.h"
#include "playback_fixture.h"
#include "pq/app/audio_output.h"
#include "pq/app/project_link.h"
#include "pq/core/alloc_trap.h"
#include "pq/engine/asio_device.h"
#include "pq/engine/null_device.h"

using namespace pq;
using namespace pq::app;

namespace {

using Clock = std::chrono::steady_clock;

// What the pumped driver is doing, and what it was given.
struct Rig {
  std::mutex m;  // one callback at a time, and stop() waits for it, as a driver does
  engine::NullDevice* dev = nullptr;
  bool running = false;
  uint32_t frames = 0;
  int opens = 0, starts = 0;
  uint32_t lastRate = 0;    // asked for at the last open
  uint32_t driverRate = 0;  // what the driver says it runs at (0: what was asked)
  bool present = true;      // false: no device opens
  uint64_t violations = 0;
  std::vector<float> left;  // output 1, every callback since the start

  Rig() { left.reserve(size_t{48000} * 60); }

  bool tick() {  // one callback; false: the stream is stopped
    std::lock_guard lock(m);
    if (dev == nullptr || !running) return false;
    violations += alloc_trap::countRtViolations([&] { dev->processBlock(); });
    if (left.size() + frames <= left.capacity()) left.insert(left.end(), dev->output(0), dev->output(0) + frames);
    return true;
  }
  void ticks(int n) {
    for (int i = 0; i < n; ++i) REQUIRE(tick());
  }
  // Ticks (about 5 per ms, so that the control thread's steps fall between them) until pred holds.
  template <class Pred>
  bool tickUntil(Pred pred, double seconds = 10.0) {
    const auto end = Clock::now() + std::chrono::duration<double>(seconds);
    while (!pred()) {
      if (Clock::now() > end) return false;
      (void)tick();
      for (const auto t = Clock::now() + std::chrono::microseconds(200); Clock::now() < t;) std::this_thread::yield();
    }
    return true;
  }
  int startCount() {
    std::lock_guard lock(m);
    return starts;
  }
  int openCount() {
    std::lock_guard lock(m);
    return opens;
  }
  size_t recorded() {
    std::lock_guard lock(m);
    return left.size();
  }
  DeviceFactory factory();
};

class PumpDevice final : public engine::AudioDevice {
public:
  explicit PumpDevice(Rig& r) : rig_(r) {}
  ~PumpDevice() override { close(); }
  engine::Backend backend() const noexcept override { return engine::Backend::Wasapi; }
  Result<std::vector<engine::DeviceInfo>> enumerate() override { return std::vector<engine::DeviceInfo>{}; }
  Result<engine::StreamInfo> open(const engine::StreamConfig& c, engine::AudioCallback cb) override {
    std::lock_guard lock(rig_.m);
    if (!rig_.present) return Error{ErrorCode::Device, "no such device", {}};
    auto r = dev_.open(c, cb);
    if (!r) return r;
    ++rig_.opens;
    rig_.dev = &dev_;
    rig_.frames = c.bufferFrames;
    rig_.lastRate = c.sampleRate;
    engine::StreamInfo si = *r;
    si.backend = backend();
    si.outputDeviceName = "Pumped";
    si.latencyFrames = c.bufferFrames;
    if (rig_.driverRate != 0) si.sampleRate = rig_.driverRate;
    return si;
  }
  Status start() override {
    std::lock_guard lock(rig_.m);
    rig_.running = running_ = true;
    ++rig_.starts;
    return Ok{};
  }
  Status stop() override {
    std::lock_guard lock(rig_.m);
    rig_.running = running_ = false;
    return Ok{};
  }
  void close() noexcept override {
    std::lock_guard lock(rig_.m);
    if (rig_.dev == &dev_) {
      rig_.dev = nullptr;
      rig_.running = false;
    }
    running_ = false;
    dev_.close();
  }
  bool isOpen() const noexcept override { return dev_.isOpen(); }
  bool isRunning() const noexcept override { return running_; }
  const engine::CallbackStats& stats() const noexcept override { return dev_.stats(); }

private:
  Rig& rig_;
  engine::NullDevice dev_;
  std::atomic<bool> running_{false};
};

DeviceFactory Rig::factory() {
  DeviceFactory f;
  f.create = [this](engine::Backend) -> Result<std::unique_ptr<engine::AudioDevice>> {
    return std::unique_ptr<engine::AudioDevice>(std::make_unique<PumpDevice>(*this));
  };
  f.watchHardware = false;
  f.allowEnvDisable = false;
  f.keepResident = false;
  return f;
}

// The driver's thread, for the cases in which the test's own thread waits.
class Ticker {
public:
  explicit Ticker(Rig& r) : thread_([this, &r] { (void)r.tickUntil([this] { return stop_.load(); }, 60.0); }) {}
  ~Ticker() {
    stop_ = true;
    thread_.join();
  }

private:
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

std::unique_ptr<ProjectLink> project(float sleepMs = 0.0f, double rate = 48000.0, uint32_t blockFrames = 64) {
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = sleepMs;
  c.sampleRate = rate;
  c.blockFrames = blockFrames;
  auto l = ProjectLink::create(c, playback_fixture::Fixture().snap());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(l.value());
}

OutputConfig config(uint32_t bufferFrames = 256) {
  OutputConfig c;
  c.bufferFrames = bufferFrames;
  c.audioThreads = 2;
  return c;
}

bool waitFor(const std::function<bool()>& pred, double seconds = 10.0) {
  const auto end = Clock::now() + std::chrono::duration<double>(seconds);
  while (!pred()) {
    if (Clock::now() > end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

void opened(AudioOutput& out, OutputStatus::State s = OutputStatus::State::Running) {
  REQUIRE(waitFor([&] { return out.status().state == s; }));
}

void started(Rig& rig, AudioOutput& out) {  // running, the pre-roll over
  opened(out);
  REQUIRE(rig.tickUntil([&] { return !out.prerolling(); }));
}

float peakOf(const float* x, size_t n) {
  float p = 0;
  for (size_t i = 0; i < n; ++i) p = std::max(p, std::fabs(x[i]));
  return p;
}
float stepOf(const float* x, size_t n) {
  float s = 0;
  for (size_t i = 1; i < n; ++i) s = std::max(s, std::fabs(x[i] - x[i - 1]));
  return s;
}
// The first frame from `from` on at which 8 samples in a row are exactly 0 (a ramp's end; x.size(): none).
size_t silentFrom(const std::vector<float>& x, size_t from) {
  size_t run = 0;
  for (size_t i = from; i < x.size(); ++i) {
    run = x[i] == 0.0f ? run + 1 : 0;
    if (run == 8) return i - 7;
  }
  return x.size();
}

}  // namespace

TEST_CASE("TB.2 swap: another engine under the running stream while both sound: no driver restart, no step in the output; "
          "the old one is not run again and may be destroyed") {
  Rig rig;
  auto a = project(), b = project();
  AudioOutput out(a->engine(), config(), rig.factory());
  started(rig, out);
  a->play(0);
  rig.ticks(200);  // the song's first second
  const float level = peakOf(rig.left.data() + rig.left.size() - 51200, 51200);
  const float slope = stepOf(rig.left.data() + rig.left.size() - 51200, 51200);
  REQUIRE(level > 0.01f);
  const size_t from = rig.left.size();
  ProjectLink* cur = a.get();
  ProjectLink* other = b.get();
  for (uint64_t k = 1; k <= 7; ++k) {
    CAPTURE(k);
    const size_t at = rig.left.size();
    other->play(0);  // told to play before it is driven: it starts with its first block (from a note's onset, every time)
    out.swapEngine(other->engine());
    REQUIRE(rig.tickUntil([&] { return out.swaps() == k; }));
    out.waitSwapped();  // returns at once
    std::swap(cur, other);
    CHECK_FALSE(cur->engine().audioStopped());
    CHECK(other->engine().audioStopped());
    CHECK(cur->engine().workers() != nullptr);
    CHECK(cur->engine().workers() != other->engine().workers());
    const uint64_t oldBlocks = other->engine().stats().blocks, newBlocks = cur->engine().stats().blocks;
    rig.ticks(37);
    CHECK(other->engine().stats().blocks == oldBlocks);
    CHECK(cur->engine().stats().blocks == newBlocks + 37 * 4);
    CHECK(silentFrom(rig.left, at) < rig.left.size());  // it went through 0 (the ramp ends inside a buffer)
    CHECK(peakOf(rig.left.data() + rig.left.size() - 256 * 30, 256 * 30) > 0.01f);  // and the other one sounds
  }
  REQUIRE(cur == b.get());
  // The song's own slope (twice: the note it was taken away in is released while the first one starts again) plus the
  // 5 ms ramp's: nothing jumps. A cut without the ramp steps by up to the level, about eight times this.
  CHECK(stepOf(rig.left.data() + from, rig.left.size() - from) <= 2.0f * slope + 2.0f * level / 240.0f);
  a.reset();  // the tab is closed: its engine is freed, the stream goes on
  rig.ticks(200);
  CHECK(b->playhead().playing);
  CHECK(rig.violations == 0);
  CHECK(rig.openCount() == 1);
  CHECK(rig.startCount() == 1);
  CHECK(out.prerolls() == 1);
}

TEST_CASE("TB.2 swap: through the adapter's FIFO, nothing of the old engine is heard after the ramp") {
  Rig rig;
  auto a = project(), b = project();
  AudioOutput out(a->engine(), config(100), rig.factory());  // 100 frames: not whole 64-frame blocks
  started(rig, out);
  REQUIRE(out.status().adapterLatencyFrames == 64);
  a->play(0);
  rig.ticks(400);
  const size_t at = rig.left.size();
  REQUIRE(peakOf(rig.left.data() + at - 10000, 10000) > 0.01f);
  out.swapEngine(b->engine());  // stopped: silent
  REQUIRE(rig.tickUntil([&] { return out.swaps() == 1; }));
  rig.ticks(50);
  const size_t silent = silentFrom(rig.left, at);
  REQUIRE(silent < rig.left.size());
  CHECK(peakOf(rig.left.data() + silent, rig.left.size() - silent) == 0.0f);
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: with nothing sounding (the old engine asleep) the audio thread still hands over") {
  Rig rig;
  auto a = project(20.0f), b = project(20.0f);
  AudioOutput out(a->engine(), config(), rig.factory());
  started(rig, out);
  REQUIRE(rig.tickUntil([&] { return a->engine().asleep(); }));
  out.swapEngine(b->engine());
  REQUIRE(rig.tickUntil([&] { return out.swaps() == 1; }));
  out.waitSwapped();
  a.reset();
  b->play(0);
  rig.ticks(100);
  CHECK(b->playhead().playing);
  CHECK(peakOf(rig.left.data() + rig.left.size() - 12800, 12800) > 0.01f);
  CHECK(rig.startCount() == 1);
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: during the pre-roll the next engine takes the old one's place in it") {
  Rig rig;
  auto a = project(), b = project();
  AudioOutput out(a->engine(), config(), rig.factory());
  opened(out);
  rig.ticks(5);
  REQUIRE(out.prerolling());
  int n = 5;
  out.swapEngine(b->engine());
  b->play(0);
  while (out.swaps() == 0 && n < 40) {
    rig.ticks(1);
    ++n;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  REQUIRE(out.swaps() == 1);
  REQUIRE(out.prerolling());
  CHECK(b->engine().audioStopped());  // it waits as the old one did
  a.reset();
  while (out.prerolling() && n < 1000) {
    rig.ticks(1);
    ++n;
  }
  CHECK(n == 47);  // 0.25 s, as without a swap
  CHECK(peakOf(rig.left.data(), rig.left.size()) == 0.0f);
  CHECK_FALSE(b->engine().audioStopped());
  rig.ticks(100);
  CHECK(b->playhead().playing);
  CHECK(out.prerolls() == 1);
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: a suspended stream stays suspended; the next engine's Play starts it") {
  Rig rig;
  auto a = project(20.0f), b = project(20.0f);
  DeviceFactory f = rig.factory();
  f.backgroundSuspendSeconds = 0.05;
  AudioOutput out(a->engine(), config(), f);
  started(rig, out);
  out.setForeground(false);
  REQUIRE(rig.tickUntil([&] { return out.status().state == OutputStatus::State::Suspended; }));
  out.swapEngine(b->engine());
  out.waitSwapped();  // no callback runs, none is needed
  CHECK(out.swaps() == 1);
  CHECK_FALSE(out.running());
  a->play(0);  // the old one wakes nothing here any more
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK_FALSE(out.running());
  a.reset();
  b->play(0);
  REQUIRE(waitFor([&] { return out.running(); }));
  REQUIRE(rig.tickUntil([&] { return !out.prerolling(); }));
  rig.ticks(100);
  CHECK(b->playhead().playing);
  CHECK(rig.openCount() == 1);
  CHECK(rig.startCount() == 2);
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: a driver that stopped calling back is stopped, given the engine and started again") {
  Rig rig;
  auto a = project(), b = project();
  AudioOutput out(a->engine(), config(), rig.factory());
  started(rig, out);
  a->play(0);
  rig.ticks(50);
  const auto t0 = Clock::now();
  out.swapEngine(b->engine());
  out.waitSwapped();  // nobody ticks
  CHECK(std::chrono::duration<double>(Clock::now() - t0).count() < 5.0);
  a.reset();
  REQUIRE(waitFor([&] { return rig.startCount() == 2; }));
  b->play(0);
  REQUIRE(rig.tickUntil([&] { return !out.prerolling(); }));
  rig.ticks(100);
  CHECK(b->playhead().playing);
  CHECK(peakOf(rig.left.data() + rig.left.size() - 12800, 12800) > 0.01f);
  CHECK(rig.openCount() == 1);
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: on the null device; while the output is silent at the wrong rate; with the output closed") {
  Rig rig;
  auto a = project(), b = project();
  {
    rig.present = false;
    AudioOutput out(a->engine(), config(), rig.factory());
    opened(out, OutputStatus::State::Fallback);
    out.swapEngine(b->engine());
    out.waitSwapped();
    b->play(0);
    CHECK(waitFor([&] { return b->playhead().tick > kPpq / 8; }));
    CHECK(a->engine().audioStopped());
    CHECK(out.status().state == OutputStatus::State::Fallback);
    rig.present = true;
  }
  b->stop();
  {
    rig.driverRate = 44100;
    AudioOutput out(a->engine(), config(), rig.factory());
    started(rig, out);
    REQUIRE(out.status().rateMismatch);
    const uint64_t blocks = b->engine().stats().blocks;
    out.swapEngine(b->engine());
    REQUIRE(rig.tickUntil([&] { return out.swaps() == 1; }));
    rig.ticks(20);
    CHECK(b->engine().stats().blocks == blocks);  // not run at the wrong rate either
    CHECK(out.status().rateMismatch);
    rig.driverRate = 0;
  }
  AudioOutput out(a->engine(), config(), rig.factory());
  started(rig, out);
  {
    Ticker t(rig);
    out.close();
  }
  out.swapEngine(b->engine());
  out.waitSwapped();
  CHECK(out.status().state == OutputStatus::State::Closed);
  out.reconfigure(config());
  started(rig, out);
  const uint64_t blocks = b->engine().stats().blocks;
  rig.ticks(10);
  CHECK(b->engine().stats().blocks == blocks + 40);
  CHECK(a->engine().audioStopped());
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: an engine of another rate or image block reopens the device for it") {
  Rig rig;
  auto a = project(), b = project(0.0f, 44100.0), c = project(0.0f, 44100.0, 256);
  AudioOutput out(a->engine(), config(), rig.factory());
  started(rig, out);
  out.swapEngine(b->engine());
  out.waitSwapped();
  REQUIRE(waitFor([&] { return rig.startCount() == 2; }));
  started(rig, out);
  CHECK(rig.lastRate == 44100);
  CHECK_FALSE(out.status().rateMismatch);
  uint64_t blocks = b->engine().stats().blocks;
  rig.ticks(10);
  CHECK(b->engine().stats().blocks == blocks + 40);
  out.swapEngine(c->engine());
  out.waitSwapped();
  REQUIRE(waitFor([&] { return rig.startCount() == 3; }));
  started(rig, out);
  blocks = c->engine().stats().blocks;
  rig.ticks(10);
  CHECK(c->engine().stats().blocks == blocks + 10);  // 256-frame blocks
  CHECK(rig.openCount() == 3);
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: the newest of several requests wins; tabs opened and closed in a row, with device changes between") {
  Rig rig;
  auto front = project(), second = project(), third = project();
  AudioOutput out(front->engine(), config(), rig.factory());
  started(rig, out);
  Ticker driver(rig);
  front->play(0);
  out.swapEngine(second->engine());
  out.swapEngine(third->engine());
  out.waitSwapped();
  CHECK_FALSE(third->engine().audioStopped());
  second.reset();
  front.reset();
  front = std::move(third);
  for (int k = 0; k < 8; ++k) {
    CAPTURE(k);
    auto next = project();
    next->play(0);
    if (k % 3 == 1) out.reconfigure(config(k % 2 != 0 ? 128 : 256));
    out.swapEngine(next->engine());
    if (k % 4 == 3) out.reconfigure(config());
    out.waitSwapped();
    front = std::move(next);  // the old one is destroyed here
  }
  CHECK(waitFor([&] { return front->playhead().tick > kPpq / 8; }));
  CHECK(rig.violations == 0);
}

TEST_CASE("TB.2 swap: at the same time as an ASIO driver's reset") {
  test::FakeDriver drv;
  drv.outType = test::a::kFloat32Lsb;
  drv.minSize = drv.maxSize = drv.prefSize = 256;
  drv.outLatency = 512;
  drv.sendRateChangeOnSet = false;
  DeviceFactory f;
  f.create = [&drv](engine::Backend) -> Result<std::unique_ptr<engine::AudioDevice>> {
    return std::unique_ptr<engine::AudioDevice>(std::make_unique<engine::AsioDevice>(test::fakeSource(drv)));
  };
  f.watchHardware = false;
  f.allowEnvDisable = false;
  f.keepResident = false;
  OutputConfig c = config();
  c.backend = engine::Backend::Asio;
  c.device = "Fake ASIO";
  auto front = project();
  AudioOutput out(front->engine(), c, f);
  opened(out);
  std::atomic<bool> stop{false};
  std::thread driverThread([&] {
    std::vector<float> one(256);
    int half = 0;
    while (!stop.load()) {
      if (drv.tickIfStarted(half & 1, one.data(), 256)) ++half;
      for (const auto t = Clock::now() + std::chrono::microseconds(300); Clock::now() < t;) std::this_thread::yield();
    }
  });
  CHECK(waitFor([&] { return !out.prerolling(); }));
  front->play(0);
  for (int k = 0; k < 8; ++k) {
    CAPTURE(k);
    auto next = project();
    next->play(0);
    const uint64_t resets = out.status().streamChanges;
    if (k % 2 == 0) drv.cb->message(test::a::kMsgResetRequest, 0, nullptr, nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(k / 2));
    out.swapEngine(next->engine());
    if (k % 2 != 0) drv.cb->message(test::a::kMsgResetRequest, 0, nullptr, nullptr);
    out.waitSwapped();
    front = std::move(next);
    CHECK(waitFor([&] { return out.status().streamChanges > resets; }));
    CHECK(waitFor([&] { return front->playhead().tick > kPpq / 16; }));  // it runs, after the pre-roll
    CHECK(front->engine().liveInput().latency() == 256);
  }
  stop = true;
  driverThread.join();
}

TEST_CASE("TB.2 settle: a stopped engine's tail runs out unheard; bounded, and it can be called off") {
  auto link = project(50.0f);
  engine::Engine& e = link->engine();
  std::vector<float> l(64), r(64);
  auto run = [&](double seconds) {  // as a device would; the peak
    float p = 0;
    float* out[2] = {l.data(), r.data()};
    e.audioOnline();
    for (int64_t n = static_cast<int64_t>(seconds * 48000.0 / 64.0); n > 0; --n) {
      e.process(engine::AudioBlock{nullptr, 0, out, 2, 64, 0});
      p = std::max(p, std::max(peakOf(l.data(), 64), peakOf(r.data(), 64)));
    }
    e.audioOffline();
    return p;
  };
  link->play(0);
  REQUIRE(run(1.0) > 0.01f);
  int64_t t = e.time();
  CHECK_FALSE(e.settle(0.5));  // it plays: the bound ends it
  CHECK(std::abs(e.time() - t - 24000) <= 64);
  const std::atomic<bool> stop{true};
  t = e.time();
  CHECK_FALSE(e.settle(10.0, &stop));
  CHECK(e.time() == t);
  link->play(0);
  REQUIRE(run(0.25) > 0.01f);  // in the middle of a note
  link->stop();
  CHECK(run(0.004) > 1e-4f);  // its release: what would be heard on coming back
  CHECK(e.settle(30.0));
  CHECK(e.asleep());
  CHECK(e.audioStopped());
  CHECK(run(0.5) == 0.0f);
  link->play(0);  // and it plays as before
  CHECK(run(1.0) > 0.01f);
}
