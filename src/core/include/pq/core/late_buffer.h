#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

#include "pq/core/aligned_buffer.h"

namespace pq {

// OPT E4: an AlignedBuffer made at first use, for a tap's ring: most taps are never looked at, and a ring is 32 KiB to 300 KiB.
// make() runs off the audio thread, by whoever announces a reader, BEFORE the announcement (a release store): a writer that
// saw the reader (acquire) sees the buffer. Any number of threads may make() at once; the first one's stays.
template <class T>
class LateBuffer {
  static_assert(std::is_trivially_destructible_v<T>);

public:
  explicit LateBuffer(std::size_t n) noexcept : size_(n) {}
  ~LateBuffer() { delete made_.load(std::memory_order_relaxed); }
  LateBuffer(const LateBuffer&) = delete;
  LateBuffer& operator=(const LateBuffer&) = delete;

  // Allocates and value-initialises the elements, once. Not RT-safe.
  void make() {
    if (made_.load(std::memory_order_acquire) != nullptr) return;
    auto fresh = std::make_unique<AlignedBuffer<T>>(size_);
    AlignedBuffer<T>* none = nullptr;
    if (made_.compare_exchange_strong(none, fresh.get(), std::memory_order_acq_rel, std::memory_order_acquire)) (void)fresh.release();
  }
  bool made() const noexcept { return made_.load(std::memory_order_acquire) != nullptr; }
  // RT-safe. Only once it is made.
  T* data() noexcept { return made_.load(std::memory_order_acquire)->data(); }
  const T* data() const noexcept { return std::as_const(*made_.load(std::memory_order_acquire)).data(); }

private:
  const std::size_t size_;
  std::atomic<AlignedBuffer<T>*> made_{nullptr};
};

}  // namespace pq
