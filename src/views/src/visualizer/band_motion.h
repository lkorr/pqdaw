#pragma once

// VS.10 / VS.11: what the dynamic bands of the shown source's paint EQ do at one moment of the song. Only what MOVES is in here;
// what stands still about a band (frequency, Q, type, its Gain: the most it does, Threshold) is in the document
// (doc::PaintBand, pq/document/paint_eq.h), found by its id.
//
// VS.11 provides it (from the signal of the gain a band applies), VS.10's turning view draws it (turn_view.h): at the front edge
// the sound as it is heard, and over it a faint outline of the level without the band. A track's or group's print was taken after
// its EQ: it is pushed down already, the outline is it less what the band's response at `db` does. The master's sources are
// printed before its EQ (kMaster): there the print is the outline, and the band's response pushes it down. Nothing is analysed.
//
// UI thread.

#include <cstddef>
#include <cstdint>
#include <span>

#include "pq/document/ids.h"

namespace pq::views::visualizer {

struct BandMove {
  doc::DeviceId band;  // its group (doc::PaintBand::id)
  float db = 0.0f;     // the gain it applies at that moment, stages and all: 0 nothing, below 0 it takes away, above 0 it adds
};

class BandMotion {
public:
  virtual ~BandMotion() = default;
  static constexpr uint32_t kMaster = UINT32_MAX;  // as `source`: the master's EQ
  // The moves of the source with the number `source` (VisualizerSource::source) at the tick `tick` of its lanes: what they do to the
  // sound that is written there, whatever latency lies before, in and after the EQ. Where that is in the picture: LaneTime
  // (VS.15). At most out.size(); returns how many. A band that does nothing there, or of which nothing is known (never played,
  // forgotten), is left out.
  virtual size_t at(uint32_t source, double tick, std::span<BandMove> out) const = 0;
  // VS.13: only what the bands were heard to do there as they are now: nothing from before an edit of a Gain or of how it answers (that is
  // in the print, so at() has it), nor of what lies before the playhead. For what says how far a band works (eq_marks.h).
  virtual size_t heard(uint32_t source, double tick, std::span<BandMove> out) const { return at(source, tick, out); }
  // Another number whenever at() may answer differently: a view that finds the same one, at the same tick, draws nothing.
  virtual uint64_t stamp() const noexcept = 0;
};

}  // namespace pq::views::visualizer
