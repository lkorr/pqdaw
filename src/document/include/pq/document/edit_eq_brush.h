#pragma once

// VS.5: brush strokes in the lanes of an EQ (paint_eq.h PaintTarget, eq_brush.h): written, read back, moved, made stronger, removed.
//
// WHOSE BANDS. The EQ may be the user's own, with bands and automation of theirs. A band that a stroke made carries a mark, a
// setting of its group (modules_eq.h kBandStrokesSetting), and only marked bands are read as strokes, taken for new ones and
// removed when they are empty. The mark is part of the document: undo, copy and paste, a saved project keep it as they keep the
// band. What the user does to a marked band on the EQ's own panel holds:
//   its Frequency or Q turned   the strokes without a lane there go with it: they are what is heard
//   its Gain turned             the lane is off until automation is let on again (ViewContext::automationOverrides), or a stroke of this
//                               EQ is painted, moved or changed in the Visualizer: all of them are on again then
//   its gain lane removed       no strokes any more; at 0 dB the band is free for new ones, turned up it is the user's
//   another type, more stages, a Mix, a sidechain, another Ratio (VS.11)   for the strokes that are in it; new ones do not go into it
//   its Attack, its Release     for all of its strokes, also for new ones
//   a cable or other automation on it   as with another type, and it is not removed with its last stroke
// Two rules are behind that (VS.13):
//   DRAWING never takes over what the user can't see in the strip. (Attack and Release are the exception: they change when a stroke acts,
//   not what it does.)
//   MOVING never changes anything but place. A stroke stays in its own band; where another one is in the way there, it goes into a band
//   that is set just like it, or into a copy of it (its blocks, the cables into it, its automation). What has a lane on Frequency, Q,
//   Threshold, Ratio, Attack or Release takes its stretch of it along; any other automation plays on where it is in the song.
//
// A STROKE is the stretch between two moments where a band's gain is 0 dB. Nothing else about it is stored: it is read from the
// gain lane each time, so what an undo, a clip that took its automation along or a hand in the lane makes of it is what there
// is. A stroke of several bands (a tall or a forked one) writes all of them from the same tick to the same tick, and stretches
// that agree in both (and in cut or boost, in static or dynamic and in what they hear) are read as one stroke; edit one of its lanes
// at the ends, or give one of its bands a sidechain, and it falls apart into two.
//
// When the lanes were edited by hand, what holds is:
//   a line across 0 dB          ends the stroke there and begins one the other way (cut | boost), at the tick it crosses
//   no 0 dB before or after     it reaches to the song's start, or on without end (`endless`: the lane holds its last value). An
//                               endless one can be made stronger and removed, not moved (there is nothing to move it past);
//                               its band is not free for others
//   no Frequency or Q lane      the knob's value (that is also how a stroke that needs none is written)
//   the band switched off       not a stroke (it is not heard), and not used for new ones
// Whatever lies between strokes in the Frequency and Q lanes is never heard (0 dB): a new stroke replaces a little of it on either
// side (kBrushLead), so its frequency stands before its gain rises: the engine takes 20 ms to follow a jump.
//
// ROOM. Strokes that do not overlap in time share a band, whichever gesture they come from: what an EQ's 32 bands bound is how
// many sound at one moment, not how many there are in a song (strokeRoom).
//
// DYNAMIC (VS.11, modules_eq.h "DYNAMIC BAND"). A stroke is static or dynamic as its bands are: a new one goes into bands of its
// kind only. A dynamic one writes the Threshold over its stretch too, as it writes Frequency and Q; each of its parts has its own,
// since each hears what is at its own frequency.
//
// Every builder makes ONE undo step. Not RT code (UI thread).

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/eq_brush.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

inline constexpr Ticks kBrushLead = kPpq / 4;    // at most; half of the gap when that is less
inline constexpr Ticks kBrushGap = kPpq / 8;     // strokes closer than this (60 ms at 120 BPM) share a band only when there is no other
inline constexpr double kBrushZeroDb = 0.01;     // a gain this small is 0 dB
inline constexpr float kStrokeRest = 0.5f;       // … and as a point of a gain lane: where there is no stroke

struct PaintedStroke {
  struct Part {
    DeviceId band;
    double hz = 0.0, q = 0.0, db = 0.0;  // where its gain is largest
    std::optional<double> threshold;     // … dB; none: a static band
    friend bool operator==(const Part&, const Part&) noexcept = default;
  };
  Ticks from = 0, to = 0;    // its two zeros (endless: `to` is the lane's last point)
  bool endless = false;
  std::vector<Part> parts;   // from low to high
  double db() const noexcept;  // the largest of its parts' (signed)
  std::optional<double> threshold() const noexcept;  // that part's
  // The same stroke, for a selection that is looked up again after an edit: the same bands from the same tick to the same.
  bool same(const PaintedStroke& o) const noexcept;
  bool covers(double tick) const noexcept { return tick >= static_cast<double>(from) && (endless || tick <= static_cast<double>(to)); }
};
// All strokes of the EQ, by their beginning.
std::vector<PaintedStroke> paintedStrokes(const PaintEq& eq);
// The gain lanes of the bands on `track` that hold strokes: what leaves a gap in them leaves 0 dB (a clip that takes its automation
// along: ops::moveClips).
std::vector<LaneId> strokeGainLanes(const Project& p, TrackId track);
// What the parts of `s` do at (tick, hz), dB; moved by `octaves` and scaled by `gain` (what an edit would make of it).
double strokeDb(const PaintEq& eq, const PaintedStroke& s, double tick, double hz, double octaves = 0.0, double gain = 1.0) noexcept;
// The stroke a click at (tick, hz) means: the one that does the most there, if that is at least a third of its own largest
// (nullptr: none).
const PaintedStroke* strokeAt(const PaintEq& eq, std::span<const PaintedStroke> strokes, double tick, double hz) noexcept;

// How many bands a new stroke from `from` to `to` can have on that EQ (none yet: `eq` is empty), and what to say when there is none.
// `dynamic`: a dynamic one (VS.11): it shares bands with its own kind only.
uint32_t strokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic = false);
std::string noStrokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic = false);

namespace ops {

// `fit` into the EQ of `target` (paintEqOf; made when missing). Each of its tracks takes a band of the brush's whose gain is 0 all
// the while (one that already stands at its frequency and Q first: no lane to add, nothing to compile), else a new band.
// Refused: paintRefusal; more bands at once than an EQ has (strokeRoom). Edit::devices: the EQ, then the bands.
// `thresholds`: a dynamic stroke, dB for each of the fit's tracks (none: a static one).
EditResult paintStroke(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds = {});
// `s` as paintedStrokes read it from the same `p` (Error: it is not there any more).
// Later by dt (not before the song's start) and higher by `octaves` (its loudest frequencies stay within 20 Hz … 20 kHz): in its
// own bands where they are free there, else in others that are set like them (MOVING, above). Refused for an endless one.
EditResult moveStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, Ticks dt, double octaves);
// Its largest dB becomes `db` (within ±24, the sign too: a cut turned into a boost), every part in proportion.
EditResult setStrokeDb(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, double db);
// Dynamic with these thresholds, one for each of its parts; none: static. One that is of that kind already keeps its bands; one that was not
// is as a new one of its Type: without a sidechain, at the Ratio the strip reckons with. Refused for an endless one.
EditResult setStrokeThreshold(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, std::span<const double> thresholds);
// Its gains are 0 dB again; a band of the brush's without any stroke left is removed (it would cost CPU for nothing).
EditResult deleteStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s);

}  // namespace ops
}  // namespace pq::doc
