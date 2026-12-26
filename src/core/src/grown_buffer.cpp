// OPT E1: the pages of GrownBuffer (pq/core/grown_buffer.h).
#include "pq/core/grown_buffer.h"

#include <cassert>
#include <cstddef>
#include <new>

#include <windows.h>

namespace pq::detail {

namespace {
constexpr std::size_t kPage = 4096;  // (x86-64 Windows)
constexpr std::size_t pageUp(std::size_t bytes) noexcept { return (bytes + kPage - 1) & ~(kPage - 1); }
}  // namespace

void* reservePages(std::size_t bytes) {
  void* p = VirtualAlloc(nullptr, pageUp(bytes), MEM_RESERVE, PAGE_READWRITE);
  if (p == nullptr) throw std::bad_alloc();
  return p;
}

void commitPages(void* base, std::size_t from, std::size_t to) {
  const std::size_t a = pageUp(from), b = pageUp(to);  // (the page `from` lies in was committed with what is before it)
  if (a >= b) return;
  if (VirtualAlloc(static_cast<std::byte*>(base) + a, b - a, MEM_COMMIT, PAGE_READWRITE) == nullptr) throw std::bad_alloc();
}

void releasePages(void* base) noexcept {
  [[maybe_unused]] const BOOL ok = VirtualFree(base, 0, MEM_RELEASE);
  assert(ok);
}

}  // namespace pq::detail
