#pragma once

// PL.3: the lines that run outwards from an island that sounds (user, 2026-12-25: "radiating contour lines that faintly move away from
// the islands themselves … like it's something vibrating rather than just the boundaries just glowing"). Two parts, both without UI:
//
//   - RippleField: the ground outside an island's line up to `reach`, as triangles that know how far each corner is from the line.
//     A line at one distance is where the triangles pass that distance: round at the corners, meeting where two sides meet, never
//     crossing itself. Made once for an island and a zoom; moving the lines only changes what is looked up in it.
//   - rippleRow: how bright it is across that distance now, as one row of a texture: the lines where they have got to, each as bright as
//     the island was when it left, nothing on the line itself nor at the reach (so that what is looked up beside the row is dark).
//     The triangles stay as they are; a frame writes the row.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "pq/graph/types.h"

namespace pq::views::project_patch {

struct RippleField {
  std::vector<graph::Point2> at;
  std::vector<float> away;  // of each point from the line: outside > 0, inside < 0 (world units)
  std::vector<uint32_t> indices;  // three a triangle, those that begin nearest the line first
  std::vector<float> from;        // per triangle: how far from the line it begins
  std::vector<uint32_t> upTo;     // … and how many points it and those before it use
  float reach = 0.0f;  // 0: not made
  void clear() noexcept {
    at.clear(), away.clear(), indices.clear(), from.clear(), upTo.clear();
    reach = 0.0f;
  }
  struct Part {
    uint32_t points = 0, indices = 0;
  };
  Part within(float dist) const noexcept;  // the first so many, which have all triangles that begin nearer than `dist`
};

// Holds the scratch buffers: keep one per view. UI thread. A warm one writing into a used field allocates nothing.
class RippleBuilder {
public:
  // `line`: closed, its last point its first; either way round. Triangles `cell` wide.
  void build(std::span<const graph::Point2> line, float reach, float cell, RippleField& out);

private:
  std::vector<float> near_;      // per grid point: the distance, kFar where nothing is near
  std::vector<uint32_t> index_;  // … its point in the field
  std::vector<float> cross_;
  struct Triangle {
    float from;
    std::array<uint32_t, 3> p;
  };
  std::vector<Triangle> triangles_;  // sorted; and the field's points in the order of the grid
  std::vector<graph::Point2> at_;
  std::vector<float> away_;
};

inline constexpr uint32_t kRippleTexels = 256;  // from the line to the reach
// `rgba`: kRippleTexels of them, white, the light in the alpha. `spaces`: how many spaces between two lines the reach is; `moved`: how
// far the lines have moved out since one left the island, 0 … 1 spaces; `share`: how much of a space a line fills (half as bright at its
// edges). `light`: of each texel, 0 … 1: how bright the island was when what is there left it.
void rippleRow(std::span<uint8_t> rgba, std::span<const float> light, float spaces, float moved, float share);

}  // namespace pq::views::project_patch
