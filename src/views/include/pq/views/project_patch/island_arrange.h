#pragma once

// IS.4: what is known of the circuit view's islands while it is worked out where they lie (island_shapes.h): the boxes, the homes that
// are kept, the places. Plain numbers (world units, y down).
//
// Every island has a home, made the first time it is arranged; what is shown is the homes with the overlaps pushed out. Homes are only
// ever made there, a push is never written into one: what gives an island its room back (a group closed, a track deleted) puts
// everything back exactly. A track's origin is on the line its cable comes in on, so its row stands where it stood however far it
// reaches over or under it (IS.7b).

#include <cstdint>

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
  int32_t band = 0;             // an island's: its rank in the order (< 0: in the row's line); a row's: its side (island_shapes.h)
  friend bool operator==(const IslandHome&, const IslandHome&) noexcept = default;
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
  float pad = 0.0f;                // round its members; 0: the params'
  float room = 1.0f;               // its gaps and gutters are the params' times this (a large one's)
  float over = 0.0f;               // IS.7b: a track's: how far something the user has put there reaches out left of its row
  IslandHome home, row;            // `row`: of its Σ and chain; for islands with children
  friend bool operator==(const IslandBox&, const IslandBox&) noexcept = default;
};

// IS.7b: what the user has put left of a group's (the master's) own row, among the islands in it: it goes to the nearest free
// height, and the island takes it in.
struct IslandLoose {
  uint32_t box = 0;                                  // index in the span
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;  // from the row's input
  friend bool operator==(const IslandLoose&, const IslandLoose&) noexcept = default;
};

struct IslandArrangeParams {
  float aspect = 1.6f;    // the window's width / height
  float pad = 40.0f;      // round the members: an outline (its outermost line) may use all of it
  float gap = 40.0f;      // between the boxes of siblings (a bus between two of them needs 8)
  float topGap = 80.0f;   // … on the master: groups read as groups by the water around them
  float gutter = 96.0f;   // between columns, and before a Σ: room for the cables
  friend bool operator==(const IslandArrangeParams&, const IslandArrangeParams&) noexcept = default;
};

struct IslandPlace {
  float x = 0.0f, y = 0.0f;                                 // its origin from the parent's origin
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;         // its box from its own origin, `pad` and name included
  float rowX = 0.0f, rowY = 0.0f;                           // its row's top left from its own origin
  float sumX = 0.0f, sumY = 0.0f, outX = 0.0f, outY = 0.0f;  // its row's input and output, likewise
};

// A home made by this arrangement, for the caller to keep (in place of the island's old one, if it had one that no longer
// counts: it is in another group, or elsewhere in the track order).
struct NewIslandHome {
  uint32_t box = 0;  // index in the span
  bool row = false;  // IslandBox::row, else IslandBox::home
  IslandHome home;
};

}  // namespace pq::views::project_patch
