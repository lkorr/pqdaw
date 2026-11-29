#pragma once

// MT.6: a lock-free LIFO of indices in [0, capacity) (a Treiber stack with a tagged head: the tag makes a pop that
// raced with a pop + push of the same index fail its CAS, so there is no ABA). Any number of threads may push and
// pop at once; nothing allocates after reset(). The clip player's voice and history-buffer pools and the stretch
// pool's free lists use it, so the clip slots' tasks (ARCHITECTURE "2. Threads") can claim from shared pools.
// Serial-only operations (no other thread inside the stack): reset, pushBottom.

#include <atomic>
#include <cstdint>
#include <memory>

namespace pq {

class IndexStack {
public:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;

  IndexStack() = default;
  explicit IndexStack(uint32_t capacity) { reset(capacity); }
  IndexStack(const IndexStack&) = delete;
  IndexStack& operator=(const IndexStack&) = delete;

  // Non-RT (allocates), serial: empty, room for indices [0, capacity).
  void reset(uint32_t capacity) {
    next_ = std::make_unique<std::atomic<uint32_t>[]>(capacity > 0 ? capacity : 1u);
    capacity_ = capacity;
    head_.store(kNone, std::memory_order_relaxed);
    count_.store(0, std::memory_order_relaxed);
  }

  // RT-safe, any thread. `i` < capacity, not in the stack.
  void push(uint32_t i) noexcept {
    uint64_t head = head_.load(std::memory_order_relaxed);
    for (;;) {
      next_[i].store(static_cast<uint32_t>(head), std::memory_order_relaxed);
      const uint64_t want = ((head >> 32) + 1) << 32 | i;
      if (head_.compare_exchange_weak(head, want, std::memory_order_release, std::memory_order_relaxed)) break;
    }
    count_.fetch_add(1, std::memory_order_relaxed);
  }

  // RT-safe, any thread: the most recently pushed index, or kNone when empty.
  uint32_t pop() noexcept {
    uint64_t head = head_.load(std::memory_order_acquire);
    for (;;) {
      const auto idx = static_cast<uint32_t>(head);
      if (idx == kNone) return kNone;
      const uint32_t nx = next_[idx].load(std::memory_order_relaxed);
      const uint64_t want = ((head >> 32) + 1) << 32 | nx;
      if (head_.compare_exchange_weak(head, want, std::memory_order_acq_rel, std::memory_order_acquire)) {
        count_.fetch_sub(1, std::memory_order_relaxed);
        return idx;
      }
    }
  }

  // RT-safe, serial only (no other thread in the stack): `i` goes below every index in it (popped last).
  void pushBottom(uint32_t i) noexcept {
    next_[i].store(kNone, std::memory_order_relaxed);
    uint64_t head = head_.load(std::memory_order_relaxed);
    if (static_cast<uint32_t>(head) == kNone) {
      head_.store(((head >> 32) + 1) << 32 | i, std::memory_order_relaxed);
    } else {
      uint32_t t = static_cast<uint32_t>(head);
      while (next_[t].load(std::memory_order_relaxed) != kNone) t = next_[t].load(std::memory_order_relaxed);
      next_[t].store(i, std::memory_order_relaxed);
    }
    count_.fetch_add(1, std::memory_order_relaxed);
  }

  // Any thread; exact only while no other thread pushes or pops.
  uint32_t size() const noexcept {
    const int32_t n = count_.load(std::memory_order_relaxed);  // (a pop may count before the push it took)
    return n > 0 ? static_cast<uint32_t>(n) : 0u;
  }
  bool empty() const noexcept { return static_cast<uint32_t>(head_.load(std::memory_order_relaxed)) == kNone; }
  uint32_t capacity() const noexcept { return capacity_; }

private:
  std::unique_ptr<std::atomic<uint32_t>[]> next_;
  uint32_t capacity_ = 0;
  std::atomic<uint64_t> head_{kNone};  // tag << 32 | index
  std::atomic<int32_t> count_{0};
};

}  // namespace pq
