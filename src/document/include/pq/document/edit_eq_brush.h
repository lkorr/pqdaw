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
// ROOM. Strokes that do not overlap in time share a band, whichever gesture they come from: what an EQ's 128 bands bound is how
// many sound at one moment, not how many there are in a song (strokeRoom).
//
// DYNAMIC (VS.11, modules_eq.h "DYNAMIC BAND"). A stroke is static or dynamic as its bands are: a new one goes into bands of its
// kind only. A dynamic one writes the Threshold over its stretch too, as it writes Frequency and Q; each of its parts has its own,
// since each hears what is at its own frequency.
//
// FILTERS AND SHELVES (VS.42, edit_eq_path.h). A band of the brush's may be of another type than a bell. A shelf has a gain, and its strokes
// are as above. A High Pass and a Low Pass have none: their stroke is the stretch where the Frequency is not at the end of the knob where they
// are open (modules_eq.h bandTypeOpenAt). A High Pass and a Low Pass from the same tick to the same are the two sides of a Band Pass
// (strokeType 2). All of it is moved, removed and copied as a bell is; it has a slope (setStrokeStages) instead of a strength
// (kCutStrokeDb stands for one where there has to be a number). Paint does not add up with them.
//
// OVER OTHERS (VS.16). Paint adds up: a new stroke over strokes of its kind (static | dynamic) becomes one with them. What they do and the
// new paint are fitted together (eq_brush.h BrushUnder) from the new stroke's beginning to its end, and up to ten radii of the brush further
// where one of them ends there. The song outside stays as it is: every point of its lanes (a segment is cut where the fit begins or ends).
// strokesUnder says which:
//   it lies over them      somewhere both are at least about a third of their own; what only touches is on top, as two EQs in a row are
//   they are as painted    AS PAINTED, below
//   drawing may use them   the first rule above: none with a sidechain, another Ratio, another type, that a cable moves …, none without an
//                          end; nor with an Attack or a Release of the user's (it may end up in another band)
//   wholly within that     they are dissolved: their bands are free for what comes out of the fit, and go when nothing comes into them
//   longer than that       their bands go on in it, with their own Threshold
//   too many, too fine     BrushFitJob::kMostUnder bells, those with the most in common first; not what the fit can't follow over time
//   no good fit of it all  another way, with less of it or none (StrokeFitJob): the next stroke there tries again
// A cut that a boost takes back is gone, and its band with it. Dynamic: it is Gain, the most a band does, that adds up; its Threshold
// stays: that of the bell that did the most there.
//
// AS PAINTED (VS.16). A new fit writes the lanes of what is under it anew, so it must not touch what somebody set by hand. A band has a mark
// for each of its strokes that is as the brush, or an edit in the strip, left it (kStrokeMarkPrefix): eight digits worked out from its points
// (Gain, Frequency, Q, Threshold, counted from its beginning). A point moved, a segment bent, the knob turned that a stroke without a
// lane stands on: the digits are others, and what is painted there from then on goes on top. Undone, they fit again. The marks are in the
// document as the band's own mark is, and go with a stroke that a clip or an insert of time takes elsewhere as a whole.
//
// Every builder makes ONE undo step. Not RT code (UI thread).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/eq_brush.h"
#include "pq/document/eq_brush_live.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

inline constexpr Ticks kBrushLead = kPpq / 4;    // at most; half of the gap when that is less
inline constexpr Ticks kBrushGap = kPpq / 8;     // strokes closer than this (60 ms at 120 BPM) share a band only when there is no other
inline constexpr double kBrushZeroDb = 0.00001;  // a gain this small is 0 dB. (Between its ends a stroke is never quite that: 0.02 dB of 24, made as
                                                  // weak as it may be, are 0.000017, and it is still one stroke.)
inline constexpr float kStrokeRest = 0.5f;       // … and as a point of a gain lane: where there is no stroke
inline constexpr double kBrushLeastDb = 0.02;     // one that would be weaker goes
inline constexpr double kCutStrokeDb = -12.0;     // VS.42: what a filter without a gain counts as (its marks, finding it)
inline constexpr double kPathLowHz = 20.0, kPathHighHz = 19000.0;  // … how far its cutoff goes: beyond is where it is open

struct PaintedStroke {
  struct Part {
    DeviceId band;
    double hz = 0.0, q = 0.0, db = 0.0;  // where its gain is largest
    std::optional<double> threshold;     // … dB; none: a static band
    Ticks first = 0, last = 0;           // where its line runs: the stroke's ends; of a filter without its way in and out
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
// Its kind, a dsp::SvfMode; 2 (Band Pass): the two sides of one that was drawn. Of bells and shelves together the lowest one's.
uint32_t strokeType(const PaintEq& eq, const PaintedStroke& s) noexcept;
// The lanes of the bands on `track` that say where their strokes are (a Gain; of a High Pass or a Low Pass the Frequency), and where one stands
// when there is none: what leaves a gap in them leaves that (a clip that takes its automation along: ops::moveClips).
struct StrokeLane {
  LaneId lane;
  float rest = kStrokeRest;
  std::vector<LaneId> others;  // of the same band: what a stroke is while it is there
};
std::vector<StrokeLane> strokeLanes(const Project& p, TrackId track);
// What the parts of `s` do at (tick, hz), dB; moved by `octaves` and scaled by `gain` (what an edit would make of it).
double strokeDb(const PaintEq& eq, const PaintedStroke& s, double tick, double hz, double octaves = 0.0, double gain = 1.0) noexcept;
// The stroke a click at (tick, hz) means: the one that does the most there, if that is at least a third of its own largest
// (nullptr: none). A drawn filter or shelf goes first on its line, and last elsewhere; of a Band Pass the line that was drawn is the middle, where it
// takes nothing away: that goes last of all.
const PaintedStroke* strokeAt(const PaintEq& eq, std::span<const PaintedStroke> strokes, double tick, double hz) noexcept;

// What a new stroke of that paint becomes one with.
struct StrokesUnder {
  std::vector<BrushUnder> bells;    // what is fitted with it
  std::vector<PaintedStroke> gone;  // those wholly within it (of each only the bands that are as painted)
  BrushWindow window;               // where the fit begins and ends (BrushFitOptions::window)
  std::vector<BrushUnder> there;    // what sounds there, fitted with it or not: a dynamic stroke has its thresholds from it
};
// (`eq` as read from `p`.) `whole`: strokes that go on for up to ten radii of the brush are found anew from end to end; not where it has to be
// quick (BrushFitOptions::quick): then what is a little beyond stays as well as it was.
StrokesUnder strokesUnder(const Project& p, const PaintEq& eq, const BrushMask& mask, bool dynamic = false, bool whole = true);
// Its fit, a little at a time as BrushFitJob, into that EQ of `p` (empty: none yet). One fit of it all, as strokesUnder says, is most often
// good. Many strokes, cuts and boosts, over each other and on beyond the window a few bells cannot always follow; then, whichever is good
// first or clearly the best: a fit with only those that did not go into the first (what came to lie on top before), or of the new paint by
// itself, on top. So what is there is not made worse by a stroke. The mask outlives this.
// FULL (VS.49): where every band is in use at that moment (kMaxBandsPerChain) and no stroke is under it, the strokes there of the two bands that
// can be one with the least loss are fitted anew together with it, in the bands they had: two that are near each other or do the least. So a stroke is not
// refused as long as two bands there have strokes as painted.
class StrokeFitJob {
public:
  // `rest`: what the strokes in the EQ left over (BrushFit::rest). `quick`: BrushFitOptions::quick, and only the first way or on top.
  StrokeFitJob(const Project& p, const std::optional<PaintEq>& eq, const BrushMask& mask, bool dynamic = false, BrushRest rest = {}, int quick = 0);
  // False: the EQ has no band for it (noStrokeRoom); there is nothing to do then.
  bool room() const noexcept { return !ways_.empty(); }
  bool step(double ms);
  // When it is done: the result, once, and what ops::paintStroke needs with it.
  BrushFit take() { return fit_ ? std::move(*fit_) : BrushFit{}; }
  const StrokesUnder& under() const noexcept { return ways_[best_].under; }
  size_t way() const noexcept { return best_; }
  // FULL: it took two bands of others to make room.
  bool folded() const noexcept { return best_ >= folds_; }

private:
  struct Way {
    StrokesUnder under;
    uint32_t bands = 0;  // new ones, at most
  };
  const BrushMask* mask_;
  BrushRest rest_;
  int quick_;
  std::vector<Way> ways_;
  size_t way_ = 0, best_ = 0, folds_ = SIZE_MAX;  // folds_: from this one on they are such
  std::optional<BrushFitJob> job_;
  std::optional<BrushFit> fit_;
};
// VS.41: of `those` alone (`much`: how much each of them matters) those that may be found anew; the eraser needs no more of them.
StrokesUnder strokesUnder(const Project& p, const PaintEq& eq, const BrushMask& mask, std::span<const PaintedStroke> those, std::span<const double> much, bool dynamic, bool whole);
// Whether there are any from `from` to `to` that it could become one with.
bool strokesToAddTo(const Project& p, const PaintEq& eq, Ticks from, Ticks to, bool dynamic = false);

// How many bands a new stroke from `from` to `to` can have on that EQ (none yet: `eq` is empty) when those of `gone` are not there any
// more, and what to say when there is none. `dynamic`: a dynamic one (VS.11): it shares bands with its own kind only.
uint32_t strokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic = false, std::span<const PaintedStroke> gone = {});
std::string noStrokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic = false);
// VS.49: the bands of `eq` that can take a stroke around `at` while it is painted: free there, and with all their lanes.
std::vector<LiveBells::Band> liveBands(const std::optional<PaintEq>& eq, Ticks at, bool dynamic);

// VS.41: what an eraser makes of the strokes of an EQ (eq_eraser.h).
struct GainAnew {  // of a stroke's gain lane: these points from `from` to `to`
  DeviceId band;
  Ticks from = 0, to = 0;
  std::vector<Breakpoint> gain;
};
struct StrokesErased {
  struct Again {
    BrushFit fit;
    StrokesUnder under;
    bool dynamic = false;
  };
  std::vector<GainAnew> less;
  std::vector<Again> again;  // … and those that were found anew
  Ticks from = 0, to = 0;    // where the eraser was
  bool empty() const noexcept { return less.empty() && again.empty(); }
};

namespace ops {

// `fit` into the EQ of `target` (paintEqOf; made when missing). Each of its tracks takes a band of the brush's whose gain is 0 all
// the while (one that already stands at its frequency and Q first: no lane to add, nothing to compile), else a new band.
// Refused: paintRefusal; more bands at once than an EQ has (strokeRoom). Edit::devices: the EQ, then the bands.
// `thresholds`: a dynamic stroke, dB for each of the fit's tracks (none: a static one). Over others: those that count stay.
// `under`: what it was fitted over (StrokeFitJob::under, of the same `p`; Error: it is not there any more).
EditResult paintStroke(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds = {}, const StrokesUnder& under = {});
// VS.49: A STROKE THAT IS HEARD WHILE IT IS PAINTED. While a gesture of the store is open the stroke, as far as it goes, is laid many times a second in simple
// bells (eq_brush_live.h), each time in place of the last (DocumentStore::dispatchReplacing). None of those may make or remove a thing, or each would be a
// compile:
//   readyStroke     makes what they take, at the press: a reserve of bands that rest, and lanes that say what the knobs say. Nothing is heard of it; one compile
//   layBells        points of the lanes of those bands (ChangeSet::automationOnly), on top of whatever else is there; nothing is marked as painted yet
//   finishStroke    paintStroke into the document of readyStroke, and what was made for nothing (`made`) goes, bands and lanes: the document is what paintStroke alone would have made of the one before the press, but for the ids. Empty: that would have
//                   done nothing (the document of the press is what is wanted then)
struct StrokeNeed {
  uint32_t bands = 0;            // more, that are free
  std::vector<DeviceId> lanes;   // bands that have strokes of the brush, and stand on a knob there
  bool any() const noexcept { return bands > 0 || !lanes.empty(); }
};
// So that `want` bands in `eq` are free as far as `reach` before `from` and after `to`: those that are first, or an EQ had more bands with each stroke.
// `lanes` also has those that are free from `from` to `to` alone (`want` in all, at most): the stroke begins there, in one that was there before it.
StrokeNeed strokeNeeds(const std::optional<PaintEq>& eq, Ticks from, Ticks to, Ticks reach, bool dynamic, uint32_t want);
// `like`: what the first of them will be, as far as that is known. Edit::devices: the EQ, then the new bands (no more than an EQ can have).
struct StrokeLike {
  double hz = 1000.0, q = 1.0;
  std::optional<double> thresholdDb;  // of a dynamic stroke
};
struct StrokeReady {  // what came of it
  std::vector<DeviceId> bands;  // new ones
  std::vector<DeviceId> lanes;  // … that were there, and got lanes: they stay, whatever becomes of those
};
EditResult readyStroke(const Project& p, IdSource& ids, const PaintTarget& target, const StrokeNeed& need, const StrokeLike& like);
EditResult layBells(const Project& p, IdSource& ids, const PaintTarget& target, std::span<const LiveBells::Track> tracks, std::optional<double> thresholdDb = {});
// `now`, `tick`: the EQ as it is heard at the moment, and where: what is heard then stays in its band, so that nothing sweeps from one place to another.
EditResult finishStroke(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds, const StrokesUnder& under, const StrokeReady& made,
                        const PaintEq* now = nullptr, double tick = 0.0);
// `s` as paintedStrokes read it from the same `p` (Error: it is not there any more).
// Later by dt (not before the song's start) and higher by `octaves` (its loudest frequencies stay within 20 Hz … 20 kHz): in its
// own bands where they are free there, else in others that are set like them (MOVING, above). Refused for an endless one.
EditResult moveStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, Ticks dt, double octaves);
// Not of a filter without a gain. Its largest dB becomes `db` (within ±24, the sign too: a cut turned into a boost), every part in proportion. Of less than kBrushLeastDb nothing is left: deleteStroke.
EditResult setStrokeDb(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, double db);
// Dynamic with these thresholds, one for each of its parts; none: static. One that is of that kind already keeps its bands; one that was not
// is as a new one of its Type: without a sidechain, at the Ratio the strip reckons with. Refused for an endless one.
EditResult setStrokeThreshold(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, std::span<const double> thresholds);
// VS.42: another slope (12 dB per octave for each stage) for a shelf or a filter without a gain, of a Band Pass on both sides: in its own bands where
// it is alone in them, else in others, as the slope is a band's. Refused for a bell.
EditResult setStrokeStages(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, uint32_t stages);
// Its bands do nothing there any more; a band of the brush's without any stroke left is removed (it would cost CPU for nothing).
EditResult deleteStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& s);
// VS.41: `what` was worked out for the same `p`. As one undo step, however many bands it is; those without any stroke left are removed, and of the
// others the points on Frequency, Q and Threshold that are far from any stroke now. Empty when `what` is.
EditResult eraseStrokes(const Project& p, IdSource& ids, const PaintTarget& target, const StrokesErased& what);

}  // namespace ops
}  // namespace pq::doc
