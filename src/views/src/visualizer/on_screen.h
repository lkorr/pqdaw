#pragma once

// VS.2: whether a view of the Visualizer is on the screen, moving or not. The one place that decides it: the window looks
// at the sources (VisualizerPort::look) while one of its views is, and a view follows playback only while it is itself.
// Never "was it painted lately": a stopped window stands still and must keep looking, or Play would begin unwatched.
// A minimised application shows nothing (UiTree::setPresented, AQ.9). Back on the screen nothing is laid out, only painted:
// what a view missed it asks for in arrange() and in paint().

#include "pq/ui/widget.h"

namespace pq::views::visualizer {

inline bool onScreen(const ui::Widget& w) noexcept {
  const ui::UiTree* t = w.tree();
  return t != nullptr && !t->shownPart(w, w.rect()).empty();
}

}  // namespace pq::views::visualizer
