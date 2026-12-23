#pragma once

// VS.2 (docs/plans/VS.md): what the Visualizer window needs from the app, as the views see it (like TonePort): the sources
// there are, their prints and their newest sound. The app implements it over the engine's taps, one dsp::SourceAnalyzer per
// source and the analysis worker; tests fill a PrintStore with test signals (tests/views/visualizer_fixture.h).
//
// UI thread only (the PrintStore is its own exception: the worker writes it, the UI reads it; pq/dsp/print_store.h).

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/document/ids.h"
#include "pq/dsp/print_store.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::doc {
struct PaintEq;
}

namespace pq::views {

// VS.4: a track's EQs (pq/document/paint_eq.h paintEqs) as they were in what is printed at `revision` and after it, up to the
// next entry's. The window draws a print × (an EQ as it is now / as it was then), so an edit of one is seen without playing.
// One that did not change from one entry to the next is the same object in both.
struct PaintState {
  uint32_t revision = 0;
  std::vector<std::shared_ptr<const doc::PaintEq>> eqs;
};
using PaintLog = std::vector<PaintState>;  // rising

struct VisualizerSource {
  uint32_t source = 0;      // its number in the PrintStore, the same as long as the track lives
  doc::TrackId track;
  doc::TrackId parent;      // the group it is in; invalid: top level
  std::string name;
  uint32_t rgb = 0;         // the track's colour, 0xRRGGBB
  bool group = false;
  bool isReturn = false;
  bool sounds = true;       // it has been heard since it was last edited, or may be (a return without sends: false)
  uint32_t revision = 1;    // its track's edits: what was printed at a lower one is outdated (what is printed now carries it,
                            // or a higher one: the edits since changed only EQs whose doing is known exactly)
  std::shared_ptr<const PaintLog> paint;  // null: not known, nothing is made of its EQs
};

class VisualizerPort {
public:
  virtual ~VisualizerPort() = default;
  // Somebody looks, or nobody does: off, nothing is tapped or analysed. On while the window is open with a view in it,
  // also while nothing plays and nothing moves (the taps must be there when Play starts) and while the application is
  // minimised (what plays is printed, nothing is drawn); off when it closes or its views are hidden. Called when it
  // changes only.
  virtual void look(bool on) = 0;
  // Every track but the master, in the project's order, groups before their members. Valid until the next `changed`.
  virtual std::span<const VisualizerSource> sources() = 0;
  virtual dsp::PrintStore& prints() = 0;
  // The newest analysed column of a source, for the stereo image; null: it is silent or not analysed.
  virtual const dsp::SourceColumn* newest(uint32_t source) = 0;
  // Set by the window. The app calls it (UI thread, at most once per frame) when sources() changed, a revision included,
  // and when something was printed while the transport stands still (the tail of what just stopped, Print Song): while it
  // plays the window looks by itself.
  std::function<void()> changed;
};

}  // namespace pq::views
