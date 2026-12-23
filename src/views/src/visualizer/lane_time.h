#pragma once

// VS.15: where in the picture a track's lanes are heard. A lane plays at its own ticks, on the sound that is written there. Behind
// the devices comes the Track Delay, and a print has a sound where it is heard: that much later (VisualizerSource::late). So a
// stroke is written that much before the place it is painted at, and what the lanes do is drawn that much after it. When the
// delay is changed a stroke stays on its sound, and moves in the picture with it, as all automation of a track does.
//   whose      of a track's own print and a group's own (VisualizerChain::after is one). In the prints of what goes INTO a chain, and
//              in those that are laid over them (gain, added), nothing of its Track Delay is in yet: there a lane is where it is.
//              Under a sum that has it in, they are all read that much earlier (PrintPicture::Chain::late).
// UI thread.

#include <cmath>
#include <memory>
#include <utility>

#include "pq/document/model.h"

namespace pq::views::visualizer {

class LaneTime {
public:
  LaneTime() noexcept = default;  // a lane is heard where it is
  // `late` seconds after it; below 0: before it.
  LaneTime(std::shared_ptr<const doc::Timeline> timeline, double late) {
    if (late == 0.0 || timeline == nullptr) return;
    const TempoMap& tempo = timeline->tempoMap;
    if (tempo.segmentCount() == 1) ticks_ = tempo.secondsToTicks(late);  // (one tempo: as many ticks everywhere)
    else late_ = late, timeline_ = std::move(timeline);
  }
  double heard(double lane) const noexcept { return timeline_ == nullptr ? lane + ticks_ : moved(lane, late_); }
  double lane(double heard) const noexcept { return timeline_ == nullptr ? heard - ticks_ : moved(heard, -late_); }
  bool none() const noexcept { return timeline_ == nullptr && ticks_ == 0.0; }
  friend bool operator==(const LaneTime& a, const LaneTime& b) noexcept {
    return a.ticks_ == b.ticks_ && a.late_ == b.late_ && (a.timeline_ == b.timeline_ || (a.timeline_ != nullptr && b.timeline_ != nullptr && *a.timeline_ == *b.timeline_));
  }

private:
  double moved(double tick, double seconds) const noexcept {
    if (!(std::fabs(tick) < 1e15)) return tick;  // (without end)
    const double whole = std::floor(tick);
    const TempoMap& tempo = timeline_->tempoMap;
    return tempo.secondsToTicks(tempo.ticksToSeconds(static_cast<Ticks>(whole)) + seconds) + (tick - whole);
  }
  double ticks_ = 0.0;
  double late_ = 0.0;                              // where the tempo changes: seconds
  std::shared_ptr<const doc::Timeline> timeline_;
};

}  // namespace pq::views::visualizer
