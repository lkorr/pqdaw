// The playhead between two reports (VS.26): pq/app/playhead_clock.h describes it.
#include "pq/app/playhead_clock.h"

#include <algorithm>
#include <cmath>

namespace pq::app {

namespace {
constexpr double kHostHz = 1e7;  // engine::qpcNow100ns
}  // namespace

void PlayheadClock::posted(uint64_t commands, bool moves, bool holds) noexcept {
  if (!moves) return;
  if (!holds) holds_ = false;
  else if (shown_ && ran_ && count_ != 0) holds_ = true, before_ = seen(count_ - 1);
  from_ = commands;
  count_ = 0;
  ran_ = false;
}

void PlayheadClock::report(const engine::TransportReport& r) noexcept {
  if (r.commands >= from_) holds_ = false;  // (also without a device: the tail of a project whose tab was left)
  if (r.hostTime == 0.0) {  // no device: nothing to run on with
    count_ = 0;
    set_ = false;
    return;
  }
  if (r.commands < from_) return;
  if (count_ != 0 && r.frame < seen(count_ - 1).frame) count_ = 0;  // another engine
  if (count_ == kReports) ++first_, --count_;
  ring_[(first_ + count_++) & (kReports - 1)] = r;
}

// Where the song is at engine frame `frame`, at or after r's.
PlayheadClock::Place PlayheadClock::run(const engine::TransportReport& r, double frame, const TempoMap& map, double sampleRate,
                                        uint64_t& pass) const noexcept {
  pass = r.loopWraps;
  Place p{r.tick, std::numeric_limits<double>::infinity()};
  if (!r.playing && !r.countingIn) return p;
  const double since = (frame - static_cast<double>(r.countingIn ? r.playsFrom : r.frame)) / sampleRate, played = std::max(0.0, since);
  // A tempo edit the engine has not taken yet (`map` is the document's): until then it goes on at the tempo it reported.
  const double own = 60.0 / (r.bpm * static_cast<double>(kPpq));
  const bool before = std::fabs(map.bpmAt(r.tick) - r.bpm) > 1e-3 * r.bpm;
  const auto seconds = [&](Ticks t) { return before ? static_cast<double>(t) * own : map.ticksToSeconds(t); };
  double at = seconds(r.tick) + played;
  if (r.loopEnd > r.loopStart && r.tick < r.loopEnd) {  // (from behind its end it runs on)
    const double start = seconds(r.loopStart), end = seconds(r.loopEnd), length = end - start;
    if (at >= end && length > 0.0) {
      const double times = std::floor((at - end) / length);
      at -= (times + 1.0) * length;
      pass += static_cast<uint64_t>(times) + 1;
    }
    p.jumpsIn = std::max(0.0, end - at) + played - since;  // (and what is left of a count-in)
  }
  if (played > 0.0) {
    const double tick = before ? at / own : map.secondsToTicks(at);
    p.tick = std::max(static_cast<Ticks>(std::floor(tick + 1e-6)), pass == r.loopWraps ? r.tick : r.loopStart);
    if (r.loopEnd > r.loopStart && r.tick < r.loopEnd) p.tick = std::min(p.tick, r.loopEnd - 1);  // (its end is its beginning)
  }
  return p;
}

PlayheadClock::Place PlayheadClock::at(int64_t now, const Real& real, const TempoMap& map, double sampleRate, uint32_t blockFrames) noexcept {
  const double t = static_cast<double>(now) / kHostHz;
  Place p{real.tick, std::numeric_limits<double>::infinity()};
  if (count_ == 0) {  // no device, or the engine has not taken the last jump yet
    if (holds_ && !real.running) {
      uint64_t pass = 0;
      const Place least = run(before_, static_cast<double>(before_.frame) + static_cast<double>(blockFrames), map, sampleRate, pass);
      if (pass < pass_ || (pass == pass_ && least.tick < tick_)) tick_ = least.tick, pass_ = pass;
      p.tick = tick_;
    }
    tick_ = p.tick, shown_ = true, ran_ = false;
    return p;
  }
  if (!real.running) {
    tick_ = p.tick, shown_ = true, ran_ = false;
    return p;
  }
  // The clock: what the newest report says, taken over gently.
  const engine::TransportReport& last = seen(count_ - 1);
  const double zero = last.hostTime / kHostHz - static_cast<double>(last.frame) / sampleRate;
  if (!set_ || std::fabs(zero - zero_) > kReset) zero_ = zero;
  else zero_ += (zero - zero_) * (1.0 - std::exp(-std::max(0.0, t - askedAt_) / kFollow));
  set_ = true;
  askedAt_ = std::max(askedAt_, t);
  const double rendered = static_cast<double>(last.frame) + static_cast<double>(blockFrames) + last.lateFrames + kBeyond * sampleRate;
  double frame = std::min((t - zero_) * sampleRate, rendered);
  const bool on = ran_;  // it goes on from what was shown
  if (on && frame < frame_ && frame_ - frame < kMostHeld * sampleRate) frame = frame_;
  // From the newest report that is due; those before it are done with.
  while (count_ > 1 && static_cast<double>(seen(1).frame) <= frame) ++first_, --count_;
  uint64_t pass = 0;
  p = run(seen(0), frame, map, sampleRate, pass);
  if (on && pass == pass_ && p.tick < tick_ && map.ticksToSeconds(tick_) - map.ticksToSeconds(p.tick) < kMostHeld) p.tick = tick_;
  tick_ = p.tick, pass_ = pass, frame_ = frame, shown_ = true, ran_ = true;
  return p;
}

}  // namespace pq::app
