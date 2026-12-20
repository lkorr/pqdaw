#pragma once

// Allocation trap (T0.3). Catches heap allocation and free on threads marked realtime by pq::RtScope.
//
// How it is wired:
// - The replacement global operator new/delete (every replaceable overload: plain, array, nothrow,
//   sized, aligned, and their combinations) live in the CMake OBJECT library `pq_alloc_trap`.
//   `pq_add_test` links it into every test executable in every preset. `pq_add_executable` links it into
//   apps only when the CMake option PQ_ALLOC_TRAP_IN_APPS is ON (default: ON for dev, OFF for release),
//   so release apps use the CRT's operator new/delete untouched: zero overhead.
// - The bookkeeping below (violation counter, handler, expectation scopes) lives in pq_core so code can
//   query it whether or not the operators are linked; installed() says whether they are.
//
// Locks, waits, syscalls and the raw heap (SW.B4): test executables also link `pq_sys_trap`
// (trap/sys_trap_hooks.cpp), which patches the main image's import table at start-up so that the Win32 lock / wait /
// file / heap / virtual-memory / event entry points (the list is in that file; malloc and free reach HeapAlloc /
// HeapFree, so the CRT's malloc family is covered there) report an Op::Call violation when called inside an RtScope.
// The documented exception, AudioWorkers::run's WakeByAddressSingle, is not hooked; a call the RT path makes by
// design (a parked worker's WaitOnAddress) runs under RtTrapSuspend. Not caught: calls through GetProcAddress
// pointers, calls made inside other modules (system DLLs, plugins), and the OS's own work. Release apps link neither.
//
// On a violation, the operator still performs the allocation/free (so a test can keep running) and
// calls the handler. Default handler: print the violation and a symbolised stack trace to stderr, then
// std::abort(). Test executables install a handler that fails the current doctest case instead.

#include <cstddef>
#include <cstdint>
#include <utility>

#include "pq/core/rt_scope.h"

namespace pq::alloc_trap {

enum class Op : uint8_t { New, Delete, Call };  // Call: a hooked lock / wait / syscall / heap API (SW.B4)

struct Violation {
  Op op = Op::New;
  std::size_t size = 0;   // requested bytes for New; size passed to sized delete, or 0 if unknown
  std::size_t align = 0;  // alignment for aligned overloads, 0 for the default alignment
  void* ptr = nullptr;    // freed pointer for Delete, nullptr for New (the call has not returned yet)
  uint32_t threadId = 0;  // OS thread id of the offending thread
  const char* api = nullptr;  // Op::Call: the hooked function's name (static storage)
  static constexpr int kFrames = 6;
  void* frames[kFrames] = {};  // Op::Call: return addresses, frames[0] = the call site of the API (0-terminated)
};

// Called on the offending thread with the trap suspended (it may allocate, print, or abort).
using Handler = void (*)(const Violation&) noexcept;

// True when this binary links the replacement operators (pq_alloc_trap).
bool installed() noexcept;

// Replaces the handler; nullptr restores the default (print stack trace, abort). Returns the previous one.
Handler setHandler(Handler h) noexcept;

// Total violations reported in this process, including expected ones.
uint64_t violationCount() noexcept;

// SW.B4: Op::Call violations reported in this process (a subset of violationCount()), and the first one (false: none).
uint64_t callViolationCount() noexcept;
bool firstCallViolation(Violation& out) noexcept;
// True when this binary links the lock / wait / syscall hooks (pq_sys_trap) and they patched at least one import.
bool callsTrapped() noexcept;

// Writes a one-line description of v into buf (NUL-terminated, truncated to n bytes). For Op::Call the call site is
// symbolised (DbgHelp: not RT-safe; a handler runs with the trap suspended).
void describe(const Violation& v, char* buf, std::size_t n) noexcept;

// While alive, violations on the constructing thread are counted here instead of going to the handler.
// This is how tests check that a block did, or did not, allocate. Nestable (the innermost one counts).
class ExpectViolations {
public:
  ExpectViolations() noexcept;
  ~ExpectViolations() noexcept;
  ExpectViolations(const ExpectViolations&) = delete;
  ExpectViolations& operator=(const ExpectViolations&) = delete;

  uint64_t count() const noexcept { return count_; }
  // SW.B4: of count(), the heap allocations / frees through operator new / delete or rtHeap (Op::New / Op::Delete).
  uint64_t allocations() const noexcept { return allocations_; }
  // The most recent violation counted here (meaningful when count() > 0).
  const Violation& last() const noexcept { return last_; }

private:
  friend void reportViolation(const Violation&) noexcept;
  uint64_t count_ = 0;
  uint64_t allocations_ = 0;
  Violation last_{};
  ExpectViolations* outer_ = nullptr;
};

// Runs f() inside an RtScope and returns how many allocations/frees it made through operator new/delete, plus (test
// executables, SW.B4) the hooked lock / wait / syscall / raw-heap calls.
// Usage in tests:  CHECK(pq::alloc_trap::countRtViolations([&] { ring.tryPush(x); }) == 0);
template <class F>
uint64_t countRtViolations(F&& f) {
  ExpectViolations expect;
  {
    RtScope rt;
    std::forward<F>(f)();
  }
  return expect.count();
}

// SW.B4: as countRtViolations, but only allocations / frees (Op::Call not counted): for code that runs on a non-audio
// worker which may lock by design (an analysis worker's mutex) but must not allocate.
template <class F>
uint64_t countRtAllocations(F&& f) {
  ExpectViolations expect;
  {
    RtScope rt;
    std::forward<F>(f)();
  }
  return expect.allocations();
}

// Entry point for the replacement operators: records v and dispatches it. Not for general use.
void reportViolation(const Violation& v) noexcept;

// A poisoning deleter for use-after-free tests (T3.17-fix1, M3 review C1). While one is alive (process-wide, every
// thread), every block freed through the replacement operator delete is overwritten with kPoisonByte and kept
// allocated ("quarantined": no later allocation can reuse it), so a read of freed memory deterministically sees
// 0xDDDD… (a non-null pointer, a huge size, a NaN) instead of whatever was there or whatever reused it. Up to
// kQuarantineBlocks blocks are kept (later ones are poisoned and freed); the destructor frees them. Requires
// installed() (test executables); a no-op otherwise. Not nestable.
class PoisonFrees {
public:
  static constexpr unsigned char kPoisonByte = 0xDD;
  static constexpr std::size_t kQuarantineBlocks = 1u << 16;
  PoisonFrees() noexcept;
  ~PoisonFrees() noexcept;
  PoisonFrees(const PoisonFrees&) = delete;
  PoisonFrees& operator=(const PoisonFrees&) = delete;
  // Blocks freed (poisoned) while this scope was alive.
  static uint64_t poisoned() noexcept;
};

namespace detail {
// Called once by pq_alloc_trap's static initialiser.
void markInstalled() noexcept;
// Called by pq_sys_trap's static initialiser with the number of import entries it patched.
void markCallsTrapped(uint32_t patched) noexcept;
// Called by the replacement operator delete for a non-null block before it frees it. True: the block was poisoned
// and quarantined (do not free it). size 0 = unknown (unsized delete: the CRT's block size is used).
bool poisonFree(void* p, std::size_t size, std::size_t align) noexcept;
}  // namespace detail

}  // namespace pq::alloc_trap
