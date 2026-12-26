#pragma once

// IS.16: where the circuit view's islands lie. Geometry only (world units, y down; no Builder, no view), a function of its input
// alone; boxes, homes and places are those of island_arrange.h. UI thread, when the scene is rebuilt.
//
// An island that holds others is a block of them, in their order, and its own row: Σ, chain, mixer, always read from left to right.
// The row stands on one side of its island (doc::RowSide), inside the outline: right, halfway up or in the lower corner, whichever
// leaves the island the calmer; or where the user has put it. Its cable leaves on every side its mixer sees freely, and takes the one
// that is the shorter way for it. The block is a floor plan: the islands in order, cut again and again in two, beside or under each
// other, as small and as near to the window's proportions as it goes.
//
// The cables of one island are a tree that grows from its Σ: the nearest child first, each by the cheapest way through the free room
// (length, bends) to what is there already, where it joins. So no two of them cross, none runs through a box, and what runs the same
// way runs in one line. The sends' cables likewise, each send its own tree, beside the others.
//
// HOMES: made once, by a plan for all of an island, whole numbers from its origin, never pushed; what is shown is the homes with the
// overlaps pushed out. While there are homes no plan is made: what is new gets one beside its neighbour in the order, a row that is to
// be on another side one there, everything else stays. An island's `band` is its rank in the order (< 0: in the row's line), a row's
// its side. What the user has put somewhere (HomeBy::User) stands there, a row too, and the others make room, by as little as it takes.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/document/circuit_places.h"
#include "pq/graph/types.h"
#include "pq/views/project_patch/island_arrange.h"

namespace pq::views::project_patch {

struct ShapeBox {
  IslandBox box;                     // one that holds others: its bare row, no name
  doc::RowSide side = doc::RowSide::Right;  // of one that holds others: where the row stands (box.row by the user: is on that side)
  uint32_t order = 0;                // its place among its siblings: they are laid out in this order (sends: in the span's)
  float nameW = 0.0f, nameH = 0.0f;  // of one that holds others: its name; 0: none
  float nameGap = 0.0f;              // … from the row
  float rim = 0.0f;                  // … round the row and the name: more of the outline than `pad` has room for
  float reach = 0.0f;                // … from what its outline goes round to its outermost line
  friend bool operator==(const ShapeBox&, const ShapeBox&) noexcept = default;
};
struct ShapeSend {
  uint32_t from = 0, to = 0;  // boxes: a track, a send
  float fromY = 0.0f;         // the port's height from the mixer's output
  friend bool operator==(const ShapeSend&, const ShapeSend&) noexcept = default;
};
struct ShapeParams : IslandArrangeParams {
  uint32_t shuffle = 0;  // how often the user has shuffled it: each number another good arrangement
  bool ranks = true;     // a home counts only while its island's place in the order is what it was
  bool turns = true;     // a shuffle may go through the order backwards, or from another one on
  float sum = 60.0f;     // a Σ's size
  friend bool operator==(const ShapeParams&, const ShapeParams&) noexcept = default;
};

struct ShapePlace : IslandPlace {
  float nameX = 0.0f, nameY = 0.0f;       // the name's left end and middle, from its origin
  uint32_t cable = 0, cableEnd = 0;       // its cable's corners in `points`, from the parent's origin: from its output to the Σ (the
                                          // master's: from its own origin, to where it leaves its box)
};
struct ShapeArrangement {
  std::vector<ShapePlace> places;  // one per box
  std::vector<graph::Point2> points, sendPoints;
  std::vector<std::pair<uint32_t, uint32_t>> sends;  // one per ShapeSend: its corners in `sendPoints`, from the master's origin (none: no way)
  std::vector<std::pair<uint32_t, uint32_t>> seen;   // … as far as it is to be drawn: until it joins another one's way to the same send
  std::vector<NewIslandHome> homes;
  std::vector<float> loose;              // one per IslandLoose: how far down it goes (< 0: up)
  uint32_t lost = 0, lostSends = 0;      // cables without a way
};

void arrangeShapes(std::span<const ShapeBox> boxes, const ShapeParams& params, ShapeArrangement& out, std::span<const ShapeSend> sends = {},
                   std::span<const IslandLoose> loose = {});

// The arrangements of a view's last build (ModelCache::arranger): asked for the same again, or for what their homes give, it has them.
// So nothing is arranged unless something is another size, in another place or order, new or gone. UI thread.
class IslandArranger {
public:
  // Valid until it is asked again.
  const ShapeArrangement& shapes(std::span<const ShapeBox> boxes, const ShapeParams& params, std::span<const ShapeSend> sends, std::span<const IslandLoose> loose);
  uint32_t runs() const noexcept { return runs_; }  // of an arranger, so far

private:
  bool any_ = false;
  std::vector<ShapeBox> asked_, homed_;  // for what; … with the homes that were made
  ShapeParams params_;
  std::vector<ShapeSend> sends_;
  std::vector<IslandLoose> loose_;
  ShapeArrangement result_;
  uint32_t runs_ = 0;
};

}  // namespace pq::views::project_patch
