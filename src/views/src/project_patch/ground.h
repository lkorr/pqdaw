#pragma once

// IS.2: the GROUND of the circuit canvas (ProjectCanvas): what lies under the blocks and is drawn by the layout's own rules —
// the tracks' bands or islands, the frames of opened groups, a column of headers pinned to an edge — with what of it is under
// a point, and how it gives way while blocks are dragged. One object per canvas, made by makeGround (layouts.cpp) for the
// model's layout (ProjectPatch::layout); the canvas asks it a few times per paint pass and pointer event, never per block (what is
// asked per block is data: bandNow … frameNow, ProjectCanvas::liftLayerOf, Node). UI thread. For the canvas's own files.
// Strips: ground_strips.cpp.

#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

class Ground {
public:
  using WorldRect = ProjectCanvas::WorldRect;

  explicit Ground(ProjectCanvas& canvas);
  virtual ~Ground() = default;
  Ground(const Ground&) = delete;
  Ground& operator=(const Ground&) = delete;

  // ---- painting: once per pass of the canvas each (ProjectCanvas::paintUnderlay; paintLayer(): 0 the scene, 1 what is
  // dragged, ≥ 2 what gives way: draw only what is in that layer, liftLayerOf / bandLifted), in this order.
  virtual void paint(ui::PaintContext& ctx) = 0;        // the tracks' ground; the canvas then draws their lanes (Band::laneH)
  virtual void paintPinned(ui::PaintContext& ctx) = 0;  // what is pinned to an edge, over those; then come the lane tabs and
                                                        // the frames of devices drawn as their atoms
  // The opened groups' frames, a nested one after the one it is in; each with the lane tabs of the modules in it over its body
  // (paintLaneTabs(ctx, node)). Fills presetSlots_ (PS.1: where a frame shows its module's preset: presetSlotAt).
  virtual void paintGroups(ui::PaintContext& ctx) = 0;
  // Over the blocks, below the near level only: the tracks' names, where the ground cannot hold them. `placed`: the boxes
  // (device px) the blocks' own names then keep off; it adds the tracks'.
  virtual void paintNames(ui::PaintContext& ctx, std::vector<ui::Rect>& placed) = 0;

  // ---- what of a block looks as the ground does (IS.4). False: the canvas draws its own.
  virtual bool paintVeil(ui::PaintContext&, uint32_t /*node*/) { return false; }  // over a module that is off
  virtual bool paintAudioIn(ui::PaintContext&, uint32_t /*node*/, bool /*hot*/) { return false; }  // an audio track's Audio In chip

  // ---- what is under a point
  virtual uint32_t bandAt(ui::Vec2 device) const = 0;        // ProjectCanvas::bandAt: the track whose ground it is
  virtual uint32_t bandNear(graph::Point2 w) const = 0;      // ProjectCanvas::bandNear: … or the nearest track's
  virtual uint32_t columnBandAt(ui::Vec2 device) const = 0;  // the band whose pinned header it is on (over the blocks)
  // Where band `band`'s name stands (world units): the strip or label it is drawn on.
  virtual LaneRect labelRect(uint32_t band) const = 0;
  // Whether a press at world point `w` on band `band`'s ground (bandAt) takes hold of the track: a drag moves it, a click
  // selects it.
  virtual bool takesHold(uint32_t band, graph::Point2 w) const = 0;

  // ---- TX.drag-grow (project_patch_view.h): after every step of a block drag (liftDrag: liftModel_ holds 1 for the dragged
  // blocks; last_ − press_ is how far). Works out from the model as laid out what of the ground changes for where the drop
  // will put them (never from the step before), and leaves: growing_ and, while it is set, growBand_, growCont_ (per
  // band), growFrame_ (per node, for opened groups); the nodes that give way: liftModel_ ≥ kShiftLayer0 and the canvas's shift
  // layers (setNodeShift). It may put the dragged blocks elsewhere (setNodeDrag). O(nodes) a step, no allocation once its
  // tables have their size.
  virtual void updateGrow() = 0;
  virtual void clearGrow();
  // PL.1: the light of what sounds (ProjectCanvas::lightOf), over the finished picture (ui::Widget::paintLights: ctx.clip is a part of the canvas).
  virtual void paintLights(ui::PaintContext&) {}
  bool growing() const noexcept { return growing_; }
  virtual const Island& islandNow(uint32_t region) const { return view_.patch().islands[region]; }  // IS.7b: as drawn
  WorldRect bandNow(uint32_t band) const noexcept;
  WorldRect containerNow(uint32_t band) const noexcept;
  WorldRect frameNow(uint32_t node) const noexcept;

  // ---- CI.2: the pinned header column (ProjectCanvas::columnShift): the view, the canvas's size or the scene changed.
  virtual void updateColumn(bool force) = 0;
  float columnShift() const noexcept { return columnDx_; }

protected:
  // The canvas, by the names its own code has: a ground is a part of it that depends on the layout. The gesture's state is the
  // canvas's, read here (liftModel_, presetSlots_: written too, see above).
  using Drag = ProjectCanvas::Drag;
  using Lod = ProjectCanvas::Lod;
  static constexpr uint8_t kShiftLayer0 = ProjectCanvas::kShiftLayer0;
  static constexpr float kColumnMaxPart = ProjectCanvas::kColumnMaxPart;
  ui::IRect rect() const noexcept { return c_.rect(); }
  Lod lod() const noexcept { return c_.lod(); }
  float deviceScale() const noexcept { return c_.deviceScale(); }
  ui::Rect deviceRect(float x, float y, float w, float h) const { return c_.deviceRect(x, y, w, h); }
  graph::Point2 toWorld(ui::Vec2 device) const noexcept { return c_.toWorld(device); }
  const std::shared_ptr<const circuit::CircuitScene>& scene() const noexcept { return c_.scene(); }
  uint8_t paintLayer() const noexcept { return c_.paintLayer(); }
  uint8_t liftLayerOf(uint32_t node) const noexcept { return c_.liftLayerOf(node); }
  bool bandLifted(uint32_t band) const noexcept { return c_.bandLifted(band); }
  uint32_t holderAt(graph::Point2 w, uint32_t band) const { return c_.holderAt(w, band); }
  void paintLaneTabs(ui::PaintContext& ctx, uint32_t capsule) { c_.paintLaneTabs(ctx, capsule); }
  void setNodeDrag(std::span<const uint32_t> nodes, graph::Point2 offset) { c_.setNodeDrag(nodes, offset); }
  void setNodeShift(std::span<const uint32_t> nodes, std::span<const uint8_t> layers, std::span<const graph::Point2> offsets) {
    c_.setNodeShift(nodes, layers, offsets);
  }
  void markDirty() noexcept { c_.markDirty(); }
  ProjectCanvas::Stats& counts() noexcept { return c_.counts(); }

  ProjectCanvas& c_;
  ProjectPatchView& view_;
  const Drag& drag_;
  const uint32_t& dragNode_;
  const uint32_t& dragBand_;
  const std::vector<doc::DeviceId>& dragDevices_;
  const ui::Vec2& press_;
  const ui::Vec2& last_;
  const SeriesDrop& drop_;
  const bool& liftBuilt_;
  const std::vector<uint32_t>& liftScene_;
  std::vector<uint8_t>& liftModel_;
  const std::vector<uint8_t>& liftBand_;
  std::unordered_map<uint32_t, ui::Rect>& presetSlots_;

  float columnDx_ = 0.0f;
  bool growing_ = false;
  std::vector<WorldRect> growBand_, growCont_;  // per band (growing_)
  std::vector<WorldRect> growFrame_;            // per model node: an opened capsule's frame (growing_)
  std::vector<uint32_t> shiftScene_;            // … what gives way, for setNodeShift: scene nodes, the layer of each,
  std::vector<uint8_t> shiftLayers_;
  std::vector<graph::Point2> shiftOffsets_;     // the layers' offsets
};

// The ground of `layout` for `canvas` (layouts.cpp).
std::unique_ptr<Ground> makeGround(std::optional<doc::CircuitLayout> layout, ProjectCanvas& canvas);
// … Islands (ground_islands.cpp).
std::unique_ptr<Ground> islandsGround(ProjectCanvas& canvas);
// … Strips (ground_strips.cpp).
std::unique_ptr<Ground> stripsGround(ProjectCanvas& canvas);

}  // namespace pq::views::project_patch
