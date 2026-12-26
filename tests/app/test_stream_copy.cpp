// DO.1: the stream copy (pq/app/stream_copy.h) over a device the test drives: what is pushed comes out unchanged and late,
// drift between the two clocks costs no sample, a stopped main device is silence, a lost device opens again.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

#include "pq/app/stream_copy.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/callback_stats.h"

using namespace pq;
using namespace pq::app;

namespace {

struct Hand {  // the copy's device: the test calls back
  std::atomic<int> opens{0}, closes{0};
  std::atomic<bool> alive{false}, present{true};
  engine::AudioCallback cb;
  engine::StreamConfig config;
};
class HandDevice final : public engine::AudioDevice {
public:
  explicit HandDevice(Hand& h) : h_(h) {}
  engine::Backend backend() const noexcept override { return engine::Backend::Wasapi; }
  Result<std::vector<engine::DeviceInfo>> enumerate() override { return std::vector<engine::DeviceInfo>{}; }
  Result<engine::StreamInfo> open(const engine::StreamConfig& c, engine::AudioCallback cb) override {
    if (!h_.present) return Error{ErrorCode::Device, "unplugged", {}};
    h_.config = c;
    h_.cb = cb;
    engine::StreamInfo si;
    si.sampleRate = c.sampleRate;
    si.bufferFrames = c.bufferFrames;
    si.outputChannels = 2;
    ++h_.opens;
    return si;
  }
  Status start() override { h_.alive = true; return Ok{}; }
  Status stop() override { h_.alive = false; return Ok{}; }
  void close() noexcept override { h_.alive = false; ++h_.closes; }
  bool isOpen() const noexcept override { return true; }
  bool isRunning() const noexcept override { return h_.alive; }
  const engine::CallbackStats& stats() const noexcept override { return stats_; }

private:
  Hand& h_;
  engine::CallbackStats stats_;
};

template <class P>
bool soon(P p, double seconds = 6.0) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (!p() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  return p();
}

constexpr uint32_t kRate = 48000;

// The main device in blocks of `block`, the copy's clock `ppm` faster; frame n of the left channel is wave(n).
struct Pair {
  Hand hand;
  StreamCopy copy{[this](engine::Backend) -> Result<std::unique_ptr<engine::AudioDevice>> {
    return std::unique_ptr<engine::AudioDevice>(std::make_unique<HandDevice>(hand));
  }};
  double main = 0.0, late = 0.0;  // the next callback of each, seconds
  uint64_t n = 0;
  std::vector<float> left, right;

  static float wave(double frame) { return static_cast<float>(0.5 * std::sin(2.0 * 3.141592653589793 * 440.0 * frame / kRate)); }
  void run(double seconds, uint32_t block, double ppm, bool feed = true) {
    std::vector<float> l(block), r(block), a(480), b(480);
    left.reserve(left.size() + static_cast<size_t>((seconds + 1.0) * kRate));
    right.reserve(right.size() + static_cast<size_t>((seconds + 1.0) * kRate));
    const double end = main + seconds;
    while (main < end) {
      if (main <= late) {
        for (uint32_t f = 0; f < block; ++f) l[f] = wave(static_cast<double>(n + f)), r[f] = -l[f];
        n += block;
        if (feed) {
          RtScope rt;
          copy.push(l.data(), r.data(), block, static_cast<uint64_t>(1e7 * (main + 100.0)));
        }
        main += static_cast<double>(block) / kRate;
      } else {
        float* out[2] = {a.data(), b.data()};
        engine::AudioBlock k{nullptr, 0, out, 2, 480, 0};
        k.hostTime = static_cast<int64_t>(1e7 * (late + 100.0));
        {
          RtScope rt;
          hand.cb.fn(hand.cb.user, k);
        }
        left.insert(left.end(), a.begin(), a.end());
        right.insert(right.end(), b.begin(), b.end());
        late += 480.0 / (kRate * (1.0 + ppm * 1e-6));
      }
    }
  }
};

double peakStep(const std::vector<float>& x, size_t from) {
  double m = 0.0;
  for (size_t i = from + 1; i < x.size(); ++i) m = std::max<double>(m, std::abs(x[i] - x[i - 1]));
  return m;
}

}  // namespace

TEST_CASE("stream copy (DO.1): off it takes nothing; on, both channels come out unchanged, once the reserve is filled") {
  for (const uint32_t block : {64u, 256u, 2048u, 4096u, 8192u}) {
    CAPTURE(block);
    Pair p;
    std::vector<float> x(block, 1.0f);
    p.copy.push(x.data(), x.data(), block, 1);
    CHECK_FALSE(p.copy.running());
    p.copy.setMain(block, true);
    p.copy.configure("{x}", kRate);
    REQUIRE(soon([&] { return p.copy.running(); }));
    CHECK(p.hand.config.outputEndpointId == "{x}");
    CHECK(p.hand.config.shareMode == engine::ShareMode::Shared);
    p.run(2.0, block, 0.0);
    size_t first = 0;
    while (first < p.left.size() && p.left[first] == 0.0f) ++first;
    REQUIRE(first < p.left.size());
    CHECK(static_cast<double>(first) / kRate < (block > 4096 ? 0.25 : 0.15));
    CHECK(static_cast<double>(first) / kRate > 0.04);
    bool same = true;
    for (size_t i = first; i < p.left.size(); ++i) same = same && p.left[i] == Pair::wave(static_cast<double>(i - first + 1)) && p.right[i] == -p.left[i];
    CHECK(same);  // (wave(0) is 0, so the first frame that sounds is frame 1)
    CHECK(p.copy.dropped() == 0);
    p.copy.configure({}, 0);
    CHECK_FALSE(p.copy.running());
    CHECK(p.hand.closes == 1);
    CHECK(p.copy.error().empty());
  }
}

TEST_CASE("stream copy (DO.1): two clocks 200 ppm apart for a minute: no gap and no step") {
  for (const double ppm : {200.0, -200.0}) {
    CAPTURE(ppm);
    Pair p;
    p.copy.configure("{x}", kRate);
    REQUIRE(soon([&] { return p.copy.running(); }));
    p.run(60.0, 256, ppm);
    const double slope = 0.5 * 2.0 * 3.141592653589793 * 440.0 / kRate;
    CHECK(peakStep(p.left, kRate) < slope * 1.02);
    // No gap: a second of it never falls quiet.
    double quietest = 1.0;
    for (size_t at = kRate; at + 480 <= p.left.size(); at += 480) {
      double pk = 0.0;
      for (size_t i = at; i < at + 480; ++i) pk = std::max<double>(pk, std::abs(p.left[i]));
      quietest = std::min(quietest, pk);
    }
    CHECK(quietest > 0.49);
    CHECK(p.copy.dropped() == 0);
  }
}

TEST_CASE("stream copy (DO.1): the main device stops: silence; it goes on: sound again. A lost output opens again") {
  Pair p;
  p.copy.configure("{x}", kRate);
  REQUIRE(soon([&] { return p.copy.running(); }));
  p.run(0.5, 256, 0.0);
  p.run(0.5, 256, 0.0, false);
  CHECK(std::all_of(p.left.end() - 480, p.left.end(), [](float x) { return x == 0.0f; }));
  p.run(0.5, 256, 0.0);
  CHECK(std::any_of(p.left.end() - 480, p.left.end(), [](float x) { return std::abs(x) > 0.4f; }));

  p.hand.present = false;
  p.hand.alive = false;
  REQUIRE(soon([&] { return !p.copy.error().empty(); }));
  CHECK_FALSE(p.copy.running());
  p.hand.present = true;
  REQUIRE(soon([&] { return p.copy.running(); }));
  CHECK(p.copy.error().empty());
  CHECK(p.hand.opens == 2);
  const size_t from = p.left.size();
  p.run(0.5, 256, 0.0);
  CHECK(std::any_of(p.left.begin() + static_cast<std::ptrdiff_t>(from), p.left.end(), [](float x) { return std::abs(x) > 0.4f; }));
}

TEST_CASE("stream copy (DO.1): the main device takes a larger buffer: the copy opens again with a reserve for it, and has no gap") {
  Pair p;
  p.copy.setMain(256, true);
  p.copy.configure("{x}", kRate);
  REQUIRE(soon([&] { return p.copy.running(); }));
  p.copy.setMain(512, true);  // the same reserve does for it
  p.run(0.5, 512, 0.0);
  CHECK(p.hand.opens == 1);
  p.copy.setMain(4096, true);
  REQUIRE(soon([&] { return p.hand.opens == 2 && p.copy.running(); }));
  const size_t from = p.left.size();
  const uint64_t n0 = p.n;
  p.run(2.0, 4096, 0.0);
  size_t first = from;
  while (first < p.left.size() && p.left[first] == 0.0f) ++first;
  REQUIRE(first < p.left.size());
  bool same = true;
  for (size_t i = first; i < p.left.size(); ++i) same = same && p.left[i] == Pair::wave(static_cast<double>(n0 + (i - first)));
  CHECK(same);
  CHECK(p.copy.error().empty());
}

TEST_CASE("stream copy (DO.1): the main stream is suspended: the copy's device stops; resumed, it starts with the new sound, whole") {
  Pair p;
  p.copy.setMain(256, true);
  p.copy.configure("{x}", kRate);
  REQUIRE(soon([&] { return p.copy.running(); }));
  p.run(0.503, 256, 0.0);  // (the copy still holds the end of it)
  p.copy.setMain(256, false);
  REQUIRE(soon([&] { return !p.hand.alive; }));
  p.main += 10.0;
  p.late += 10.0;
  p.copy.setMain(256, true);
  REQUIRE(soon([&] { return p.hand.alive.load(); }));
  CHECK(p.hand.opens == 1);
  CHECK(p.hand.closes == 0);
  CHECK(p.copy.running());
  const size_t from = p.left.size();
  const uint64_t n0 = p.n;
  p.run(1.0, 256, 0.0);
  size_t first = from;
  while (first < p.left.size() && p.left[first] == 0.0f) ++first;
  REQUIRE(first < p.left.size());
  bool same = true;
  for (size_t i = first; i < p.left.size(); ++i) same = same && p.left[i] == Pair::wave(static_cast<double>(n0 + (i - first)));
  CHECK(same);  // nothing from before the suspend, no frame lost
  p.copy.setMain(256, false);
  REQUIRE(soon([&] { return !p.hand.alive; }));
  p.copy.configure({}, 0);  // off while it rests
  CHECK_FALSE(p.copy.running());
  CHECK(p.hand.closes == 1);
}
