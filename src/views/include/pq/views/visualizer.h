#pragma once

// VS.2 (docs/plans/VS.md): the Visualizer, a floating window in which every track's sound is a source of its own colour
// (src/visualizer/visualizer_window.h). It needs ViewContext::setVisualizerPort (pq/views/visualizer_port.h). UI thread.

#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

// Opens it over `from`'s tree, at the place it was last (ViewPrefs); open already: closes it. Nothing without a port.
void toggleVisualizer(ui::Widget& from, ViewContext& ctx);
bool visualizerOpen(const ui::Widget& from) noexcept;
class Shell;
// VS.1: the view.toggleVisualizer action (Ctrl+Alt+V, View > Visualizer), over the shell.
void installVisualizer(Shell& shell);

}  // namespace pq::views
