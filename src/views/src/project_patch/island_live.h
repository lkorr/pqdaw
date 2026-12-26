#pragma once

// IS.7b: the outlines of the islands around what is held on its own ground, as they will be when it is let go there: those it is in
// and those around them, by the layout's own rules (island_parts.h), from the model as it stands and how far the held is from its
// place. What has to make room for it does so at the release. For the ground of Islands (ground_islands.cpp).
//
// Cost: those few outlines, once a frame while something is dragged; nothing at rest.

#include <cstdint>
#include <span>
#include <vector>

#include "island_parts.h"

namespace pq::views::project_patch {

class LiveIslands {
public:
  // `blocks`, `bands`: 1 for what is held (by node with all that is in it, by band likewise); `by`: how far.
  void make(const ProjectPatch& pp, std::span<const uint8_t> blocks, std::span<const uint8_t> bands, graph::Point2 by);
  void clear() noexcept { count_ = 0; }
  bool empty() const noexcept { return count_ == 0; }
  std::span<const uint32_t> regions() const noexcept { return {regions_.data(), count_}; }
  const Island* of(uint32_t region) const noexcept {
    for (size_t i = 0; i < count_; ++i)
      if (regions_[i] == region) return &made_[i];
    return nullptr;
  }

private:
  void makeOne(const ProjectPatch& pp, uint32_t region, Island& into);
  const IslandOutline* outlineOf(const ProjectPatch& pp, uint32_t region);
  bool blockHeld(uint32_t node) const noexcept { return node < blocks_.size() && blocks_[node] == 1; }
  bool bandHeld(uint32_t band) const noexcept { return band < bands_.size() && bands_[band] != 0; }
  bool rowHeld(const ProjectPatch& pp, uint32_t region) const noexcept {  // IS.16: that island's own row, not all of it
    return region < pp.bands.size() && !bandHeld(region) && blockHeld(pp.bands[region].source);
  }
  graph::Point2 byNode(uint32_t node) const noexcept { return blockHeld(node) ? by_ : graph::Point2{}; }

  IslandParts parts_;
  std::vector<uint32_t> regions_;  // from the inside out
  std::vector<Island> made_;
  size_t count_ = 0;
  std::span<const uint8_t> blocks_, bands_;
  graph::Point2 by_{0.0f, 0.0f};
  std::vector<IslandOutline> carried_;  // outlines of held islands where they are held (their storage kept)
  size_t carriedCount_ = 0;
};

}  // namespace pq::views::project_patch
