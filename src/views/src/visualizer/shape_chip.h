#pragma once

// VS.42: the shape in the strip: which kind of filter the EQ tools draw, a dsp::SvfMode, as its curve and by the EQ's own name for it. A click
// lists them, each with its curve. UI thread.

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"

namespace pq::views::visualizer {

inline constexpr uint32_t kBell = 4, kBandPass = 2;                 // dsp::SvfMode
inline constexpr uint32_t kShapes[] = {kBell, 1, 0, 5, 6, kBandPass};  // those there are to draw with, in the menu's order
std::string shapeName(uint32_t type);                               // "High Pass" (doc::kBandTypeItems)
std::string_view shapeHelp(uint32_t type) noexcept;
// Its curve in the middle of `r`.
void paintShape(ui::PaintContext& ctx, const ui::IRect& r, uint32_t type, ui::Rgba colour);
std::vector<ui::MenuItem> shapeMenu(uint32_t now, const std::function<void(uint32_t)>& pick);

class ShapeChip final : public ui::Control {
public:
  explicit ShapeChip(std::string name);
  std::function<void(uint32_t)> onPick;
  uint32_t type() const noexcept { return type_; }
  void set(uint32_t type);  // any of the EQ's kinds: what is selected may be a Notch
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::Pointer; }
  static constexpr float kNamed = 96.0f, kBare = 28.0f;  // logical px: with its name, the curve alone (by the room it has)

private:
  uint32_t type_ = kBell;
};

}  // namespace pq::views::visualizer
