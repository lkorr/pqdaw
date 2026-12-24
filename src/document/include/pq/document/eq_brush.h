#pragma once

// VS.5 (docs/plans/VS.md "EQ: brush mode"): what a brush stroke over the spectrogram makes of the paint EQ's bands. Pure
// functions, no document and no UI: the stroke's points in, the lanes' points out (edit_eq_brush.h writes them).
//
//   the brush   a ring on the picture: radiusTicks × radiusOct. One dab IS one bell of the EQ: at its centre the brush's dB, over
//               time a raised cosine down to 0 at the ring (flat in the middle when it is harder), over frequency the
//               response of the bell itself, whose dB are halved radiusOct · (1 − softness / 2) from the centre. A bell's
//               half-gain width does not depend on its gain (|S − 1/S| = 1 / Q there), so
//                   Q = 1 / (2 · sinh(ln 2 · half width in octaves)).
//               So what a dab paints can be played exactly, its skirts included: a bell has skirts whatever is drawn.
//   the mask    (BrushMask) the most any dab on the pointer's way gives, per place: painting over a place again within the stroke
//               adds nothing. The way is followed exactly between two pointer events (a dab wherever it crosses a cell of the
//               grid), so a fast hand leaves no gaps. Only this area counts from here on, not how the pointer got there.
//   the fit     (fitBrush) the bells whose sum comes closest to the mask, each with a frequency, a Q and a gain over time:
//                 1  one band: where the paint is strongest over time (the best path through the mask, moving no more than it
//                    must), centre and width from where half of it is left
//                 2  every band's frequency, Q and gain at every moment together, least squares in dB (Gauss-Newton), held
//                    together over time a little
//                 3  frequency and Q with as few points as the paint allows: one value for the whole stroke if that does,
//                    else straight lines between the fewest points. What counts is what it does to the response, so where
//                    the gain is low they may be anywhere
//                 4  those points and the gains together again
//                 5  another band where most is missing, from 2 on (before 3), while it takes away what one hears: bands are what
//                    is scarce (32 on an EQ, each costs CPU for the whole song), dB are not. Heard is an average over a third
//                    of an octave of more than BrushFitOptions::audibleDb
//                 6  1 to 5 look at every second moment and row of the mask; now all of it, with a point more at the worst place
//                    if that is still too far off, and at last the gains at every moment by themselves
//               The bands of a stroke all begin and end with it: that is how it is found again in the lanes.
//   the points  knob positions (paint_eq.h paintPosition): straight between two points there. The gain through ops::fitAutomation
//               (curved segments), 0 dB at the stroke's two ends and nowhere in between.
//
// Cost: moveTo about 10 µs per dab-width of way (tests: tests/document/test_eq_brush.cpp prints it); the fit under 1 ms for a dab,
// 1 to 10 ms for an ordinary stroke, some 15 for a wild scribble and up to a second for one over a whole song: BrushFitJob does it
// a little at a time. Not RT code; any one thread at a time.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/time.h"
#include "pq/document/model.h"

namespace pq::doc {

struct EqBrush {
  double radiusTicks = 0.0;  // the ring's half axes on the picture
  double radiusOct = 0.0;
  double softness = 1.0;     // 0 … 1: how much of the radius is fall-off
  double db = -3.1;          // at full opacity: negative cuts, positive boosts; within ±24
  double halfWidthOct() const noexcept;  // from the centre to half of the dB, as the bell can be (Q 0.1 … 40)
  double q() const noexcept;
  double ramp() const noexcept;          // how much of radiusTicks is fall-off (never none: a gain that jumps clicks)
};
// Strength 0 … 1 as an eraser's opacity: 0.3 takes 30 % of the level away (× 0.7 = −3.1 dB); a boost is the same dB upwards, so
// it takes back what a cut of that strength did. Near 1 it ends at the EQ's ±24 dB.
double brushDb(double strength, bool boost) noexcept;
double brushStrength(double db) noexcept;  // of |db|: the inverse

// Q of a bell whose dB are halved `octaves` from its centre, and back.
double bellQ(double octaves) noexcept;
double bellHalfWidth(double q) noexcept;
// The analog bell (svf_design.h's prototype, which the EQ's matched design follows): dB at `atHz`.
double bellDb(double hz, double q, double db, double atHz) noexcept;

// The paint of one stroke: |H|² (≥ 1, as a boost; the brush's sign is put back at the end) on a grid of moments × rows.
class BrushMask {
public:
  static constexpr double kLowHz = 20.0, kHighHz = 20000.0;
  static constexpr int kMaxSlices = 8192;  // a longer stroke halves its grid

  explicit BrushMask(const EqBrush& brush);
  const EqBrush& brush() const noexcept { return brush_; }
  // The pointer is here now (the first call: it was put down). Paints the whole way from where it was.
  void moveTo(double tick, double hz);
  // Taken off: the next place it is put down on, as at first (the song leapt under a pointer that was held).
  void lift() noexcept { down_ = false; }
  bool empty() const noexcept { return count_ == 0; }
  // Where it is 0 dB again on both sides, ticks (`from` may lie before the song's start).
  double from() const noexcept { return lo_ - brush_.radiusTicks; }
  double to() const noexcept { return hi_ + brush_.radiusTicks; }
  // The dB painted there (0: none).
  double db(double tick, double hz) const noexcept;
  // The stroke's dB at `tick` for many rows at once: row i at octave i · octaves / out.size() + half of it above kLowHz.
  void column(double tick, std::span<float> out) const noexcept;
  // Where the paint became more since the last call, in ticks (from ≥ to: nowhere; going over it again adds none).
  struct Range {
    double from = 0.0, to = 0.0;
  };
  Range takeChanged() noexcept;

  // The grid: slice i at sliceTick(i), row r at rowOct(r) octaves above kLowHz.
  int slices() const noexcept { return count_; }
  int rows() const noexcept { return rows_; }
  double step() const noexcept { return step_; }  // ticks
  double rowStep() const noexcept { return rowStep_; }
  double sliceTick(int i) const noexcept { return origin_ + static_cast<double>(first_ + i) * step_; }
  double rowOct(int r) const noexcept { return r * rowStep_; }
  std::span<const float> slice(int i) const noexcept {
    return {cells_.data() + static_cast<size_t>(i + front_) * static_cast<size_t>(rows_), static_cast<size_t>(rows_)};
  }

private:
  void dab(double tick, double oct);
  void cover(int64_t first, int64_t last);  // slices [first, last] exist
  void coarsen();

  EqBrush brush_;
  double step_ = 1.0, rowStep_ = 0.1, q2_ = 1.0;
  int rows_ = 0;
  double origin_ = 0.0;   // the tick of slice number 0 (the first dab)
  int64_t first_ = 0;     // the number of the first slice held
  int count_ = 0, front_ = 0;  // slices held; free ones before them in cells_
  std::vector<float> cells_, power_, y_;
  bool down_ = false;
  double tick_ = 0.0, oct_ = 0.0, lo_ = 0.0, hi_ = 0.0;
  Range changed_;
};

// One band's lanes over the stroke: knob positions, ticks rising. `gain` starts and ends with 0 dB at the stroke's two ends;
// `frequency` and `q` hold one point when they stay where they are, else theirs reach from end to end too.
struct BrushTrack {
  std::vector<Breakpoint> frequency, q, gain;
};
struct BrushFit {
  Ticks from = 0, to = 0;
  std::vector<BrushTrack> tracks;     // from low to high at the loudest moment
  // The response at (tick, hz) as the lanes give it.
  double db(double tick, double hz) const noexcept;
};
struct BrushFitOptions {
  uint32_t maxBands = 6;
  // How far off it may be: this share of the brush's dB, but not less than `audibleDb` over a third of an octave before another
  // band is spent on it, and not less than `toleranceDb` at the worst place before a band has more points.
  double tolerance = 0.15, audibleDb = 1.0, toleranceDb = 0.6;
};
// The fit a little at a time, for the UI thread. How the work is cut up makes no difference to the result. The mask outlives
// this and stays as it is.
class BrushFitJob {
public:
  explicit BrushFitJob(const BrushMask& mask, const BrushFitOptions& options = {});
  ~BrushFitJob();
  BrushFitJob(BrushFitJob&&) noexcept;
  BrushFitJob& operator=(BrushFitJob&&) noexcept;
  // Goes on for about `ms`. True: done.
  bool step(double ms);
  // The result, once: when it is done. An empty mask gives no tracks.
  BrushFit take();

private:
  class Work;
  std::unique_ptr<Work> work_;
};
// … and all at once.
BrushFit fitBrush(const BrushMask& mask, const BrushFitOptions& options = {});

// The lanes' response against the mask: the largest difference anywhere, and the root mean square over the painted area.
struct BrushError {
  double worstDb = 0.0, typicalDb = 0.0;
};
BrushError brushError(const BrushMask& mask, const BrushFit& fit);

}  // namespace pq::doc
