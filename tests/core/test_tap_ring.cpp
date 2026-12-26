// TapRing (pq/core/tap_ring.h, T4.6): the analysis tap the audio thread writes into.

#include <doctest/doctest.h>

#include <atomic>
#include <thread>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/core/tap_ring.h"

using pq::TapRing;
using pq::alloc_trap::countRtViolations;

TEST_CASE("tap ring: without a reader the writer does nothing") {
  TapRing tap(2, 1024, 256);
  std::vector<float> l(100, 1.0f), r(100, 2.0f);
  const float* ch[2] = {l.data(), r.data()};
  tap.write(ch, 2, 100);
  CHECK(tap.written() == 0);
  tap.addReader();
  tap.write(ch, 2, 100);
  CHECK(tap.written() == 100);
  tap.removeReader();
  tap.write(ch, 2, 100);
  CHECK(tap.written() == 100);
}

TEST_CASE("tap ring: frames come back in order across the wrap, channels planar, a mono source fills both") {
  TapRing tap(2, 64, 16);
  tap.addReader();
  std::vector<float> a(40), b(40);
  for (int i = 0; i < 40; ++i) {
    a[i] = static_cast<float>(i);
    b[i] = static_cast<float>(-i);
  }
  const float* ch[2] = {a.data(), b.data()};
  tap.write(ch, 2, 40);  // split into chunks of ≤ 16
  for (int i = 0; i < 40; ++i) {
    a[i] = static_cast<float>(40 + i);
    b[i] = static_cast<float>(-40 - i);
  }
  tap.write(ch, 2, 40);  // wraps (80 > 64)
  CHECK(tap.written() == 80);
  CHECK(tap.oldestReadable() == 80 - (64 - 16));
  std::vector<float> out(30);
  REQUIRE(tap.read(0, 50, 30, out.data()) == 30);
  for (int i = 0; i < 30; ++i) CHECK(out[i] == static_cast<float>(50 + i));
  REQUIRE(tap.read(1, 50, 30, out.data()) == 30);
  for (int i = 0; i < 30; ++i) CHECK(out[i] == static_cast<float>(-50 - i));
  // Overwritten frames and frames not written yet.
  CHECK(tap.read(0, 10, 10, out.data()) == 0);
  CHECK(tap.read(0, 75, 10, out.data()) == 5);
  CHECK(tap.read(0, 80, 10, out.data()) == 0);
  // Mono source into a stereo tap.
  const float* mono[1] = {a.data()};
  tap.write(mono, 1, 4);
  REQUIRE(tap.read(1, 80, 4, out.data()) == 4);
  CHECK(out[0] == 40.0f);
  CHECK(out[3] == 43.0f);
}

TEST_CASE("tap ring: the write is RT-safe (RtScope)") {
  TapRing tap(2, 4096, 1024);
  std::vector<float> l(3000, 0.5f), r(3000, -0.5f);
  const float* ch[2] = {l.data(), r.data()};
  CHECK(countRtViolations([&] { tap.write(ch, 2, 3000); }) == 0);  // no reader: one load
  tap.addReader();
  CHECK(countRtViolations([&] {
          for (int i = 0; i < 10; ++i) tap.write(ch, 2, 3000);
        }) == 0);
  CHECK(tap.written() == 30000);
  TapRing row(2, 4096, 1024);
  row.addReader();
  CHECK(countRtViolations([&] {
          for (int i = 0; i < 10; ++i) row.writeInRow(ch, 2, 3000);
        }) == 0);
  CHECK(row.written() == 30000);
}

TEST_CASE("tap ring: a concurrent reader never accepts a torn frame") {
  // The writer writes blocks whose every sample is the block's sequence number; a reader that accepts a window must
  // see consecutive blocks only (each value v followed by v or v + 1).
  constexpr uint32_t kBlock = 64;
  bool inRow = false;    // VS.1: the count published by a plain store
  uint32_t chunks = 1;   // of maxWriteFrames, in one call
  SUBCASE("write") {}
  SUBCASE("write, several chunks a call") { chunks = 4; }
  SUBCASE("writeInRow") { inRow = true; }
  SUBCASE("writeInRow, several chunks a call") {
    inRow = true;
    chunks = 4;
  }
  TapRing tap(1, 1024, kBlock);
  tap.addReader();
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    std::vector<float> blk(chunks * kBlock);
    for (uint32_t s = 0; s < 200000 && !stop.load(); s += chunks) {
      for (uint32_t i = 0; i < chunks * kBlock; ++i) blk[i] = static_cast<float>(s + i / kBlock);
      const float* ch[1] = {blk.data()};
      if (inRow) tap.writeInRow(ch, 1, chunks * kBlock);
      else tap.write(ch, 1, chunks * kBlock);
    }
    stop = true;
  });
  std::vector<float> out(256);
  uint64_t accepted = 0;
  bool bad = false;
  while (!stop.load()) {
    const uint64_t from = tap.oldestReadable();
    const uint32_t got = tap.read(0, from, 256, out.data());
    if (got == 0) continue;
    ++accepted;
    for (uint32_t i = 1; i < got; ++i)
      if (!(out[i] == out[i - 1] || out[i] == out[i - 1] + 1.0f)) bad = true;
    // Frame f holds block f / kBlock.
    if (out[0] != static_cast<float>(from / kBlock)) bad = true;
  }
  writer.join();
  CHECK_FALSE(bad);
  CHECK(accepted > 0);
}

TEST_CASE("BR22.F tap activity: a looked-at tap reports movement, a slow ramp too; a constant or an unlooked tap does not; "
          "hold goes on at the last value") {
  using pq::TapActivity;
  using pq::TapLook;
  auto act = std::make_shared<TapActivity>();
  uint32_t hooks = 0;
  act->setHook([](void* n) { ++*static_cast<uint32_t*>(n); }, &hooks);
  TapRing tap(2, 1024, 64, act);
  std::vector<float> a(64, 0.0f), b(64, 0.5f);
  const float* ch[2] = {a.data(), b.data()};
  auto write = [&] {
    pq::RtScope rt;
    tap.write(ch, 2, 64);
    return act->take();
  };
  CHECK_FALSE(write().looked);  // no reader
  tap.addReader();
  CHECK(hooks == 1);
  CHECK(act->arrivals() == 1);
  CHECK(write().moved);  // 0 -> 0.5
  TapActivity::Seen s = write();
  CHECK(s.looked);
  CHECK_FALSE(s.moved);
  bool ramp = false;  // 1e-6 a block: unseen in one, seen in twenty
  for (int i = 0; i < 20; ++i) {
    for (float& x : a) x += 1e-6f;
    ramp = write().moved || ramp;
  }
  CHECK(ramp);
  for (uint32_t f = 0; f < TapLook::kLookFrames; f += 64) (void)write();
  a[3] = 1.0f;
  s = write();  // moving, but nobody has looked for a second
  CHECK_FALSE(s.looked);
  CHECK_FALSE(s.moved);
  tap.look();
  CHECK(write().looked);
  {
    pq::RtScope rt;
    tap.hold(100);
  }
  float x[2] = {};
  REQUIRE(tap.read(1, tap.written() - 2, 2, x) == 2);
  CHECK(x[1] == 0.5f);
  for (uint32_t i = 0; i < 64; ++i) b[i] = 0.5f + 0.001f * static_cast<float>(i);  // cut off in motion: no value stands
  (void)write();
  tap.hold(64);
  REQUIRE(tap.read(1, tap.written() - 64, 2, x) == 2);
  CHECK(x[0] == 0.0f);
  tap.removeReader();
  const uint64_t w = tap.written();
  tap.hold(64);
  CHECK(tap.written() == w);
}

TEST_CASE("AQ.8 tap ring: asked for, it is written for kLeaseFrames, then nobody wants it; an ask says whether what it holds "
          "is old; a refresh is an arrival without a wake") {
  TapRing tap(1, 1024, 64);
  std::vector<float> a(64, 0.25f);
  const float* ch[1] = {a.data()};
  auto write = [&] {
    pq::RtScope rt;
    tap.write(ch, 1, 64);
  };
  write();
  CHECK_FALSE(tap.wanted());
  CHECK(tap.written() == 0);
  CHECK(tap.ask());  // nobody wanted it
  CHECK(tap.wanted());
  CHECK_FALSE(tap.ask());
  for (uint32_t f = 0; f < TapRing::kLeaseFrames; f += 64) write();
  CHECK_FALSE(tap.wanted());
  const uint64_t w = tap.written();
  CHECK(w == TapRing::kLeaseFrames);
  write();
  CHECK(tap.written() == w);
  // Asked again and again (a view that draws): written without a gap.
  CHECK(tap.ask());
  for (int i = 0; i < 100; ++i) {
    for (int k = 0; k < 13; ++k) write();
    CHECK_FALSE(tap.ask());
  }
  CHECK(tap.written() == w + 100 * 13 * 64);
  // A source that is skipped counts down too, and goes on at the value that stands.
  for (uint32_t f = 0; f < TapRing::kLeaseFrames; f += 256) {
    pq::RtScope rt;
    tap.hold(256);
  }
  CHECK_FALSE(tap.wanted());
  float x = 0.0f;
  REQUIRE(tap.read(0, tap.written() - 1, 1, &x) == 1);
  CHECK(x == 0.25f);
  // A reader wants it all the time: an ask beside one is no news.
  tap.addReader();
  CHECK_FALSE(tap.ask());
  tap.removeReader();
  pq::TapActivity act;
  uint32_t wakes = 0;
  act.setHook([](void* n) { ++*static_cast<uint32_t*>(n); }, &wakes);
  act.refresh();
  CHECK(act.arrivals() == 1);
  CHECK(wakes == 0);
}

TEST_CASE("OPT E4 tap ring: no memory for the ring before a reader or an ask; a writer that runs meanwhile takes it up") {
  TapRing asked(1, 1024, 64);
  CHECK_FALSE(asked.allocated());
  CHECK(asked.ask());
  CHECK(asked.allocated());

  TapRing tap(2, 1024, 64);
  std::vector<float> a(64, 0.25f), b(64, -0.5f);
  const float* ch[2] = {a.data(), b.data()};
  tap.write(ch, 2, 64);
  tap.hold(64);
  float x[64] = {};
  CHECK(tap.read(0, 0, 64, x) == 0);
  CHECK_FALSE(tap.allocated());
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> violations{0};
  std::thread writer([&] {
    while (!stop.load()) violations += countRtViolations([&] { tap.write(ch, 2, 64); });
  });
  tap.addReader();
  while (tap.written() < 640) std::this_thread::yield();
  stop = true;
  writer.join();
  CHECK(violations.load() == 0);
  CHECK(tap.allocated());
  REQUIRE(tap.read(1, tap.written() - 64, 64, x) == 64);
  CHECK(x[0] == -0.5f);
  CHECK(x[63] == -0.5f);
  tap.removeReader();
  CHECK(tap.allocated());  // it stays: the writer may be in the middle of a write
}
