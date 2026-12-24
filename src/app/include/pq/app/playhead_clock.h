#pragma once

// VS.26: where the playhead is at a moment, for what draws it. The engine reports it once per block (engine::
// TransportReport: at 512 frames every 10.7 ms, a whole device callback's blocks at once), so a line drawn at the last
// report stood still in a third of the frames of a 144 Hz display and moved by one block or two in the others.
//
// The reports say when their block plays (hostTime: the callbacks' jitter is taken out on the audio thread, over the
// whole life of the stream). Between them the engine's time runs on with the host's clock; the position in the song is the
// one of the newest report that is due, run on over the tempo map and round the loop as the engine will play it:
//   jumps     Play, Continue, Locate, Record from a stop and Stop are shown at once, and the line leaves from there when the
//             block that took the command plays. A loop's jump comes when its end plays, not when its block was made; its end
//             itself is never shown. A stop waits for the engine where the line was, but not past what was rendered: that is
//             where it stops at the earliest.
//   onwards   never backwards while it plays on (a clock that is set right, a tempo that slowed down: it waits), and not
//             past what was rendered, but for how late the callbacks come: in a dropout it stands still.
//   unknown   without stamps (offline renders, no device) it is the last report's tick.
// What decides something (recording, where a stop resumes, live clips, sleep) reads the reports, not this.
//
// UI thread; no allocation. A read costs a few map lookups.

#include <array>
#include <cstdint>
#include <limits>

#include "pq/core/time.h"
#include "pq/engine/timeline.h"

namespace pq::app {

class PlayheadClock {
public:
  static constexpr double kFollow = 0.1;    // seconds: how soon a small correction of the clock is taken over …
  static constexpr double kReset = 0.010;   // … and from where on at once
  static constexpr double kBeyond = 0.002;  // seconds past the rendered frames, besides the callbacks' lateness
  static constexpr double kMostHeld = 0.25;  // seconds it waits at most for a position that went back

  // The `commands`-th command was posted. moves: it starts, stops or moves the playhead, so older reports say nothing about
  // where it is from now on (a loop, a punch range, recording switched while playing: they still do). holds: a stop; until
  // the engine has taken it the line stays where it was shown.
  void posted(uint64_t commands, bool moves, bool holds) noexcept;
  // Every report, in order.
  void report(const engine::TransportReport& r) noexcept;

  struct Real {
    Ticks tick = 0;          // the port's own position (the last report's, or where a command not taken yet puts it)
    bool running = false;    // playing or counting in
  };
  struct Place {
    Ticks tick = 0;
    double jumpsIn = std::numeric_limits<double>::infinity();  // seconds until the loop's end (infinite: it runs on)
  };
  // The place at host time `now` (engine::qpcNow100ns). blockFrames: how far apart reports are while it plays.
  Place at(int64_t now, const Real& real, const TempoMap& map, double sampleRate, uint32_t blockFrames) noexcept;

private:
  static constexpr size_t kReports = 64;  // a power of two: a callback of 8192 frames is 32 of them
  const engine::TransportReport& seen(size_t i) const noexcept { return ring_[(first_ + i) & (kReports - 1)]; }
  Place run(const engine::TransportReport& r, double frame, const TempoMap& map, double sampleRate, uint64_t& pass) const noexcept;

  std::array<engine::TransportReport, kReports> ring_{};  // the newest one due and those after it, oldest first
  size_t first_ = 0, count_ = 0;
  uint64_t from_ = 0;    // reports that have taken fewer commands are about the time before a jump
  bool holds_ = false;                 // a stop the engine has not taken yet …
  engine::TransportReport before_{};   // … and the newest report before it
  // The host time of engine frame 0, in seconds: what the reports say, followed.
  double zero_ = 0.0, askedAt_ = 0.0;
  bool set_ = false;
  // What was shown last.
  Ticks tick_ = 0;
  uint64_t pass_ = 0;    // its time round the loop (TransportReport::loopWraps)
  double frame_ = 0.0;
  bool shown_ = false, ran_ = false;  // there is one; and it was running
};

}  // namespace pq::app
