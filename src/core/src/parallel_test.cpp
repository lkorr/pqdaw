// MT.5: the test builds' parallel default (pq/core/parallel_test.h).
#include "pq/core/parallel_test.h"

#include <atomic>

namespace pq {
namespace {
std::atomic<const ParallelTestDefault*> gDefault{nullptr};
std::atomic<uint64_t> gSeed{0};
}  // namespace

const ParallelTestDefault* parallelTestDefault() noexcept { return gDefault.load(std::memory_order_acquire); }

const ParallelTestDefault* setParallelTestDefault(const ParallelTestDefault* d) noexcept {
  return gDefault.exchange(d, std::memory_order_acq_rel);
}

uint64_t nextParallelTestSeed() noexcept {
  const uint64_t k = gSeed.fetch_add(1, std::memory_order_relaxed) + 1;
  return (k * 0x9E3779B97F4A7C15ull) | 1u;
}

}  // namespace pq
