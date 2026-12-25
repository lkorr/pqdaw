// IS.1: the circuit's layouts (LayoutOptions::layout): the one place that knows which class does which. Everything else asks
// the class it has (Builder, Ground), or the model (Band, Node), never the layout.

#include <cassert>

#include "builder.h"
#include "ground.h"

namespace pq::views::project_patch {

std::unique_ptr<Builder> makeBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                     const LayoutOptions& options) {
  assert(options.layout == kStrips);  // (the others have no class yet: IS.4 brings Islands)
  return stripsBuilder(project, lowered, lib, options);
}

std::unique_ptr<Ground> makeGround(std::optional<doc::CircuitLayout> layout, ProjectCanvas& canvas) {
  assert(layout == kStrips);
  return stripsGround(canvas);
}

}  // namespace pq::views::project_patch
