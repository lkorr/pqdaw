// MX.11 (docs/plans/MX.md "MX.11"; pq/document/panel.h kCircuitKind): the CIRCUIT AREA element ("circuit") — a framed
// region of a group's face that is the group's interior. The element draws only the region: a recessed plate in the
// circuit canvas's background colour and its rim. What is inside (the group's members as real blocks, their cables, the
// sockets on its edges) is the project patch's: real scene nodes fitted into this rect (pq/views/project_patch/
// project_patch.h "MX.11 circuit areas"). It takes no press (Element::hit false): a press on the region's empty space,
// or anywhere on it while its blocks are too small to edit, is the block's (select, move) as anywhere else on the face.
// UI thread only.

#include <memory>
#include <span>
#include <string_view>

#include "elements_internal.h"
#include "pq/document/panel.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;

namespace {

constexpr std::string_view kSlots[] = {"group"};
constexpr float kRadius = 6.0f;

class CircuitArea final : public Element {
public:
  using Element::Element;
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.circuit.background, 0.75f) : th.face.frame;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba white = ui::rgba(255, 255, 255);
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    if (layer == 0) p.roundedRect(r, kRadius, white);
    else outlineRect(p, r, kRadius, 1.0f, white);
  }
  void paintLive(ui::FacePainter& /*p*/, const ElementEnv& /*env*/) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return 0; }  // (nothing live: a change repaints nothing)
  bool hit(ui::Vec2 /*local*/) const noexcept override { return false; }
};

std::unique_ptr<Element> makeCircuitArea(const doc::PanelElement& d) { return std::make_unique<CircuitArea>(d); }

}  // namespace

void registerCircuitElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                        float, float, ElementFactory)) {
  reg(doc::kCircuitKind, "Circuit Area", {}, kSlots, 284, 132, &makeCircuitArea);
}

}  // namespace pq::views::panel
