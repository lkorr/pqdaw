#pragma once

// MT.5 (ARCHITECTURE "2. Threads", the integration contract 6): the test builds' parallel default. Every test
// executable's main (tests/doctest_main.cpp) installs one before any test runs; the app never does, so in the app
// parallelTestDefault() is null and nothing below changes behaviour (a pointer read when an engine, a program or a
// device pool is made: never on the audio thread).
//
// While one is installed, every engine-level render runs every block on a chaos pool: engine::Engine (its offline
// pool and its device stand-in pool), engine::ProjectProgram (a program nobody gives a pool) and app::AudioOutput
// (the device pool) made with the ship defaults use `threads` threads, a random ready order (a fresh
// nextParallelTestSeed() per pool) with 0 … chaosMaxDelayMicros injected before each task, and a parallel threshold
// of 0. Every existing golden, hash or expected-value check is then an oracle of the parallel path against its
// serially recorded expectation. A test that needs the ship behaviour (the threshold's gate, a serial reference)
// either sets the fields explicitly (threads = 1, its own chaosSeed, parallelMinMicros other than the default) or
// scopes the default off (ScopedParallelTestDefault off(nullptr)).

#include <cstdint>

namespace pq {

struct ParallelTestDefault {
  uint32_t threads = 2;               // audio threads per pool, the caller included
  uint32_t chaosMaxDelayMicros = 20;  // injected before each task (MT.6: the test main sets 0 outside the engine exes)
};

// Non-RT: the installed default, or null.
const ParallelTestDefault* parallelTestDefault() noexcept;
// Non-RT, between tests (the test main, a scoped override): installs `d` (null: none); returns the previous one.
const ParallelTestDefault* setParallelTestDefault(const ParallelTestDefault* d) noexcept;
// Non-RT: a fresh chaos seed (never 0) for the next pool made under the default.
uint64_t nextParallelTestSeed() noexcept;

class ScopedParallelTestDefault {
public:
  explicit ScopedParallelTestDefault(const ParallelTestDefault* d) noexcept : prev_(setParallelTestDefault(d)) {}
  ~ScopedParallelTestDefault() { setParallelTestDefault(prev_); }
  ScopedParallelTestDefault(const ScopedParallelTestDefault&) = delete;
  ScopedParallelTestDefault& operator=(const ScopedParallelTestDefault&) = delete;

private:
  const ParallelTestDefault* prev_;
};

}  // namespace pq
