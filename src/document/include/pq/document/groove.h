#pragma once

// GR.1: a groove — the document form of a repeating rhythm warp (docs/plans/GR.md "Model"). One period holds nodes;
// node k says "written position src_k plays at dst_k"; the map is piecewise linear between them (decision 1:
// proportional, not anchored to the nearest node) and repeats every period. (0, 0) and (period, period) are pinned
// and implied, so the map is continuous across cycles and identity at whole-cycle edges. Subdivisions and swing are
// editor generators, not stored fields. The RT form, its compile step and every warped lookup are pq/core/time_warp.h
// (addGrooveCycle below is the one entry; no math is duplicated here). Not RT code.

#include <cstdint>
#include <vector>

#include "pq/core/time.h"
#include "pq/core/time_warp.h"

namespace pq::doc {

inline constexpr Ticks kMaxGroovePeriod = kMaxWarpPeriod;

struct GrooveNode {  // 0 < src < period, strictly increasing in both src and dst
  Ticks src = 0;
  Ticks dst = 0;
  friend bool operator==(const GrooveNode&, const GrooveNode&) = default;
};

struct Groove {
  Ticks period = 0;               // 0 = no groove
  std::vector<GrooveNode> nodes;  // interior nodes only; ends implied
  float amount = 1.0f;            // [0, 1] blend toward identity, applied at compile only
  friend bool operator==(const Groove&, const Groove&) = default;
};

// ---- Generators (editor actions; each returns a normalised groove) ------------------------------------------------
// n equal divisions of the period, straight: n − 1 nodes at round(k · period / n) (exact when period % n == 0),
// dst = src. n is clamped to [1, period]; amount 1.
Groove grooveDivide(Ticks period, int64_t n);
// Swing: every second node (the 1st, 3rd, … interior node: the off-beats between its unchanged neighbours) moves by s
// ∈ [−1, 1] of the way toward its next neighbour (s < 0: toward the previous one), in proportion between the
// neighbours' dst: dst = round(D_prev + f' · (D_next − D_prev)), f = (src − S_prev) / (S_next − S_prev),
// f' = f + s · (1 − f) (s ≥ 0) or f + s · f. On straight 8ths, s = 1/3 puts the off-beat on the triplet (2/3).
Groove grooveSwing(const Groove& g, double s);
// The same shape at n equal divisions: nodes at grooveDivide's positions, dst = the old map there rounded to the
// nearest tick (period and amount kept). Positions on both grids keep their dst exactly.
Groove grooveResample(const Groove& g, int64_t n);
// Every node back to dst = src (the division kept, the warp gone).
Groove grooveReset(const Groove& g);

// ---- Validation ---------------------------------------------------------------------------------------------------
// period clamped to [0, kMaxGroovePeriod] (< 2: no nodes), amount to [0, 1] (NaN → 1), nodes as
// pq::normalizeWarpNodes (sorted, out-of-range / repeated src dropped, dst clamped and made strictly increasing).
Groove normalizeGroove(Groove g);
bool grooveIsNormal(const Groove& g);  // normalizeGroove(g) == g

// The doc → RT compile: one cycle table of `g` in `pool` (amount applied there), kIdentityCycle when it is the
// identity. Place it with WarpPool::addWarp({cycle, begin, end, origin}).
WarpCycleId addGrooveCycle(WarpPool& pool, const Groove& g);

}  // namespace pq::doc
