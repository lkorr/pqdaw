#pragma once

// IS.1: the outlines of the circuit view's islands: one closed line around a group's modules, its cables and the islands
// inside it, with fainter lines further out. Geometry only (world units, y down): no UI state, no ProjectPatch.
//
// The line in two steps. The skeleton is what a ball rolled round the members leaves: `distance` from them everywhere,
// straight along straight edges, round at the corners (radius `distance`), with inner corners of radius `smoothing`:
// the closing of (members + distance) by a disc of radius `smoothing`. The line is the skeleton averaged along its own
// length over `ease` either way: a corner begins before its arc and ends after it, a step between two heights becomes a
// swell, a straight run stays straight, and nothing further along the line than `ease` has a say. The mean lies within a
// bound of the skeleton (from `ease` and the tightest bend), which build() keeps small enough. By construction, then:
//   - an island lies inside the one around it, with that one's `distance` between their main lines along straight runs and
//     never less than a fifth of it (over a third of it in the layouts searched);
//   - one closed line per distance: members no cable connects are bridged (shortest gaps first), holes are filled;
//   - no line crosses itself, and an outer line runs outside the ones inside it.
// One shape in world units: the zoom only sets `tolerance`, how closely the points follow it.
// Built when the scene is rebuilt, or while a block is dragged for its island and those around it; then kept. A warm
// builder writing into a used IslandOutline allocates nothing.

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/graph/types.h"

namespace pq::views::project_patch {

// A member: a rect, its corners rounded by `round` (half its side: a disc).
struct IslandRect {
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  float round = 0.0f;
};

// A cable inside the island: it holds its members together. `handle` 0: it runs along, down or up half way, along (a cable of
// several legs: one each). Otherwise it is one cubic whose handles reach `handle` to the right of `a` and to the left of
// `b`, as a wide curve is drawn, and all of it lies inside.
struct IslandCable {
  graph::Point2 a, b;
  float handle = 0.0f;
};

// Lengths in world units. The pictures of 2026-12-24 have, with k = 16 (instruments, effects), 30 (tracks), 42 (group
// tracks), 64 (master): distance 24, 44, 44, 74; smoothing 2.2 k; ease 2.3 k; cable 44.
struct IslandParams {
  float distance = 28.0f;         // of the main line from the members and from the islands inside
  std::array<float, 3> outer{};   // the fainter lines' distances, rising, each > distance (0: none)
  float smoothing = 40.0f;        // radius of the inner corners (at least that of the islands inside)
  float ease = 42.0f;             // how long before and after a bend the line begins and ends to turn (about `smoothing`); 0: the
                                  // skeleton. Held to 2.2 times the tightest bend there is
  float gap = 100.0f;             // gaps between members narrower than this are crossed straight, wider ones entered gradually
  float tolerance = 0.15f;        // how far a chord may lie from the curve: 0.15 px in world units (larger when zoomed out)
  float level = 0.0f;             // members beside islands count as grown by those islands' own distance, at most this: a module
                                  // and an island round one as high then give one straight line, not a swell
  float cable = 44.0f;            // half the height a level cable counts with, so that the island does not get thin between
                                  // modules far apart; one that steps by as much, or curves, counts as thin
};

struct IslandOutline {
  static constexpr uint32_t kMaxLines = 4;

  // A stretch of the main line that is level or nearly so.
  struct Flat {
    float x0 = 0.0f, x1 = 0.0f, y = 0.0f;  // y: half way between its highest and lowest
    bool top = true;                       // the island is under it
    uint32_t from = 0, to = 0;             // its first and last point (from > to: over the line's start)
  };

  bool empty() const noexcept { return lines == 0; }
  // Line `i`: 0 the main one, then the outer ones. Clockwise and closed: its last point repeats the first, which lies
  // on the top side of the highest member, where the line runs on without a corner.
  std::span<const graph::Point2> line(uint32_t i = 0) const noexcept {
    return i < lines ? std::span(points).subspan(starts[i], starts[i + 1] - starts[i]) : std::span<const graph::Point2>{};
  }
  // Whether the main line has `p` inside.
  bool contains(graph::Point2 p) const noexcept;
  // Where a name `width` × `height`, centred on the line, goes: the start of the highest level run along the top with
  // room for it, else of the lowest along the bottom, else the longest there is (its width says what fits); y: the line's
  // height under the name. `taken`: the names placed so far (the islands inside first), whose places are left free. Only
  // for a non-empty outline.
  Flat labelRun(float width, float height = 0.0f, std::span<const IslandRect> taken = {}) const noexcept;
  // The island moved as a whole (dragged, or the one around it): no rebuild.
  void translate(float dx, float dy) noexcept;
  void clear() noexcept;

  std::vector<graph::Point2> points;  // the lines one after another
  std::array<uint32_t, kMaxLines + 1> starts{};
  uint32_t lines = 0;
  IslandRect bounds, outerBounds;  // of the main line, of the outermost
  std::vector<Flat> flats;

  // What the island around this one counts it as: rects that cover its members at `distance`, each corner with its
  // radius (kInside: not a corner of the island).
  struct Part {
    float x0, y0, x1, y1;
    std::array<float, 4> round;  // top left, top right, bottom right, bottom left
  };
  static constexpr float kInside = 1.0e30f;
  std::vector<Part> parts;
  float smoothing = 0.0f;
  float reach = 0.0f;  // how far the main line lies from the modules innermost in it
  float slack = 0.0f;  // how far outside its skeleton it can lie at most

private:
  friend class IslandBuilder;
  void findRuns();
  float level(const Flat& f, float x0, float x1) const noexcept;
};

// Triangles that fill a line, none overlapping (a translucent fill blends once), without a feather: the stroke drawn
// over the edge is the antialiasing. For DrawList::primReserveSpan as they are.
struct IslandMesh {
  std::vector<graph::Point2> points;
  std::vector<uint32_t> indices;
  void clear() noexcept {
    points.clear();
    indices.clear();
  }
};

// Holds the scratch buffers: keep one per view. UI thread.
class IslandBuilder {
public:
  IslandBuilder();
  ~IslandBuilder();
  IslandBuilder(IslandBuilder&&) noexcept;
  IslandBuilder& operator=(IslandBuilder&&) noexcept;

  // The outline round `members`, the `cables` between them and the finished outlines `children`. What has a coordinate
  // that is not finite is left out; nothing left: `out` is empty.
  void build(std::span<const IslandRect> members, std::span<const IslandCable> cables, std::span<const IslandOutline* const> children,
             const IslandParams& params, IslandOutline& out);
  // The triangles inside a closed line (IslandOutline::line).
  void fill(std::span<const graph::Point2> line, IslandMesh& out);

  // Times the ball had nothing to touch and went on to the next edge (the geometry says never; the tests check it).
  uint32_t lostSteps() const noexcept;

private:
  struct Scratch;
  std::unique_ptr<Scratch> s_;
};

}  // namespace pq::views::project_patch
