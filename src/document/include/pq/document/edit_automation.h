#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <span>

#include "pq/document/edit_core.h"

namespace pq::doc::ops {

// ---- Automation ------------------------------------------------------------------------------------------------

// Adds one breakpoint (value clamped to the parameter's range, curve to [−1, 1]).
EditResult addBreakpoint(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks tick, double value,
                         float curve = 0.0f);
// Moves breakpoints by (dt, dv) (values clamped per point).
EditResult moveBreakpoints(const Project& p, TrackId track, LaneId lane, std::span<const BreakpointId> points,
                           Ticks dt, double dv);
EditResult deleteBreakpoints(const Project& p, TrackId track, LaneId lane, std::span<const BreakpointId> points);
// Alt-drag: curvature of the segment that starts at `point` (clamped to [−1, 1]).
EditResult setSegmentCurve(const Project& p, TrackId track, LaneId lane, BreakpointId point, float curve);

enum class ShapeKind : uint8_t { RampUp, RampDown, Sine, Triangle, Square, Saw };
struct ShapeParams {
  ShapeKind kind = ShapeKind::Sine;
  double low = 0.0;   // parameter units (clamped to the parameter's range)
  double high = 1.0;
  int32_t cycles = 1;  // periods over the range (ramps ignore it), ≥ 1
};
// Replaces the envelope over [start, end) with a shape; the envelope outside the range is unchanged (exact).
// Sine uses 16 linear segments per cycle; Square and Saw use jumps.
EditResult insertShape(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks start, Ticks end,
                       const ShapeParams& shape);
// BR.AE (draw mode): replaces the envelope over [stroke.front().tick, stroke.back().tick] with `stroke` (ticks never
// decreasing, at least two different; values clamped to the parameter's range; ids ignored: fresh ids in order, so
// same-tick steps keep their order; BR.AI: each point's curve kept, clamped to [−1, 1], the last one's 0: the stroke
// ends there); the envelope outside the range is unchanged (exact). One Batch.
EditResult drawAutomation(const Project& p, IdSource& ids, TrackId track, LaneId lane, std::span<const Breakpoint> stroke);

}  // namespace pq::doc::ops
