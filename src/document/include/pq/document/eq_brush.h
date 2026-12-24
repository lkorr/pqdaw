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
//   the mask    (BrushMask, VS.16) builds up like an eraser of low opacity: a place gets as much paint as the brush's dB ROSE there
//               while it came nearer, all the way along the pointer's path. So one pass gives exactly the most any of its dabs
//               gives, whatever the speed; each pass that comes back adds as much again; a click is one dab, standing still adds
//               nothing. To have risen again it must have gone first, by more than EqBrush::back: a hand that trembles adds
//               nothing, along the rim of a hard brush either. At most 24 dB. The way is followed exactly between two
//               pointer events (a dab wherever it crosses a cell of the grid), so a fast hand leaves no gaps. Only this area counts
//               from here on, not how the pointer got there.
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
//   over others (BrushUnder, VS.16) a stroke that lies over strokes that are there adds to them: within a window (from its beginning
//               to its end, and a bounded way on to the ends of others: edit_eq_brush.h strokesUnder) the fit is of what those bells do
//               there AND the new paint, cut or boost alike. A bell that goes on beyond the window keeps its values at its ends, and
//               comes from there gently, so its lanes outside stay as they are, and the work has a bound however long it is. The
//               others are free: they are found anew. Where nothing is left there is no bell, and a stretch without any is 0 dB in
//               all of them.
//   what is left over (BrushRest, VS.16) bells are never quite the paint. Fitted to what bells play, twenty passes would be off by twenty
//               fits' errors, most of them the same way. So each fit says what it is off by (BrushFit::rest), and the next one there is of
//               that too, where it is painted itself and where the bells are that it finds anew (elsewhere it is handed on): it is as far
//               off all that was painted as one fit is. It is not in the document: an EQ that comes from a file, or whose strokes something
//               else changed, is what its lanes say.
//   the points  knob positions (paint_eq.h paintPosition): straight between two points there. The gain through ops::fitAutomation
//               (curved segments), 0 dB at the stroke's two ends and nowhere in between.
//
// Cost: moveTo about 10 µs per dab-width of way (tests: tests/document/test_eq_brush.cpp prints it); the fit under 1 ms for a dab,
// 1 to 10 ms for an ordinary stroke, some 40 where a hundred lie over each other, a few hundred for a wild scribble and up to two seconds
// for one over a whole song: BrushFitJob does it a little at a time. Who can't wait takes BrushFitOptions::quick: fewer moments to find
// the bells by and at most three new ones, 10 to 40 ms whatever was painted, further off (a dB, and more in a scribble). Not RT code; any
// one thread at a time.

#include <array>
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
  double db = -1.0;          // what one pass gives at its centre: negative cuts, positive boosts; within ±24
  double back = 0.25;        // how far it may go back, in radii, and come again without adding: a hand that trembles does
  bool area = false;         // VS.41, the eraser (eq_eraser.h): over frequency it falls off to its rim as over time. (Else as a bell, which has skirts.)
  double halfWidthOct() const noexcept;  // from the centre to half of the dB, as the bell can be (Q 0.1 … 40)
  double q() const noexcept;
  double ramp() const noexcept;          // how much of radiusTicks is fall-off (never none: a gain that jumps clicks)
};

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
  // The pointer is here now (the first call: it was put down). Paints the whole way from where it was. More than one pen: where a loop goes round
  // in the picture, the end of one round and the beginning of the next lie under the brush at once: it has a pen for the round it is in, and one
  // for each beside it. Each goes its own way; what lies under several of them (a loop shorter than the brush) has one pass all the same.
  static constexpr int kPens = 3;
  void moveTo(double tick, double hz, int pen = 0);
  // Taken off: the next place it is put down on, as at first (the song leapt under a pointer that was held).
  void lift(int pen) noexcept { pens_[static_cast<size_t>(pen)].down = false; }
  void lift() noexcept {
    for (Pen& p : pens_) p.down = false;
  }
  bool empty() const noexcept { return count_ == 0; }
  // Where it is 0 dB again on both sides, ticks (`from` may lie before the song's start).
  double from() const noexcept { return lo_ - brush_.radiusTicks; }
  double to() const noexcept { return hi_ + brush_.radiusTicks; }
  // The dB painted there (0: none).
  double db(double tick, double hz) const noexcept;
  // The most anywhere: brush().db after one pass, more where it went again.
  double most() const noexcept;
  // The stroke's dB at `tick` for many rows at once: row i at octave i · octaves / out.size() + half of it above kLowHz.
  void column(double tick, std::span<float> out) const noexcept;
  // Where the paint became more since the last call, in ticks (from ≥ to: nowhere).
  struct Range {
    double from = 0.0, to = 0.0;
  };
  Range takeChanged() noexcept;
  // No more paint than this, dB, lies anywhere from now on: over it nothing changes. (An eraser: once nothing is left.) At first as much as a band has.
  void limit(double db) noexcept;

  // The grid: slice i at sliceTick(i), row r at rowOct(r) octaves above kLowHz.
  int slices() const noexcept { return count_; }
  int rows() const noexcept { return rows_; }
  double step() const noexcept { return step_; }  // ticks
  double rowStep() const noexcept { return rowStep_; }
  double sliceTick(int i) const noexcept { return origin_ + static_cast<double>(first_ + i) * step_; }
  double rowOct(int r) const noexcept { return r * rowStep_; }
  std::span<const float> slice(int i) const noexcept {
    return {cells_.data() + static_cast<size_t>(i + front_) * static_cast<size_t>(pad_), static_cast<size_t>(rows_)};
  }

private:
  struct Pen {
    std::vector<float> given;  // how much of the paint is this pass's: what the brush has to give more than to add to it (empty: never down)
    double dabbed = 0.0;      // where the last dab was, ticks
    double tick = 0.0, oct = 0.0;
    bool down = false;
  };
  void dab(double tick, double oct, Pen& pen);
  template <class F>
  void each(F f) {  // all there is by cells
    f(cells_);
    for (Pen& p : pens_)
      if (!p.given.empty()) f(p.given);
  }
  void cover(int64_t first, int64_t last);  // slices [first, last] exist
  void coarsen();

  EqBrush brush_;
  double step_ = 1.0, rowStep_ = 0.1, q2_ = 1.0;
  int rows_ = 0, pad_ = 0;  // pad_: a slice in memory, a multiple of 8
  double origin_ = 0.0;   // the tick of slice number 0 (the first dab)
  int64_t first_ = 0;     // the number of the first slice held
  int count_ = 0, front_ = 0;  // slices held; free ones before them in cells_
  std::vector<float> cells_;  // the paint
  std::vector<float> y_;
  float peak_ = 1.0f;         // the largest of cells_
  std::array<Pen, kPens> pens_;
  double lo_ = 0.0, hi_ = 0.0;  // where they were
  Range changed_;
  double limit_;  // of a cell
};

// VS.16: a bell that is there and that a new stroke adds to: its three controls as they are (where there is no lane the knob's position).
struct BrushUnder {
  struct Control {
    LanePtr lane;
    double position = 0.5;
    double at(double tick) const noexcept;  // position
  };
  DeviceId band;
  Control frequency, q, gain;
  Ticks from = 0, to = 0;              // it is 0 dB outside (as far as this fit goes: what else its band has there is not of it)
  bool before = false, after = false;  // it goes on where the fit begins, or ends: there it stays as it is, in its band
};
// Where a fit of `mask` over others begins and ends: the song outside is as it was.
struct BrushWindow {
  Ticks from = 0, to = 0;
  int before = 0, steps = 0;  // in slices of the mask: how many before its first one, and all of them
};
// With the ticks [from, to] in it too: strokes that end a little beyond it are fitted whole (strokesUnder).
BrushWindow brushWindow(const BrushMask& mask) noexcept;
BrushWindow brushWindow(const BrushMask& mask, Ticks from, Ticks to) noexcept;
// Whether a fit of `mask` can follow what `under` does over time (a stroke over the whole song cannot follow a dab of a sixteenth: they
// stay two strokes).
bool brushFollows(const BrushMask& mask, const BrushUnder& under) noexcept;

// What was painted and the bells there do not play, dB by place (above "what is left over"). Copies share what they have.
class BrushRest {
public:
  struct Patch {  // what one fit left: slice i at from + i · step ticks, row r at r · rowStep octaves above kLowHz
    double from = 0.0, step = 1.0, rowStep = 0.1;
    int slices = 0, rows = 0;
    std::vector<float> db;
    double to() const noexcept { return from + (slices - 1) * step; }
  };
  static constexpr size_t kMostCells = size_t{1} << 22;  // 16 MB: the oldest go first

  bool empty() const noexcept { return patches_.empty(); }
  bool within(double from, double to) const noexcept;  // something is known there
  void put(std::shared_ptr<const Patch> p);  // it counts where it lies, in place of what was there
  // rows[r] += sign · what is there at `tick`, row r at r · rowStep octaves. False: nothing is known there.
  bool add(double tick, double rowStep, double sign, std::span<float> rows) const noexcept;

private:
  std::vector<std::shared_ptr<const Patch>> patches_;  // the newest last
};

// One band's lanes over the stroke: knob positions, ticks rising. `gain` starts and ends with 0 dB at the stroke's two ends;
// `frequency` and `q` hold one point when they stay where they are, else theirs reach from end to end too.
struct BrushTrack {
  std::vector<Breakpoint> frequency, q, gain;
  // VS.16: this band goes on in it: before the window, after it or both; there its gain is what the band has there, not 0.
  DeviceId band = {};
  bool before = false, after = false;
};
struct BrushFit {
  Ticks from = 0, to = 0;
  std::vector<BrushTrack> tracks;     // from low to high at the loudest moment
  BrushWindow window = {};            // VS.16: … and those that go on in a band: from its beginning to its end
  bool boost = false;                 // what was painted
  std::shared_ptr<const BrushRest::Patch> rest = {};  // … and is not in the tracks
  double heardDb = 0.0;               // the most one hears of that: its average over a third of an octave, at the worst moment
  bool poor = false;                  // that is more than it is meant to be (BrushFitOptions): another way may be better (StrokeFitJob)
  double overDb = 0.0;                // beyond THE CEILING, and beyond what was there: a cut it is there instead of held that down, and none of its bells does
  // The response at (tick, hz) as the lanes give it.
  double db(double tick, double hz) const noexcept;
};
struct BrushFitOptions {
  uint32_t maxBands = 6;  // new ones (those that go on are there already)
  // How far off it may be: this share of the brush's dB, but not less than `audibleDb` over a third of an octave before another
  // band is spent on it, and not less than `toleranceDb` at the worst place before a band has more points.
  double tolerance = 0.15, audibleDb = 1.0, toleranceDb = 0.6;
  BrushWindow window;     // over others: from where to where (StrokesUnder::window); none: brushWindow(mask)
  bool dynamic = false;   // the stroke is (THE CEILING: what is beside it counts otherwise)
  int quick = 0;          // 1: good enough, at once; 2 and 4: twice, four times as coarse, where several can't wait
  double erase = 0.0;     // VS.41: the mask is an eraser's of this strength (eq_eraser.h): wanted is what it leaves of what it is fitted over
};
// The fit a little at a time, for the UI thread. How the work is cut up makes no difference to the result. The mask outlives
// this and stays as it is.
// THE CEILING. All strokes of an EQ together never boost more than kMostBoostDb at any place, nor cut more than kMostCutDb, whatever is
// painted, moved or made stronger, in whatever order: what a fit makes too much of is taken off before it is in the document. What counts:
//   what one can hear        the static strokes, cuts and boosts, and the dynamic ones both at the most they do and at rest, whichever is more
//                            (so a dynamic cut makes no room for a boost)
//   what is there already    stays as it is. Somebody can turn a stroke up by hand beyond it, or take a cut away that lay over boosts: then
//                            what is painted there adds nothing, and nothing gets louder than it was
//   the user's own bands     do not count, nor does a stroke whose band was made something else than a bell
inline constexpr double kMostBoostDb = 24.5, kMostCutDb = 36.0;  // (what is aimed at is 24, and a fit is a little off)
struct BrushBeside {
  BrushUnder is;
  bool alike = true;  // static as the new stroke, or dynamic as it
};
// The gains of `tracks` (one stroke) lowered to that, where it needs it, each by its part in what is too much. `stay`: the strokes beside it;
// `gone`: those that it is there instead of. False: there was nothing to do.
bool holdToCeiling(std::span<BrushTrack* const> tracks, std::span<const BrushBeside> stay, std::span<const BrushUnder> gone, bool dynamic);
// How many times stronger (at most `factor`; < 0: turned round) the stroke of these bells can be.
double strongest(std::span<const BrushUnder> stroke, std::span<const BrushBeside> stay, bool dynamic, double factor);

class BrushFitJob {
public:
  static constexpr size_t kMostUnder = 6;  // bands it can be fitted over
  // `beside`: strokes that are there and stay as they are, on their bands. Only how far it goes takes them into account: THE CEILING, and with
  // those of its kind ±24 dB is all it aims at.
  explicit BrushFitJob(const BrushMask& mask, const BrushFitOptions& options = {}, std::vector<BrushUnder> under = {}, BrushRest rest = {}, std::vector<BrushBeside> beside = {});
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
BrushFit fitBrush(const BrushMask& mask, const BrushFitOptions& options = {}, std::vector<BrushUnder> under = {}, BrushRest rest = {});

// The lanes' response against the mask: the largest difference anywhere, and the root mean square over the painted area.
struct BrushError {
  double worstDb = 0.0, typicalDb = 0.0;
};
BrushError brushError(const BrushMask& mask, const BrushFit& fit);

}  // namespace pq::doc
