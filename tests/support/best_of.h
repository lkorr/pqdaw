#pragma once

// Limits on time in the default tier, where other builds and tests run beside them. The clock also counts what the machine does
// meanwhile, and that only ever adds: a run over the limit may be the machine's, so it is taken again, up to `runs` times. Few: near the
// limit every further run is another chance for code that has become slower. How many it took is printed when it was more than one.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>

namespace pq::test_support {

template <class F>
double msOf(F&& work) {
  const auto t0 = std::chrono::steady_clock::now();
  work();
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// The shortest of the runs taken, ms. `measure` does the whole work anew and returns its ms. Without PQ_OPTIMIZED the limits are not
// checked: one run.
template <class F>
double bestOf(double limitMs, int runs, F&& measure) {
#ifndef PQ_OPTIMIZED
  runs = 1;
#endif
  double best = std::numeric_limits<double>::infinity();
  int taken = 0;
  while (taken < runs) {
    if (taken > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));  // (a fresh time slice, and another moment of the load)
    best = std::min(best, measure());
    ++taken;
    if (best < limitMs) break;
  }
  if (taken > 1) MESSAGE("limit " << limitMs << " ms: " << taken << " of at most " << runs << " runs taken, best " << best << " ms");
  return best;
}

}  // namespace pq::test_support
