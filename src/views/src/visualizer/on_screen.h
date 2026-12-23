#pragma once

// VS.2: whether a view of the Visualizer is there to be looked at, moving or not: the one place that decides it. Never "was
// it painted lately": a stopped window stands still and must keep looking, or Play would begin unwatched.
//   placed     it has its place in the open window. The window looks at the sources (VisualizerPort::look) while one of its
//              views is: the print is a recording of the song, so it goes on while the application is minimised (VS.3).
//   onScreen   and somebody can see it: a minimised application shows nothing (UiTree::setPresented, AQ.9). A view follows
//              playback and draws only then. Back on the screen nothing is laid out, only painted: what it missed it asks
//              for in arrange() and in paint().

#include "pq/ui/widget.h"

namespace pq::views::visualizer {

inline bool placed(const ui::Widget& w) noexcept {
  const ui::UiTree* t = w.tree();
  if (t == nullptr) return false;
  for (const ui::Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return !ui::intersect(w.rect(), {0, 0, static_cast<int32_t>(t->width()), static_cast<int32_t>(t->height())}).empty();
}

inline bool onScreen(const ui::Widget& w) noexcept {
  const ui::UiTree* t = w.tree();
  return t != nullptr && !t->shownPart(w, w.rect()).empty();
}

}  // namespace pq::views::visualizer
