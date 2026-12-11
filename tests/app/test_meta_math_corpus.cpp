// JF.1 (docs/plans/NT.md "JF.1"): every pair of the meta-of-Math corpus (bench/meta_math_corpus/) — a meta module built
// only from Math modules and the stock blocks it re-implements — renders the same through the playback path (doc ops →
// lowering → ProjectLink, JIT images): after both rigs swapped to their JIT images, max |meta − stock| over 300 blocks,
// relative to max(1e-3, the stock peak), within the pair's tolerance (moveTolerance while the knob moves: the engine
// ramps the Math side's intermediate values, the stock side its kernel inputs). Both rigs step in lockstep from the
// first block (same notes, same time). Every regime, 1 and 8 voices. The meta side must also sound (peak > 1e-3).
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>

#include "../../bench/meta_math_corpus/meta_math_corpus.h"
#include "pq/core/denormal_guard.h"

using namespace pq;
using namespace pq::jf;

namespace {

struct Diff {
  double err = 0.0, peak = 0.0, metaPeak = 0.0;
  bool finite = true;  // every sample of both sides
  uint32_t jitErrors = 0;
  bool ready = false;
};

Diff compare(const Pair& p, Regime r, uint32_t voices) {
  DenormalGuard dg;
  Rig stock(p, Side::Stock, r, voices), meta(p, Side::Meta, r, voices);
  Diff d;
  // Until both swapped to their JIT images (the compiles run on the background compiler: wall clock, up to 60 s on a
  // loaded machine), a block every 2 ms meanwhile — few blocks, so the LFO's float phase drifts no further than needed.
  const auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60)) {
    const bool a = stock.jitReady(), b = meta.jitReady();
    if (a && b) {
      d.ready = true;
      break;
    }
    stock.run();
    meta.run();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  for (int i = 0; i < 100; ++i) stock.run(), meta.run();  // past the swap's crossfade
  double maxDiff = 0.0;
  for (int i = 0; i < 300; ++i) {
    stock.run();
    meta.run();
    for (uint32_t f = 0; f < kBlock; ++f) {
      const double s = stock.left()[f], m = meta.left()[f];
      maxDiff = std::max(maxDiff, std::fabs(m - s));
      d.peak = std::max(d.peak, std::fabs(s));
      d.metaPeak = std::max(d.metaPeak, std::fabs(m));
      if (!std::isfinite(m) || !std::isfinite(s)) d.finite = false;
    }
  }
  d.err = maxDiff / std::max(1e-3, d.peak);
  d.jitErrors = stock.jitErrors() + meta.jitErrors();
  return d;
}

}  // namespace

TEST_CASE("JF.1 meta-of-Math corpus: each meta module renders as the stock blocks it re-implements") {
  for (const Pair& p : corpus())
    for (const Regime r : p.regimes)
      for (const uint32_t voices : {1u, 8u}) {
        const std::string what = p.name + " " + regimeName(r) + " v" + std::to_string(voices);
        CAPTURE(what);
        const Diff d = compare(p, r, voices);
        CHECK(d.ready);
        CHECK(d.jitErrors == 0);
        CHECK(d.finite);
        CHECK(d.metaPeak > 1e-3);
        const double tol = r == Regime::Moving ? p.moveTolerance : p.tolerance;
        CHECK_MESSAGE(d.err <= tol, what, ": error ", d.err, " (peak ", d.peak, ")");
        MESSAGE(what, ": error ", d.err, " (peak ", d.peak, ", meta peak ", d.metaPeak, ")");
      }
}
