#pragma once

#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

namespace pq {

namespace detail {
void* reservePages(std::size_t bytes);                                // address space only; throws std::bad_alloc
void commitPages(void* base, std::size_t from, std::size_t to);      // the whole pages over [from, to); throws std::bad_alloc
void releasePages(void* base) noexcept;
}  // namespace detail

// An array that grows without moving (OPT E1): the address range for `capacity` elements is reserved at once, memory is
// taken for the first size() of them only. For storage with one entry per track / lane / slot, sized for the most there can
// be, of which a song uses a few per cent.
// Hand-over: grow() runs off the audio thread, BEFORE the image that makes the audio thread use the new elements goes out
// (the release of the image's pointer publishes them). It constructs every new element, so each of their pages is resident by
// then: the audio thread neither commits a page nor meets one for the first time. The elements there already are not touched
// (the audio thread may be using them). Never shrinks. One growing thread at a time.
template <class T>
class GrownBuffer {
  static_assert(std::is_trivially_destructible_v<T>, "GrownBuffer runs no destructors");
  static_assert(alignof(T) <= 4096 && sizeof(T) <= 4096, "GrownBuffer: an element per page at least (constructing it touches the page)");

public:
  GrownBuffer() noexcept = default;
  explicit GrownBuffer(std::size_t capacity) : capacity_(capacity) {
    if (capacity != 0) data_ = static_cast<T*>(detail::reservePages(capacity * sizeof(T)));
  }
  ~GrownBuffer() { release(); }
  GrownBuffer(GrownBuffer&& o) noexcept
      : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)), capacity_(std::exchange(o.capacity_, 0)) {}
  GrownBuffer& operator=(GrownBuffer&& o) noexcept {
    if (this != &o) {
      release();
      data_ = std::exchange(o.data_, nullptr);
      size_ = std::exchange(o.size_, 0);
      capacity_ = std::exchange(o.capacity_, 0);
    }
    return *this;
  }
  GrownBuffer(const GrownBuffer&) = delete;
  GrownBuffer& operator=(const GrownBuffer&) = delete;

  // Not RT-safe. At least `n` elements (≤ capacity()), the new ones value-initialised.
  void grow(std::size_t n) {
    if (n > capacity_) throw std::bad_alloc();
    if (n <= size_) return;
    detail::commitPages(data_, size_ * sizeof(T), n * sizeof(T));
    for (std::size_t i = size_; i < n; ++i) ::new (static_cast<void*>(data_ + i)) T();
    size_ = n;
  }

  // RT-safe: fixed for the buffer's whole life. Only elements a grow() made may be read or written.
  T* data() noexcept { return data_; }
  const T* data() const noexcept { return data_; }
  std::size_t capacity() const noexcept { return capacity_; }
  std::size_t size() const noexcept { return size_; }  // the growing thread's

private:
  void release() noexcept {
    if (data_ != nullptr) detail::releasePages(data_);
    data_ = nullptr;
  }
  T* data_ = nullptr;
  std::size_t size_ = 0, capacity_ = 0;
};

}  // namespace pq
