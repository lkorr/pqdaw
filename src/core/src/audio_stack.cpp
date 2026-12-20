// SW.J8: audio-thread stacks committed and resident up front (pq/core/audio_stack.h).
#include "pq/core/audio_stack.h"

#include <algorithm>

#include <malloc.h>
#include <windows.h>

namespace pq {

namespace {
thread_local bool tAudioStackReady = false;  // constant-initialised (no TLS init guard)
}  // namespace

__declspec(noinline) size_t prefaultStack(size_t bytes) noexcept {
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);  // (reads the TEB: no syscall)
  volatile char here = 0;
  const auto sp = reinterpret_cast<uintptr_t>(&here);
  if (sp <= low + kStackReserveKeep + kStackPageBytes) return 0;
  bytes = std::min(bytes, static_cast<size_t>(sp - low - kStackReserveKeep - kStackPageBytes));
  bytes &= ~(kStackPageBytes - 1);
  if (bytes == 0) return 0;
  // _alloca's __chkstk probes the pages top down (committing them through the guard page in order); the writes make
  // each one a private resident page (a probe is a read).
  auto* p = static_cast<volatile char*>(_alloca(bytes));
  for (size_t off = bytes; off >= kStackPageBytes;) {
    off -= kStackPageBytes;
    p[off] = 0;
  }
  return bytes;
}

bool ensureAudioStack() noexcept {  // RT-safe after the thread's first call
  if (tAudioStackReady) [[likely]] return false;
  tAudioStackReady = true;
  prefaultStack(kAudioStackBytes);
  return true;
}

void resetAudioStackForTests() noexcept { tAudioStackReady = false; }

}  // namespace pq
