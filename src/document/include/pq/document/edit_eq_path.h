#pragma once

// VS.42: a filter drawn over time in the Visualizer: the line is where its cutoff is at each moment (a shelf's corner, the middle of a Band
// Pass). It becomes a stroke (edit_eq_brush.h) in the lanes of a band of the brush's, and is moved, changed, copied and removed as one.
//
//   High Pass, Low Pass   the Frequency lane is the line. Outside, the filter is open: its Frequency stands at the end of the knob where it takes
//                         nothing away (modules_eq.h bandTypeOpenAt), so there is nothing to switch and the way in and out is a short sweep
//                         of the cutoff (kPathEdge). It lies before and after the line: all that is drawn is as it is drawn, also from one end of a
//                         loop to the other. On its way in the cutoff is there within an eighth of it and waits: a param's ramp (20 ms, straight
//                         in Hz) begins anew whenever its goal moves, so on its way down from 20 kHz it would be 80 ms late for a line that moves on
//   Low, High Shelf       the Frequency lane is the line, the Gain 0 dB outside and the strength in it, with the same short way in and out
//   Band Pass             a High Pass and a Low Pass `width` octaves apart, written from the same tick to the same: read as one stroke. (The
//                         EQ's own Band Pass has no place where it is open. Two of the EQ's 32 bands.) Its middle stays at 0 dB however near
//                         they are to each other: their Q makes up for it
//
// AGAIN. At a moment there is one filter of a kind: where a line is drawn, the one there of the same kind is no more, and what is left of
// it on either side goes on. With the same slope they become one stroke, which runs over from the old line to the new one; the slope is a
// band's, so with another one the old stroke ends and begins there. A filter that somebody made something else of on the EQ's panel (another
// Ratio, a cable) stays, and the new one is on top. The two sides of a Band Pass are a High Pass and a Low Pass here, too: a drawn Low Pass
// moves its upper side.
//
// Cost: an open filter is a band that stands still (it is not designed anew); one that moves is a moving lane.
//
// Not RT code (UI thread).

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

inline constexpr Ticks kPathEdge = kPpq / 12;   // the way in and out, before and after the line: 42 ms at 120 BPM
inline constexpr Ticks kPathLeast = kPpq / 16;  // a line shorter than that is none

struct EqPath {
  struct Point {
    double tick = 0.0, hz = 0.0;
  };
  uint32_t type = 0;    // a dsp::SvfMode: Low Pass, High Pass, Band Pass, Low Shelf, High Shelf
  uint32_t stages = 1;  // 12 dB per octave each, of a Band Pass on both sides
  double gainDb = 0.0;  // a shelf's
  double width = 2.0;   // a Band Pass': octaves between its two sides
  std::vector<std::vector<Point>> pieces;  // of each the ticks rise; they do not overlap
};
// Whether a kind can be drawn as a line.
constexpr bool pathType(uint32_t type) noexcept { return type <= 2 || type == 5 || type == 6; }
// The cutoffs of its one or two sides (a Band Pass: the lower one first) for a line at `hz`.
struct PathSides {
  uint32_t count = 0;
  uint32_t type[2] = {};
  double hz[2] = {};
  double q = 0.0;
};
PathSides pathSides(const EqPath& path, double hz) noexcept;

// The line of a Band Pass that is there, with its width, strokeType 2 (none: another stroke): changed and drawn over itself it is another one.
std::optional<EqPath> bandPassOf(const PaintEq& eq, const PaintedStroke& s);

// The EQ as paintPath would leave it, and why it can't. New bands have ids that nothing else has.
struct PathTry {
  std::optional<PaintEq> eq;  // none: nothing to draw, or `why`
  std::string why;
};
PathTry tryPath(const std::optional<PaintEq>& eq, const EqPath& path);

namespace ops {
// `path` into the EQ of `target` (made when missing). Edit::devices: the EQ, then the bands. Empty: no piece is long enough. Refused:
// paintRefusal; no band is free for it.
EditResult paintPath(const Project& p, IdSource& ids, const PaintTarget& target, const EqPath& path);
}  // namespace ops
}  // namespace pq::doc
