// IS.2: what all grounds of the circuit canvas have (ground.h): the canvas's state they read, where bands and frames are drawn
// while a drag makes them grow.

#include "ground.h"

namespace pq::views::project_patch {

Ground::Ground(ProjectCanvas& canvas)
    : c_(canvas), view_(canvas.view_), drag_(canvas.drag_), dragNode_(canvas.dragNode_), dragBand_(canvas.dragBand_),
      dragDevices_(canvas.dragDevices_), press_(canvas.press_), last_(canvas.last_), drop_(canvas.drop_), liftBuilt_(canvas.liftBuilt_),
      liftScene_(canvas.liftScene_), liftModel_(canvas.liftModel_), liftBand_(canvas.liftBand_), presetSlots_(canvas.presetSlots_) {}

void Ground::clearGrow() {
  growing_ = false;
  shiftScene_.clear();
  shiftLayers_.clear();
  shiftOffsets_.clear();
}

Ground::WorldRect Ground::bandNow(uint32_t band) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (band >= pp.bands.size()) return {};
  if (growing_ && band < growBand_.size()) return growBand_[band];
  const Band& b = pp.bands[band];
  return {b.x0, b.y, b.x1, b.y + b.h};
}

Ground::WorldRect Ground::containerNow(uint32_t band) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (band >= pp.bands.size()) return {};
  if (growing_ && band < growCont_.size()) return growCont_[band];
  const Band& b = pp.bands[band];
  return {b.cx0, b.cy0, b.cx1, b.cy1};
}

Ground::WorldRect Ground::frameNow(uint32_t node) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return {};
  const Node& n = pp.nodes[node];
  if (growing_ && n.group && n.groupOpen && node < growFrame_.size()) return growFrame_[node];
  return {n.x, n.y, n.x + n.w, n.y + n.h};
}

}  // namespace pq::views::project_patch
