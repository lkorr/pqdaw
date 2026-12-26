#pragma once

// IS.7: where things stand in the circuit view's layouts, as far as that has to be remembered. Every layout has places of
// its own; the inside of a device group has one set for all of them (ViewState::patchNudges, PatchNudge::placeIn).
//
//   PLACES  what the user has dragged: Project::circuitPlaces. An edit like any other (SetCircuitPlaces: one undo step),
//           but Meta: no track, block or cable changes, nothing compiles.
//   HOMES   where the app's own arrangement put the rest: ViewState::circuitHomes. No edit: the view keeps each once, when
//           the arranger has made it (keepCircuitHomes; views island_arrange.h NewIslandHome), and nothing is unsaved after
//           it. They go into the file whenever the project is saved, and it opens as it was. A project without them is
//           arranged from scratch.
//
// Both are measured from the origin of what is around the thing (its `parent`) and hold only while it is in there. A
// command that takes a thing elsewhere, or away, takes its place with it (apply.cpp finishCircuitPlaces); undo has both
// back. A home in another parent is none, and gives way to the next one the arranger makes.
//
// Undo: a home that was replaced after an edit (a track moved in the list, a layout reset) comes back with that edit's undo:
// the store keeps the homes of the other side with every step (History::Entry::homes). So undo shows the very same picture.
//
// Reset Layout (ops::resetCircuitLayout, edit_circuit.h) takes the places away and counts up the islands whose inside is to
// be arranged afresh (LayoutPlaces::resets): a home made under another count than its parent's is none.
//
// Shuffle (ops::shuffleCircuitLayout, IS.16) asks for another arrangement of all of it: it counts up LayoutPlaces::shuffles, and
// what was made under another count is no home any more. The places stay. A layout that can be arranged in several ways (Islands:
// the order of the tracks, views island_order.h) numbers them (LayoutPlaces::arrangement); the homes of one say nothing about
// another.
//
// The own row of a group, or of the master, has a SIDE of its island (RowSide): on which one a new arrangement puts it. The user
// moves it there; Shuffle and Reset Layout arrange the rest round it anew, and leave it on that side.
//
// UI thread; the sets are immutable once shared.

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pq::doc {

struct Project;
struct ViewState;

// The layouts whose places are kept, each its own (Classic keeps none).
enum class CircuitLayout : uint8_t { Islands };
inline constexpr size_t kCircuitLayouts = 1;
inline constexpr std::array<std::string_view, kCircuitLayouts> kCircuitLayoutNames{"islands"};  // in files

// What of a track or block has the place. x, y are world units, y down, from the parent's origin.
enum class PlacePart : uint8_t {
  Island,  // a track of any kind with all that is in it: its origin. In: the group around it, else the master (whose own: itself)
  Row,     // the row of a group, a return or the master: x of its left edge, y of its sum's input. In: that track, as the next two
  Node,    // the track node of a MIDI or audio track: its top left
  Mixer,   // a track's mixer: its top left, as its layout measures it (Islands: from where the track's row begins, on its line)
  Block,   // a block that is in no device group: the same. In: its track
};
inline constexpr size_t kPlaceParts = 5;
inline constexpr std::array<std::string_view, kPlaceParts> kPlacePartNames{"island", "row", "node", "mixer", "block"};  // in files

inline constexpr std::array<std::string_view, 2> kPlaceSetNames{"moved", "homes"};  // in files: PLACES, HOMES

// IS.16: the side of its island on which the row of a group or of the master stands: a PlacePart::Row's `band` (numbers in files). A
// place has with it in which arrangement it was put there: x and y count in that one; in another, only the side (0, 0 without any).
enum class RowSide : uint8_t { Right, Bottom, Middle, Top };
constexpr int32_t rowBand(RowSide side, uint32_t arrangement = 0) noexcept { return static_cast<int32_t>(static_cast<uint32_t>(side) + 4 * arrangement); }
constexpr RowSide sideOfRow(int32_t band) noexcept { return static_cast<RowSide>(band & 3); }

inline constexpr float kMaxCircuitCoord = 1.0e7f;  // |x|, |y| (a float has every whole number up to 1.6e7)

struct PlaceKey {
  uint32_t id = 0;  // of the track (Block: of the device)
  PlacePart part = PlacePart::Island;
  friend constexpr auto operator<=>(const PlaceKey&, const PlaceKey&) noexcept = default;
};

struct CircuitPlace {
  PlaceKey key;
  uint32_t parent = 0;       // the id of what is around it
  float x = 0.0f, y = 0.0f;  // whole numbers
  int32_t band = 0;          // the arranger's (IslandHome::band); a row's: rowBand
  uint32_t round = 0;        // a home's: LayoutPlaces::resetsOf(parent) when it was made
  friend bool operator==(const CircuitPlace&, const CircuitPlace&) noexcept = default;
};

// One layout's.
struct LayoutPlaces {
  std::vector<CircuitPlace> places;                   // sorted by key, one each
  std::vector<std::pair<uint32_t, uint32_t>> resets;  // (island, how often it was reset), sorted; those that never were are not in it
  uint32_t shuffles = 0;     // PLACES: how often the user has shuffled it; HOMES: under which of these counts they were made
  uint32_t arrangement = 0;  // HOMES: in which way, as the view numbers them (PLACES: 0)

  const CircuitPlace* find(PlaceKey key) const noexcept;
  void put(const CircuitPlace& p);
  void erase(PlaceKey key) noexcept;
  uint32_t resetsOf(uint32_t island) const noexcept;
  void reset(uint32_t island);
  bool empty() const noexcept { return places.empty() && resets.empty() && shuffles == 0; }
  friend bool operator==(const LayoutPlaces&, const LayoutPlaces&) noexcept = default;
};

struct CircuitPlaces {
  std::array<LayoutPlaces, kCircuitLayouts> layouts;
  LayoutPlaces& of(CircuitLayout l) noexcept { return layouts[static_cast<size_t>(l)]; }
  const LayoutPlaces& of(CircuitLayout l) const noexcept { return layouts[static_cast<size_t>(l)]; }
  bool empty() const noexcept;
  friend bool operator==(const CircuitPlaces&, const CircuitPlaces&) noexcept = default;
};
using CircuitPlacesPtr = std::shared_ptr<const CircuitPlaces>;  // null: none

// What is around everything that can have a place: one walk over the project, then O(log n) a question.
class PlaceIndex {
public:
  explicit PlaceIndex(const Project& p);
  uint32_t parentOf(PlaceKey key) const noexcept;  // 0: there is no such thing, or it has no such part

private:
  struct Thing {
    uint32_t id;
    uint32_t parent;
    bool block, sums, plays;  // a device; a track with a sum; one with a node
  };
  std::vector<Thing> things_;  // by id
};

// ---- What the view asks and says ------------------------------------------------------------------------------------

// Where `key` is to stand in `parent`: where the user put it, else its home in the `arrangement` shown, else none (the arranger
// makes one). O(log n).
struct CircuitSpot {
  float x = 0.0f, y = 0.0f;
  int32_t band = 0;
  bool user = false;
};
std::optional<CircuitSpot> circuitSpot(const Project& p, const ViewState& v, CircuitLayout l, PlaceKey key, uint32_t parent,
                                       uint32_t arrangement = 0) noexcept;
// On which side of its island the user wants the row of `track`: none said, Right.
RowSide rowSide(const Project& p, CircuitLayout l, uint32_t track) noexcept;

// The homes the arranger has just made (key, parent, x, y, band; `round` is filled in), each in place of the one it had; those of
// another arrangement or another shuffle go. No edit: do not follow it with ViewContext::viewStateChanged().
void keepCircuitHomes(ViewState& v, const Project& p, CircuitLayout l, std::span<const CircuitPlace> made, uint32_t arrangement = 0);

// ---- Undo, copies ---------------------------------------------------------------------------------------------------

// The homes `then` again, and those made since for what had none, as far as they hold in `p` (where the undo goes). A layout
// that was arranged in another way since (a setting, no edit): what is there now.
CircuitPlacesPtr homesAgain(const CircuitPlacesPtr& then, const CircuitPlacesPtr& now, const Project& p);

// The places of copies: `ids`: (the original's id, the copy's) of tracks and blocks. What stood in something that was not
// copied along (the copied tracks themselves) has none: it would lie on its original.
std::vector<CircuitPlace> copiedPlaces(std::span<const CircuitPlace> places, const std::unordered_map<uint32_t, uint32_t>& ids);

}  // namespace pq::doc
