#include "shape_chip.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "../common/paint.h"
#include "../panel/eq_plot.h"
#include "pq/document/modules_eq.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/theme.h"

namespace pq::views::visualizer {

using namespace pq::ui;

std::string shapeName(uint32_t type) {
  std::string_view all = doc::kBandTypeItems;
  for (; type > 0 && all.find('|') != std::string_view::npos; --type) all.remove_prefix(all.find('|') + 1);
  return std::string(all.substr(0, all.find('|')));
}

std::string_view shapeHelp(uint32_t type) noexcept {
  switch (type) {
    case 0: return "Takes away what is above it (a high cut). EQ Line: over the whole song. EQ Brush: draw how it moves, a falling line closes it.";
    case 1: return "Takes away what is below it (a low cut). EQ Line: over the whole song. EQ Brush: draw how it moves, a rising line thins the sound out.";
    case 2: return "Leaves a band and takes away what is below and above it. EQ Brush: draw how the band moves.";
    case 3: return "Takes away one narrow place.";
    case 4: return "Cuts or boosts around one frequency.";
    case 5: return "Cuts or boosts everything below it. EQ Brush: draw how its corner moves.";
    case 6: return "Cuts or boosts everything above it. EQ Brush: draw how its corner moves.";
    default: return "Changes the phase, not how loud anything is.";
  }
}

void paintShape(PaintContext& ctx, const IRect& r, uint32_t type, Rgba colour) {
  const float w = ctx.scale.exact(14.0f), h = ctx.scale.exact(9.0f);
  const float x = static_cast<float>(r.x) + 0.5f * (static_cast<float>(r.w) - w), y = static_cast<float>(r.y) + 0.5f * (static_cast<float>(r.h) - h);
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, 1.0f});
  panel::typeGlyph(p, {x, y, x + w, y + h}, type, ctx.scale.exact(1.4f), colour);
}

std::vector<MenuItem> shapeMenu(uint32_t now, const std::function<void(uint32_t)>& pick) {
  std::vector<MenuItem> items;
  for (const uint32_t type : kShapes) {
    MenuItem i = MenuItem::item(shapeName(type), [pick, type] { pick(type); });
    i.checked = type == now, i.info = std::string(shapeHelp(type));
    i.icon = [type](PaintContext& ctx, const IRect& r, Rgba ink) { paintShape(ctx, r, type, ink); };
    items.push_back(std::move(i));
  }
  return items;
}

ShapeChip::ShapeChip(std::string name) : Control(std::move(name)) {
  setFocusable(false);
  type_ = kBell + 1;
  set(kBell);
}

void ShapeChip::set(uint32_t type) {
  if (std::exchange(type_, type) == type) return;
  setInfo(shapeName(type), std::string(shapeHelp(type)) + " Click for the other shapes: what the EQ tools draw next, and what a selected line is.");
  markDirty();
}

void ShapeChip::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const IRect r = rect();
  const VisualState v = visualState();
  Rgba fill = th->field.fill;
  if (v.pressed) fill = paint::pressOf(fill);
  else if (v.hover && !v.disabled) fill = paint::hoverOf(fill);
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), fill, th->field.border);
  const Rgba ink = v.disabled ? th->text.disabled : th->text.primary;
  const int32_t edge = ctx.scale.px(4.0f), glyph = ctx.scale.px(14.0f), arrow = ctx.scale.px(10.0f);
  paintShape(ctx, {r.x + edge, r.y, glyph, r.h}, type_, ink);
  const float tx = static_cast<float>(r.right()) - ctx.scale.exact(6.5f), ty = static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h), h = ctx.scale.exact(3.0f);
  ctx.dl.addTriangleFilled({tx - h, ty - h * 0.6f}, {tx + h, ty - h * 0.6f}, {tx, ty + h * 0.8f}, v.disabled ? th->text.disabled : th->text.secondary);
  if (ctx.res.uiFonts == nullptr || r.w < ctx.scale.px(0.5f * (kNamed + kBare))) return;
  paint::text(ctx, ctx.res.uiFonts->small, r, shapeName(type_), ink, TextAlign::Left, 2 * edge + glyph, arrow + edge);
}

bool ShapeChip::onPointer(const PointerEvent& e) {
  if (e.type != PointerType::Down || (e.button != PointerButton::Left && e.button != PointerButton::Right)) return false;
  openContextMenu(*this, {static_cast<float>(rect().x), static_cast<float>(rect().bottom())}, shapeMenu(type_, [this](uint32_t type) {
                    if (onPick) onPick(type);
                  }));
  return true;
}

}  // namespace pq::views::visualizer
