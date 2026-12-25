#pragma once

// IS.4: where the circuit view's islands lie (docs/plans IS, "Islands: arrangement"): the master around everything, group
// tracks around their tracks, tracks, and the sends. Geometry only (world units, y down): no Builder, no view, no document.
//
// Signal runs left to right: an island's children stand in columns in track order (down, then right), its own row (Σ, its
// chain, its mixer) right of them level with the middle of their outputs, the sends in a column of their own before the Σ and
// under the row. One column while that is what the window shows largest. A child far wider than the others lies across the
// columns: those before it are above it, those after it under it (a band each).
//
// Every island has a home, made the first time it is arranged, and what is shown is the homes with the overlaps pushed out:
// down within a column, right for a whole column, never the other way. Homes are only ever made here, a push is never written
// into one: what gives an island its room back (a group closed, a track deleted) puts everything back exactly. A track's origin is
// on the line its cable comes in on, so its row stands where it stood however far it reaches over or under it (IS.7b).
// A function of its input alone; UI thread, when the scene is rebuilt. A warm IslandArrangement allocates nothing.

#include <cstdint>
#include <span>
#include <vector>

namespace pq::views::project_patch {

inline constexpr uint32_t kNoIsland = 0xFFFFFFFFu;

enum class IslandKind : uint8_t { Master, Group, Track, Return };
enum class HomeBy : uint8_t { None, Arranger, User };

// A place that is kept (per layout, saved with the project), from the origin of the island around it.
//   an island's   its origin (IslandPlace::x, y)
//   a row's       x of its left edge, y of its Σ's input (so a taller chain grows round the cable, which stays)
struct IslandHome {
  float x = 0.0f, y = 0.0f;
  uint32_t parent = kNoIsland;  // IslandBox::id of the island around it: in another one (moved into a group) it is no home
  HomeBy by = HomeBy::None;     // User: dragged there; it stays exactly there and the others make room
  int32_t band = 0;             // the bands lie under each other, each with columns of its own
};

// An island as the caller has laid it out: its own row and the name over it. In the span: siblings in track order, a parent
// before its children, except the master, which may stand anywhere. A parent that is none (or later in the span): the master.
struct IslandBox {
  uint32_t id = 0;
  uint32_t parent = kNoIsland;  // index in the span
  IslandKind kind = IslandKind::Track;
  float w = 0.0f, h = 0.0f;        // its row: a track's node … mixer, a group's or the master's Σ … mixer
  float inY = 0.0f;                // the Σ's (a send's: its input's) height in the row; the input is on its left edge
  float outX = 0.0f, outY = 0.0f;  // the mixer's output in the row
  float label = 0.0f;              // room over the members for its name
  float pad = 0.0f;                // round its members; 0: the params'
  float room = 1.0f;               // its gaps and gutters are the params' times this (a large one's)
  float over = 0.0f;               // IS.7b: a track's: how far something the user has put there reaches out left of its row
  IslandHome home, row;            // `row`: of its Σ and chain; for islands with children
};

// IS.7b: what the user has put left of a group's (the master's) own row, among the islands in it: it goes to the nearest free
// height, and the island takes it in.
struct IslandLoose {
  uint32_t box = 0;                                  // index in the span
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;  // from the row's input
};

struct IslandArrangeParams {
  float aspect = 1.6f;    // the window's width / height
  float pad = 40.0f;      // round the members: an outline (its outermost line) may use all of it
  float gap = 40.0f;      // between the boxes of siblings (a bus between two of them needs 8)
  float topGap = 80.0f;   // … on the master: groups read as groups by the water around them
  float gutter = 96.0f;   // between columns, and before a Σ: room for the cables
};

// The way from an island's output to the Σ around it, in the parent's units: right from the output to `x`, then
enum class CableWay : uint8_t {
  None,   // the master
  Curve,  // one curve from there to the Σ: nothing is in the box between the two
  Trunk,  // up or down at `x` to the Σ's height, right (something is in that box, or too steep, or its neighbours' go so)
  Bus,    // up or down at `x` to `y`, right to the parent's `busX`, there to the Σ's height, right
  Loose,  // no free way (an island the user has put in between, or right of the Σ): any curve
};

struct IslandPlace {
  float x = 0.0f, y = 0.0f;                                 // its origin from the parent's origin
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;         // its box from its own origin, `pad` and name included
  float rowX = 0.0f, rowY = 0.0f;                           // its row's top left from its own origin
  float sumX = 0.0f, sumY = 0.0f, outX = 0.0f, outY = 0.0f;  // its row's input and output, likewise
  float busX = 0.0f;                                        // where the buses of its children end, left of the Σ
  float cableX = 0.0f, cableY = 0.0f;                       // see CableWay (cableY: the Σ's height unless Bus)
  CableWay way = CableWay::None;
};

// A home made by this arrangement, for the caller to keep (in place of the island's old one, if it had one that no longer
// counts: it is in another group, or elsewhere in the track order).
struct NewIslandHome {
  uint32_t box = 0;  // index in the span
  bool row = false;  // IslandBox::row, else IslandBox::home
  IslandHome home;
};

struct IslandArrangement {
  std::vector<IslandPlace> places;  // one per box
  std::vector<NewIslandHome> homes;
  std::vector<float> loose;  // one per IslandLoose: how far down it goes (< 0: up)

  // The buffers of the work, kept for the next time.
  struct Item {
    uint32_t box;
    float x0, y0, x1, y1;  // the box from its origin
    float hx, hy;          // home
    float x, y;            // place
    float gx;              // the middle of the gutter right of its column
    int32_t band;
    bool fresh, wide;      // without a home; alone in its band and far wider than the others (known while homes are made)
  };
  struct Rect {
    float x0, y0, x1, y1;
  };
  struct Scratch {
    std::vector<uint32_t> first, next;        // the children of each box
    std::vector<Item> kids, returns, users;   // of one island: arranged, its sends, those the user has placed (of both)
    std::vector<Rect> fixed, all, ahead;      // what the user has placed; every child from the top; those between a gutter and the Σ
    std::vector<Rect> levels, cross;          // the free heights for a bus, what stands on a gutter (y only)
    std::vector<float> widths, limits, scores, buses;
    std::vector<uint32_t> tail, back;
  } scratch;
};

void arrangeIslands(std::span<const IslandBox> boxes, const IslandArrangeParams& params, IslandArrangement& out,
                    std::span<const IslandLoose> loose = {});

}  // namespace pq::views::project_patch
