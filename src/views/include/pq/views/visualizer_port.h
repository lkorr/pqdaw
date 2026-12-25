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
#include <utility>
#include <vector>

#include "pq/document/ids.h"
#include "pq/document/paint_mixer.h"
#include "pq/dsp/print_store.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::doc {
struct PaintEq;
}

namespace pq::views {

// VS.4: a track's EQs (pq/document/paint_eq.h paintEqs) as they were in what is printed at `revision` and after it, up to the
// next entry's. The window draws a print × (an EQ as it is now / as it was then), so an edit of one is seen without playing.
// One that did not change from one entry to the next is the same object in both.
// VS.34: and its fader, which goes over all of that in the print of its own.
struct PaintState {
  uint32_t revision = 0;
  std::vector<std::shared_ptr<const doc::PaintEq>> eqs;
  doc::PaintMixer mixer;
};
using PaintLog = std::vector<PaintState>;  // rising

// VS.12: what was printed at one of the revisions [since, until) is as it would sound now, but for the ticks [from, to) (from ≥ to: all
// of it): the edit was undone, or acts only there.
struct StillRight {
  uint32_t since = 0, until = 0;
  double from = 0.0, to = 0.0;
  friend bool operator==(const StillRight&, const StillRight&) = default;
};
using StillRights = std::vector<StillRight>;  // rising
// Whether what was printed at `printed` (≥ 1) over the ticks [t0, t1) sounds different now, where `revision` is up to date.
inline bool outdatedPrint(uint32_t printed, uint32_t revision, const StillRights* still, double t0, double t1) noexcept {
  if (printed >= revision) return false;
  if (still != nullptr)
    for (const StillRight& s : *still)
      if (printed >= s.since && printed < s.until) return s.from < t1 && s.to > t0 && s.from < s.to;
  return true;
}
// The ticks where an EQ does something else in one state than in another one, as {from, to}; from ≥ to: nowhere.
std::pair<double, double> paintDiffers(const doc::PaintEq& a, const doc::PaintEq& b) noexcept;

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
  std::shared_ptr<const StillRights> still;  // of a group or return: older prints that are right all the same; null: none
  double late = 0.0;        // VS.15: its Track Delay as it plays, seconds: what its lanes do at a place in the song is printed that
                            // much later (below 0: earlier)
};

// VS.12: a group or the master: all that goes into its chain as one sound, and what the chain makes of it. All but `after` are prints
// of their own, analysed from the sum of the real signals, never added up from the tracks' prints: what cancels out is gone in them.
//   before   what its members put into it, summed, as it enters the chain
//   after    what leaves it, behind its fader: of a group the print of its own source
//   gain     what the chain does to everything alike (dsp::ChainFit), |G|² per row, printed kGainDb down
//   added    what no such gain explains: a reverb's tail, echoes, a drive's harmonics
// after = before × gain + added; and a member's share of it is its own print × gain.
// VS.15: `after` lies where it is heard, the others where the members do: before the Track Delay of the group (VisualizerSource::late).
struct VisualizerChain {
  static constexpr float kGainDb = -30.0f;
  doc::TrackId track;
  uint32_t before = 0, after = 0, gain = 0, added = 0;  // numbers in the PrintStore
  uint32_t beforeRevision = 1, afterRevision = 1;       // as VisualizerSource::revision; the second for all but `before`
  std::shared_ptr<const StillRights> beforeStill, afterStill;  // as VisualizerSource::still
  std::shared_ptr<const PaintLog> paint;                // its own EQs as they were heard in all but `before`
  std::vector<uint32_t> members;                        // the sources that go into it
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
  // VS.12: a group's chain or the master's. From the first call on it is analysed and printed while somebody looks, `after` and what
  // comes with it from the first call that asks for it (until then only `before` means anything). Null: there is no such chain.
  // Valid until the next `changed`.
  virtual const VisualizerChain* chain(doc::TrackId container, bool after) {
    (void)container, (void)after;
    return nullptr;
  }
  // What is looked at: the tracks of `container` (the master: the top level; invalid: of no single one), with what leaves the chain or
  // without. Of the sums, only the master's (always, while look()) and this one's go on being analysed, and only while `after` what
  // leaves a chain, its gain and what it adds; until the next chain() asks for more. What was printed stays.
  virtual void shows(doc::TrackId /*container*/, bool /*after*/) {}
  // VS.52: only what the chain of a group or of the master adds is heard (what leaves it less what goes in, times one gain a side),
  // as loud as it is in the mix: until it is told otherwise (an invalid id: the song as it is), or by itself once nobody looks, the
  // track is gone, or another project or audio device is there. It is no edit and nothing of it is saved.
  virtual void hearAdded(doc::TrackId /*container*/) {}
  virtual doc::TrackId addedHeard() const { return {}; }
  // Set by the window. The app calls it (UI thread, at most once per frame) when sources() changed, a revision included,
  // and when something was printed while the transport stands still (the tail of what just stopped): while it
  // plays the window looks by itself.
  std::function<void()> changed;
};

}  // namespace pq::views
