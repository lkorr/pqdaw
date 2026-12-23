#pragma once

// VS.2 (docs/plans/VS.md): the Visualizer, a floating window in which every track's sound is a source of its own colour
// (src/visualizer/visualizer_window.h). It needs ViewContext::setVisualizerPort (pq/views/visualizer_port.h). UI thread.

#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

// Opens it over `from`'s tree, at the place it was last (ViewPrefs); open already: closes it. Nothing without a port.
void toggleVisualizer(ui::Widget& from, ViewContext& ctx);
// VS.4b: the same window as the big window of an EQ: what the button on an EQ's own display does. Opens it (one that is open
// stays and comes to the front) with `track` alone, or everything when it is the master's (Project::master), the spectrogram in
// view, the EQ Line tool in hand, and `eq`, the group of an EQ on that track (doc::eqInfo), as the EQ that is edited: that one
// for as long as its track is what is shown. Invalid: the track's own choice (doc::paintEqOf). An EQ that cannot be painted
// (L/R, M/S, rebuilt inside, a frozen track) opens it all the same: the strip names it and says why.
// Nothing without a port: offer no button while ViewContext::visualizerPort() is null.
void openVisualizer(ui::Widget& from, ViewContext& ctx, doc::TrackId track, doc::DeviceId eq = {});
bool visualizerOpen(const ui::Widget& from) noexcept;
class Shell;
// VS.1: the view.toggleVisualizer action (Ctrl+Alt+V, View > Visualizer), over the shell.
void installVisualizer(Shell& shell);

}  // namespace pq::views
