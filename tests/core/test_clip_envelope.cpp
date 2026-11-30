// SW.2 (SW-B-11): ClipEnvelopeRun (pq/core/clip_envelope.h) against the exact law clipEnvelopeShape: every window kind
// (exponential and linear fades, equal-power and linear crossfades), runs that contain several windows, runs refused
// where an edge splits them, and no allocation.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>

#include "pq/core/alloc_trap.h"
#include "pq/core/clip_envelope.h"

namespace {

struct Env {
  int64_t bodyStart = 0, bodyEnd = 0, inEnd = 0, outStart = 0;
  double inCurve = 0, outCurve = 0;
  int64_t xinStart = 0, xinEnd = 0, xoutStart = 0, xoutEnd = 0;
  bool xinLinear = false, xoutLinear = false;
};

}  // namespace

TEST_CASE("clip envelope (SW.2): a run's recurrences follow the exact law within 1e-6, and refuse a split run") {
  std::mt19937 rng(7);
  std::uniform_real_distribution<double> curve(-1.0, 1.0);
  double worst = 0;
  uint64_t runs = 0, refused = 0, violations = 0;
  for (int k = 0; k < 400; ++k) {
    Env e;
    e.bodyStart = static_cast<int64_t>(rng() % 1000);
    e.bodyEnd = e.bodyStart + 2000 + static_cast<int64_t>(rng() % 2000000);
    const int64_t len = e.bodyEnd - e.bodyStart;
    e.inEnd = e.bodyStart + static_cast<int64_t>(rng() % static_cast<uint32_t>(len / 2));
    e.outStart = e.bodyEnd - static_cast<int64_t>(rng() % static_cast<uint32_t>(len / 2));
    e.inCurve = k % 5 == 0 ? 0.0 : curve(rng);
    e.outCurve = k % 7 == 0 ? 0.0 : curve(rng);
    if (k % 2 == 0) {
      e.xinStart = e.bodyStart - 300, e.xinEnd = e.bodyStart + static_cast<int64_t>(rng() % 5000) + 1;
      e.xoutEnd = e.bodyEnd + 300, e.xoutStart = e.bodyEnd - static_cast<int64_t>(rng() % 5000) - 1;
      e.xinLinear = k % 4 == 0, e.xoutLinear = k % 8 == 2;
    }
    for (int r = 0; r < 50; ++r) {
      const uint32_t n = 1 + rng() % 64;
      const int64_t t0 = e.bodyStart - 400 + static_cast<int64_t>(rng() % static_cast<uint32_t>(len + 800));
      pq::ClipEnvelopeRun run;
      bool ok = false;
      float got[64];
      violations += pq::alloc_trap::countRtViolations([&] {
        ok = run.begin(e, t0, n);
        if (ok)
          for (uint32_t i = 0; i < n; ++i) got[i] = run.next();
      });
      if (!ok) {
        ++refused;
        // A window edge strictly inside the run.
        bool split = false;
        for (auto [a, b] : {std::pair{e.bodyStart, e.inEnd}, std::pair{e.outStart, e.bodyEnd}, std::pair{e.xinStart, e.xinEnd},
                            std::pair{e.xoutStart, e.xoutEnd}})
          split = split || (a < b && t0 + n > a && b > t0 && (a > t0 || b < t0 + n));
        CHECK(split);
        continue;
      }
      ++runs;
      for (uint32_t i = 0; i < n; ++i) {
        const double want = pq::clipEnvelopeShape(e, t0 + static_cast<int64_t>(i), 0.5);
        worst = std::max(worst, std::abs(static_cast<double>(got[i]) - want));
      }
    }
  }
  MESSAGE(runs << " runs, " << refused << " refused; worst |run − exact| " << worst);
  CHECK(runs > 10000);
  CHECK(worst < 1e-6);
  CHECK(violations == 0);
}
