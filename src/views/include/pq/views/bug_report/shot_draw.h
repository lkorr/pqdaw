#pragma once

// SD.1: drawing on a screenshot of the bug report. A click on a new shot in the F12 panel puts this over the whole window:
// the shot at its own size (smaller only when the window is smaller), a tool bar floating over it.
//
//   Pen P · Arrow A · Line L · Box B · Circle C · Eraser E     colours 1-8, three widths
//   Undo Ctrl+Z · Redo Ctrl+Y, Ctrl+Shift+Z · Clear · Move bar (top / bottom) · Done Esc, Enter
//
// Shift: a square, a round circle, a line at a multiple of 45°. The eraser takes away the marks it touches. The bar gets
// out of the way while a line is drawn under it. What is drawn is in the draft at once; the pictures get it when the
// report is written. The shot is one texture made when the layer opens and freed when it closes; nothing runs in between
// but a repaint per pointer move of a drag.

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/texture_pool.h"
#include "pq/views/bug_report/bug_report.h"

namespace pq::views::bugreport {

class ShotDraw final : public ui::Control {
public:
  ShotDraw(Draft& draft, std::function<void()> done);
  ~ShotDraw() override;

  void open(size_t shot);  // takes the focus
  void close();
  size_t shot() const noexcept { return shot_; }

  MarkTool tool() const noexcept { return draft_.markStyle.tool; }
  void setTool(MarkTool t);
  void setColor(size_t index);
  void setWidth(size_t index);
  void undo();
  void redo();
  void clear();
  void moveBar();

  // Where the shot is on screen, and a window position in the shot's pixels.
  ui::IRect pictureRect() const noexcept;
  ui::Vec2 toPicture(ui::Vec2 p) const noexcept;
  const ui::Widget& bar() const noexcept;

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool onKey(const ui::KeyEvent& e) override;
  void onCaptureLost() override;
  void onInteractionCancelled() override;

private:
  class Bar;
  class Swatches;
  Shot* current() noexcept;
  float scale() const noexcept;  // window px per px of the shot
  void remember();               // an undo step
  void erase(ui::Vec2 at);
  void endGesture(bool keep);
  void updateBar();
  void freeTexture() noexcept;

  Draft& draft_;
  std::function<void()> done_;
  size_t shot_ = 0;
  std::optional<Mark> drawing_;
  bool erasing_ = false, erased_ = false;  // erased_: this press's undo step is made
  std::vector<std::vector<Mark>> undo_, redo_;
  bool barBelow_ = false;
  Bar* bar_ = nullptr;
  ui::TextureId texture_ = 0;
  std::shared_ptr<ui::TexturePool> pool_;
};

}  // namespace pq::views::bugreport
