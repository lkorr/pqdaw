#include <doctest/doctest.h>

#include <cstdint>
#include <new>
#include <numeric>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "pq/core/alloc_trap.h"
#include "pq/core/aligned_buffer.h"
#include "pq/core/grown_buffer.h"
#include "pq/core/late_buffer.h"

namespace {
struct alignas(128) Wide {
  float v[32];
};
int gCount = 0;
struct Counted {
  Counted() { ++gCount; }
  ~Counted() { --gCount; }
};
}  // namespace

TEST_CASE("aligned buffer: alignment, zero-init, access") {
  pq::AlignedBuffer<float> b(1000);
  CHECK(b.size() == 1000);
  CHECK(reinterpret_cast<uintptr_t>(b.data()) % 64 == 0);
  CHECK(std::accumulate(b.begin(), b.end(), 0.0f) == 0.0f);
  for (std::size_t i = 0; i < b.size(); ++i) b[i] = static_cast<float>(i);
  CHECK(b[999] == 999.0f);
  CHECK(b.span().size() == 1000);

  pq::AlignedBuffer<Wide> w(3);
  CHECK(reinterpret_cast<uintptr_t>(w.data()) % 128 == 0);
  CHECK(pq::AlignedBuffer<Wide>::kAlignment == 128);

  pq::AlignedBuffer<int> empty;
  CHECK(empty.empty());
  CHECK(empty.data() == nullptr);
}

TEST_CASE("aligned buffer: move transfers ownership; destructors run once") {
  gCount = 0;
  {
    pq::AlignedBuffer<Counted> a(5);
    CHECK(gCount == 5);
    pq::AlignedBuffer<Counted> b(std::move(a));
    CHECK(a.empty());
    CHECK(b.size() == 5);
    pq::AlignedBuffer<Counted> c(2);
    CHECK(gCount == 7);
    c = std::move(b);
    CHECK(gCount == 5);
  }
  CHECK(gCount == 0);
}

TEST_CASE("aligned buffer: element access does not allocate; construction does (RtScope)") {
  pq::AlignedBuffer<double> b(64);
  double sum = 0;
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (auto& x : b) x = 1.0;
          for (std::size_t i = 0; i < b.size(); ++i) sum += b[i];
        }) == 0);
  CHECK(sum == 64.0);
  // Constructing one on the RT path is exactly what the trap must catch.
  CHECK(pq::alloc_trap::countRtViolations([] { pq::AlignedBuffer<float> tmp(16); }) == 2);
}

TEST_CASE("OPT E1 grown buffer: memory only for what was grown, the address and the old values stay, new elements are made") {
  struct Item {
    uint64_t a = 7;
    uint64_t b = 9;
  };
  constexpr std::size_t kCap = std::size_t{1} << 20;  // 16 MiB of addresses
  pq::GrownBuffer<Item> g(kCap);
  auto committed = [&] {  // bytes of the buffer that are memory
    std::size_t bytes = 0;
    const char* const begin = reinterpret_cast<const char*>(g.data());
    for (const char* p = begin; p < begin + kCap * sizeof(Item);) {
      MEMORY_BASIC_INFORMATION mi{};
      REQUIRE(VirtualQuery(p, &mi, sizeof(mi)) != 0);
      if (mi.State == MEM_COMMIT) bytes += mi.RegionSize;
      p = static_cast<const char*>(mi.BaseAddress) + mi.RegionSize;
    }
    return bytes;
  };
  Item* const at = g.data();
  CHECK(at != nullptr);
  CHECK(g.size() == 0);
  CHECK(committed() == 0);
  g.grow(3);
  CHECK(committed() == 4096);
  at[2].a = 42;
  g.grow(3);
  g.grow(2);  // never shrinks
  CHECK(g.size() == 3);
  g.grow(300);  // 4800 bytes: into the next page
  CHECK(committed() == 8192);
  g.grow(100000);
  CHECK(g.data() == at);
  CHECK(at[2].a == 42);
  bool made = true;
  for (std::size_t i = 3; i < 100000; ++i) made = made && at[i].a == 7 && at[i].b == 9;
  CHECK(made);
  CHECK(committed() == (100000 * sizeof(Item) + 4095) / 4096 * 4096);
  CHECK_THROWS_AS(g.grow(kCap + 1), std::bad_alloc);
  CHECK(pq::alloc_trap::countRtViolations([&] { g.data()[5].a = 1; }) == 0);

  pq::GrownBuffer<Item> moved(std::move(g));
  CHECK(moved.data() == at);
  CHECK(moved.size() == 100000);
  g = pq::GrownBuffer<Item>(8);
  CHECK(g.capacity() == 8);
}

TEST_CASE("OPT E4 late buffer: nothing until it is made; one buffer, however many make it at once") {
  pq::LateBuffer<float> b(5000);
  CHECK_FALSE(b.made());
  std::vector<std::thread> threads;
  std::vector<float*> seen(4);
  for (std::size_t t = 0; t < seen.size(); ++t)
    threads.emplace_back([&b, &seen, t] {
      b.make();
      seen[t] = b.data();
    });
  for (std::thread& t : threads) t.join();
  REQUIRE(b.made());
  for (const float* p : seen) CHECK(p == b.data());
  CHECK(std::accumulate(b.data(), b.data() + 5000, 0.0f) == 0.0f);
}
