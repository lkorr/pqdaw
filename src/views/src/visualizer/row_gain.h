#pragma once

// VS.4 / VS.5: what is done to a source's levels after they were printed: a gain over frequency and song time. The one
// interface the picture asks (PrintPicture::Source, setAll): an EQ (eq_shape.h), still or moving, a stroke that is only being
// painted (PlotTool::preview), and any number of them one after the other (gainProduct) are the same thing to it.
//
// UI thread.

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "lane_time.h"
#include "pq/document/paint_mixer.h"
#include "print_compose.h"

namespace pq::views::visualizer {

// A stretch of the song in ticks; from ≥ to: nothing.
struct TickSpan {
  double from = 0.0, to = 0.0;
  static constexpr TickSpan all() noexcept { return {-std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()}; }
  bool empty() const noexcept { return !(to > from); }
  bool overlaps(double a, double b) const noexcept { return from < b && to > a; }
  TickSpan operator|(const TickSpan& o) const noexcept {
    return empty() ? o : o.empty() ? *this : TickSpan{std::min(from, o.from), std::max(to, o.to)};
  }
  TickSpan operator&(const TickSpan& o) const noexcept { return {std::max(from, o.from), std::min(to, o.to)}; }
};

// VS.49: what one EQ or stroke makes of a power, ±180 dB at the most. Boosts and cuts add up without end, and with a factor that is no number any
// more (or 0) the next one, or a division by it, would be none either.
inline constexpr float kMostFactor = 1e18f, kLeastFactor = 1e-18f, kMostFactorDb = 180.0f;

class RowGain;
using RowGainPtr = std::shared_ptr<const RowGain>;  // null: nothing is done

class RowGain {
public:
  virtual ~RowGain() = default;
  // Where it does anything at all.
  virtual TickSpan acts() const noexcept { return TickSpan::all(); }
  // Where it does something else than `o`: what has to be drawn again when one takes the other's place.
  virtual TickSpan differs(const RowGain& o) const noexcept { return acts() | o.acts(); }
  // Whether `o` is the same thing in another state (two states of one EQ): what is compared with what in a product.
  virtual bool pairs(const RowGain&) const noexcept { return false; }
  // The gains it is the product of; empty: it is one itself.
  virtual std::span<const RowGainPtr> parts() const noexcept { return {}; }
  // The power factor of each of the kRows rows, the same at every tick; null: it moves.
  virtual const float* still() const noexcept { return nullptr; }
  // VS.34: where these are one number for each side (a mixer): those two. null: they are not, or it moves. still() and over() then say what they do to a
  // sound that is as loud on both sides: who has the cells asks a GainRatio, which hands the two out.
  virtual const doc::SideGains* flat() const noexcept { return nullptr; }
  // The factors over the ticks [tick0, tick1), the mean of the power, into `out` (kRows, 32-byte aligned). Returns what it took,
  // in composeColumn's cells (12 ns each).
  virtual uint32_t over(double tick0, double tick1, float* out) const noexcept = 0;
};

// Several, one after the other: null gains left out, none: null, one: itself.
RowGainPtr gainProduct(std::vector<RowGainPtr> gains);
// The same power factors in every row (1 and 1: null).
RowGainPtr gainFlat(const doc::SideGains& sides);
// VS.15: `g`, whose ticks are the lanes', where it is heard (null, or nothing late: itself).
RowGainPtr gainHeard(RowGainPtr g, const LaneTime& time);
// Where `a` does something else than `b` (null: nothing). Of products only the parts that are not the same.
TickSpan differs(const RowGain* a, const RowGain* b) noexcept;

// What was done to a source's print and what is done to it now: the factor by which a printed column is drawn.
//   then · x = heard, now · x = what would be heard: printed · now / then. The gains that are in both cancel out unlooked at.
//   lost   what was cut by more than kLostDb is not in the print any more: what is there leaked from the rows beside it.
//          Where most of a group of 8 rows is such and the cut is gone by kBackDb or more, its bit is set: there is nothing to
//          be predicted from. (A flat gain leaks nothing: it is left out of this.)
//   sides  those that are one number for each side (flat()) are not in `out`, but together in here: with them a cell of the power P and the pan s is
//          P · out · sides.flat() · (1 + sides.lean() · s) (doc::SideGains). So a volume costs one multiplication and only what is panned anew has its
//          pans read. What was 0 then is not divided by: it left nothing to turn up.
class GainRatio {
public:
  static constexpr float kLostDb = 30.0f, kBackDb = 6.0f;
  // now / then over the ticks [t0, t1) into `out` (kRows, aligned; both null: 1) and `sides`. Returns what it took, in composeColumn's cells.
  uint32_t over(const RowGain* now, const RowGain* then, double t0, double t1, float* out, doc::SideGains& sides, uint64_t* lost = nullptr) noexcept;
  // Whether it is the same at every tick.
  bool still(const RowGain* now, const RowGain* then) noexcept;

private:
  void split(const RowGain* now, const RowGain* then) noexcept;
  static constexpr size_t kMost = 64;  // parts of each that are looked at one by one
  const RowGain *up_[kMost], *down_[kMost];
  size_t ups_ = 0, downs_ = 0;
  doc::SideGains sides_;
};

// out[r] = in[r] · by · (1 + lean · the pan of the cell): what is in `in` for both sides together, with what they get each. `pans`: PrintStore's bytes.
void leaned(const float* in, float by, float lean, const int8_t* pans, float* out) noexcept;

}  // namespace pq::views::visualizer
