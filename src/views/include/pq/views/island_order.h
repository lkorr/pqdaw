#pragma once

// IS.16: in which order what is in an island goes (the circuit's Islands; ViewPrefs::islandOrder; the "Order" button of the circuit's
// bar). The view's alone: the track order of the project is another thing, and stays.

#include <array>
#include <cstdint>

namespace pq::views {

// (The numbers are in project files: arrangementOf.)
enum class IslandOrder : uint8_t { Track = 0, Name = 1, Added = 2, Size = 3 };
struct IslandOrderChoice {
  IslandOrder order;
  const char* id;  // the settings file; one it does not know reads as Track
  const char* name;
  const char* info;
};
inline constexpr std::array kIslandOrders{
    IslandOrderChoice{IslandOrder::Track, "track", "Track Order", "As in the arrangement, from the top."},
    IslandOrderChoice{IslandOrder::Name, "name", "Name", "From A to Z; numbers by their value."},
    IslandOrderChoice{IslandOrder::Added, "added", "Date Added", "The oldest track first. A copy is as old as the moment it was made."},
    IslandOrderChoice{IslandOrder::Size, "size", "Size", "The largest first."},
};

// Which arrangement the homes of the islands are of (doc::LayoutPlaces::arrangement).
constexpr uint32_t arrangementOf(IslandOrder o) noexcept { return 1u + static_cast<uint32_t>(o); }

}  // namespace pq::views
