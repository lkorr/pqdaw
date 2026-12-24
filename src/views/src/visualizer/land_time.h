#pragma once

// VS.23: which part of the song lies where in the turned picture's box (turn_view.h). The box' time runs on while the song plays
// in a loop, so nothing in it jumps where the song does:
//
//              behind now                      now                  to come
//   box    ──────┬──────────────────────────────┃──────────────────┬────────────────▶
//   song    … 16 │ 9   10   11    the loop      12   13   14   15  │ 9   10 …
//            seam: it came back from 17 to 9                seam: it will go back there
//
//   box ticks  at now, and as far as the song runs on from there on either side, they are the song's own ticks. Over a seam they
//              count on, so there they are off by a loop's length, twice that over the next one, and so on. When the song goes back
//              to the loop's beginning, everything that is there moves by the loop's length with it (cross()), box and all.
//   behind     what was played, as often as it was: it is known only by having seen it.
//   to come    what will be, if nobody touches anything: the loop round and round; without one, or behind its end, the song.
//
// UI thread. Pure: no view, no document.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace pq::views::visualizer {

class LandTime {
public:
  static constexpr size_t kMostSeams = 512;  // behind now; what is before them counts as one stretch
  // The box' ticks [from, to): the song there is box tick + `by`.
  struct Stretch {
    double from = 0.0, to = 0.0, by = 0.0;
    double song(double box) const noexcept { return box + by; }
    double box(double song) const noexcept { return song - by; }
  };

  // The song's tick at a place of the box, and the stretch it is in (its ends: where the song jumps; without end: ± infinity).
  double song(double box) const noexcept { return box + at(box).by; }
  Stretch at(double box) const noexcept {
    const double start = seams_.empty() ? -kEnd : seams_.front().at;
    if (box < start) {
      // (the seams fall: the first one that is at or before it is where its stretch begins)
      const auto next = std::partition_point(seams_.begin(), seams_.end(), [&](const Seam& s) { return s.at > box; });
      const Seam& last = *std::prev(next);
      return {next == seams_.end() ? -kEnd : next->at, last.at, last.by};
    }
    if (!turns()) return {start, kEnd, 0.0};
    const double length = to_ - from_;
    if (box < to_) return {start, to_, 0.0};
    const double times = std::floor((box - to_) / length) + 1.0, begins = from_ + times * length;
    return {begins, begins + length, -times * length};
  }
  // What lies in [a, b), from the back to the front: f(Stretch), cut to there.
  template <class F>
  void each(double a, double b, F&& f) const {
    for (double x = a; x < b;) {
      Stretch s = at(x);
      s.from = x, s.to = std::min(s.to, b);
      if (!(s.to > x)) break;
      x = s.to;
      f(static_cast<const Stretch&>(s));
    }
  }
  // Every place of [a, b) where the song's `tick` is: f(box tick).
  template <class F>
  void places(double tick, double a, double b, F&& f) const {
    each(a, b, [&](const Stretch& s) {
      if (const double x = s.box(tick); x >= s.from && x < s.to) f(x);
    });
  }

  // ---- the transport ----
  // Playing at `now` with this loop (to ≤ from: none). Behind its end it is never gone back from.
  void play(double now, double from, double to) noexcept {
    from_ = from, to_ = to, now_ = now;
  }
  bool turns() const noexcept { return to_ - from_ >= 1.0 && now_ < to_; }  // it will go back
  // It went from the loop's end back to its beginning. Returns how far everything that is there has moved (below 0).
  double cross() {
    const double back = from_ - to_;
    for (Seam& s : seams_) s.at += back, s.by -= back;
    seams_.insert(seams_.begin(), {from_, -back});
    if (seams_.size() > kMostSeams) seams_.pop_back();
    return back;
  }
  // Something else happened: what is behind now is what the song has there.
  void forget() noexcept { seams_.clear(); }
  void stop() noexcept { seams_.clear(), from_ = to_ = 0.0; }
  size_t seams() const noexcept { return seams_.size(); }

private:
  static constexpr double kEnd = HUGE_VAL;
  struct Seam {
    double at = 0.0, by = 0.0;  // where; what lies before it (down to the next one) is the song's box tick + by
  };
  std::vector<Seam> seams_;  // the newest first
  double from_ = 0.0, to_ = 0.0, now_ = 0.0;
};

}  // namespace pq::views::visualizer
