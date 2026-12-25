// IS.1: the circuit's layouts (LayoutOptions::layout): the one place that knows which class does which. Everything else asks
// the class it has (Builder, Ground), or the model (Band, Node), never the layout.

#include <cassert>

#include "builder.h"
#include "ground.h"

namespace pq::views::project_patch {

std::unique_ptr<Builder> makeBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                     const LayoutOptions& options) {
  assert(options.layout == kStrips || options.layout == doc::CircuitLayout::Islands);  // (the others have no class yet)
  // (A group's panel and the free rack have no tracks to arrange.)
  if (options.layout == doc::CircuitLayout::Islands && !options.scope.valid() && !options.freeTrack.valid())
    return islandsBuilder(project, lowered, lib, options);
  return stripsBuilder(project, lowered, lib, options);
}

bool ProjectPatchView::wholeSong() const noexcept { return layout_ == doc::CircuitLayout::Islands && !embedded(); }

std::unique_ptr<Ground> makeGround(std::optional<doc::CircuitLayout> layout, ProjectCanvas& canvas) {
  assert(layout == kStrips || layout == doc::CircuitLayout::Islands);
  if (layout == doc::CircuitLayout::Islands) return islandsGround(canvas);
  return stripsGround(canvas);
}

}  // namespace pq::views::project_patch
