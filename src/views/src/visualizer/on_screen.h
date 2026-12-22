#pragma once

// VS.2: whether a view of the Visualizer is on the screen, moving or not. The one place that decides it: the window looks
// at the sources (VisualizerPort::look) while one of its views is, and a view follows playback only while it is itself.
// Never "was it painted lately": a stopped window stands still and must keep looking, or Play would begin unwatched.
// AQ.9: UiTree::shownPart(widget, rect) answers this and knows a minimised window too; until it is in main, a minimised
// window counts as on the screen.

#include "pq/ui/widget.h"

namespace pq::views::visualizer {

inline bool onScreen(const ui::Widget& w) noexcept {
  const ui::UiTree* t = w.tree();
  if (t == nullptr) return false;
  for (const ui::Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return !ui::intersect(w.rect(), {0, 0, static_cast<int32_t>(t->width()), static_cast<int32_t>(t->height())}).empty();
}

}  // namespace pq::views::visualizer
