#pragma once

#include <cstddef>
#include <cstdint>

// SW.J8 (ARCHITECTURE "2. Threads" → "Audio-thread stacks"): every audio thread has kAudioStackBytes of stack below
// its engine entry committed AND resident before its first block, so nothing the engine runs (JIT stage functions with
// stack probes, dsp kernels, the engine's own call depth) page-faults on the stack. Without it a thread's stack grows a
// page at a time through its guard page, and the first block that goes one page deeper takes a page fault (a kernel
// transition plus a zeroed page: microseconds, unbounded under memory pressure) on the audio thread.
// - Audio workers (pq::engine::AudioWorkers) are created with kAudioThreadStackCommit committed and call prefaultStack
//   at start.
// - Threads that are not ours (the ASIO driver's callback thread; WASAPI's, the null device's and the offline render's
//   are ours but enter the same way) call ensureAudioStack() on every engine entry (Engine::process): the first call on a
//   thread pre-faults the stack (the one allowed one-time cost, the thread's first block), later calls are a TLS load
//   and a branch.
// - The JIT bounds what it may use of it: a stage code chain deeper than jit::kMaxStackBytes (half of this) is never
//   linked (pq/jit/compiler.h), which leaves the other half for the engine's frames above the stage function and the
//   dsp kernels below it (measured: tests/jit "stack bound", tests/core "audio stack").
// What this cannot rule out: the OS trimming the process's working set under memory pressure (any page, code or data,
// may then fault again).

namespace pq {

inline constexpr size_t kStackPageBytes = 4096;
inline constexpr size_t kAudioStackBytes = 256 * 1024;  // pre-faulted below the engine entry on every audio thread
// The commit of an audio worker's stack (CreateThread's commit size): the pre-faulted region plus the thread's frames
// above it (the CRT's thread start, workerMain).
inline constexpr size_t kAudioThreadStackCommit = kAudioStackBytes + 64 * 1024;
// Never pre-faulted: the bottom of the thread's reserve kept free for the guard page and stack-overflow handling.
inline constexpr size_t kStackReserveKeep = 64 * 1024;

// Not RT (page faults: that is its job). Writes one byte in every page of the `bytes` below the caller's frame, top
// down (guard-page growth commits them in order), clamped to the thread's reserve less kStackReserveKeep. Returns the
// bytes it touched.
size_t prefaultStack(size_t bytes = kAudioStackBytes) noexcept;

// RT-safe after the first call on a thread (a thread_local flag); the first call pre-faults kAudioStackBytes (the
// thread's first block pays it once). Returns true if this call pre-faulted.
bool ensureAudioStack() noexcept;

// Tests: forget that this thread pre-faulted (the next ensureAudioStack touches again).
void resetAudioStackForTests() noexcept;

}  // namespace pq
