#pragma once

// VS.4 / VS.4b / VS.5 (docs/plans/VS.md): painting on an EQ of a track or group, or on the master's. It is an ordinary EQ
// (modules_eq.h), the user's own or one that was made for it; nothing marks it. Its bands are of two kinds:
//   lines     a band without lanes: the same over the whole song (VS.4)
//   strokes   a band with lanes on its Gain, and on its Frequency and Q where they move (VS.5): gain 0 dB outside the strokes
// Ordinary bands and ordinary automation: whatever the EQ's own panel, the lanes or an undo make of them is what is read
// back here; nothing about painting is stored beside them, but for one mark: which bands the brush made (PaintBand::strokes).
//
//   which one      PaintTarget: the EQ that was chosen (the one the Visualizer was opened from, a pick in its menu, the one that
//                  was drawn on before); without one, the last EQ of the chain that is switched on, exact() (below) and at its
//                  end; without such a one the first line makes a new EQ there. VS.49: one that was drawn on (PaintEq::drawn) stays the one
//                  that is drawn on, whatever is put behind it: a limiter, a compressor, a distortion (the picture of an edit is an estimate
//                  then until it is played).
//   at the end     a new one: after everything else of the chain, into the mixer: only the fader comes after it, and all that reaches
//                  the mixer goes through it, also chains side by side. But before a limiter that ends the chain (the Limiter, a plugin
//                  called one), on a track, a group and the master alike: who boosts without an end wants it to be what comes last.
//   what follows   VS.46: one that something was put behind since is still the one, where an EQ before that does what it would do behind
//                  it (EqPlace::Clear): gains, balance, a Stereo Imager, filters, other EQs; not a compressor, a distortion, a reverb, a
//                  delay, a chorus or a tremolo. By the atoms the sound runs through (graph/linear_rule.h) and by what moves them, not
//                  by a module's name. With a band that stands still, and nothing behind it that moves, it is the same to the last
//                  digit; where one of them is automated, as good as the same: a filter's few milliseconds see the other a little
//                  earlier or later, under the 20 ms the engine itself takes to follow a lane. A Stereo Imager in its Linear mode holds
//                  the sound back by 21 ms and has the lanes behind it wait as long (VS.15): before it or behind, a stroke is heard at
//                  its place. One that WIDENS adds a side that comes 8 ms late, through all-passes: strokes act on that part some ms
//                  earlier than behind it, as if they had been moved by 8 ms (-20 dB off in a song full of strokes, 99 of 100 third octaves
//                  of 50 ms within 1.2 dB; tests/app/test_merge_eq_playback.cpp has the bounds). What keeps a sound for longer would be
//                  heard to play the strokes late.
//   a latency      that is reported is none of these: the print has it taken out, so a stroke is printed where its lane has it. But in a group
//                  all ways have to be equally late: nothing holds one back for the other there, and strokes would be heard twice.
//   the picture    a changed stroke is seen as old print x EQ of now / EQ of then until it is played again. Against what is played then, 14 dB
//                  strokes, columns of 10 ms (tests/app/test_visualizer_paint.cpp): nothing behind the EQ, a latency or a Utility: 4.0 dB off
//                  at most, at the strokes' ends, 5 % of the columns by over 0.8; an imager 5.1 and 0.9; one that widens far 8.0 and 2.1.
//                  Bands that stand still: none of that. To outdate the print at every stroke instead would be the worse picture.
//   one of two     VS.46: EQs that painting made and that could change places are put into the first of them by the next line or stroke
//                  (gatherPaintEqs): the same bands, with their automation and cables, one after the other. One that the user made, or
//                  gave a name, or asked for as one more (PaintTarget::fresh), never by itself: eqMerge, ops::mergeEqs.
//   what it does   to a print, and what it would do now, is known band by band: a band with a cable into it or with other
//                  automation than its three controls' is not (PaintBand::known), nor an Output or a Mix that something moves,
//                  nor a DYNAMIC band (VS.11: modules_eq.h): what that one does depends on what it hears;
//                  the others still are. What follows the EQ has to answer to no level (EqPlace::Clear): then a print is made the
//                  sound of now by its response. Under a compressor that is an estimate, beside another path nothing can be told.
//   lanes          that are overridden by hand play the knob: playKnobs.
//   128 bands      kMaxBandsPerChain of the EQ: one more is refused with its message, nothing changes.
//   frozen tracks  their edits are refused (model.h "FROZEN"); paintRefusal says so before the user tries.
// Positions are knob positions (0 … 1), what a lane's points hold: the frequency's follow the display's axis, Q's are
// octaves, the gain's are dB (all straight lines between two points there); paintPosition / paintUnits convert.
//
// Not RT code (UI thread; reading also any thread that has a snapshot). Reading: O(the track's blocks + the wires).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/model.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

// One control of a band over the song.
struct PaintParam {
  DeviceId block;         // its value block
  dsp::Curve curve;       // position → units
  double position = 0.0;  // the knob's: what it is where there is no lane
  LanePtr lane;           // null: none (one without points counts as none)
  double positionAt(double tick) const noexcept;
  double at(double tick) const noexcept;  // Hz, Q, dB
  friend bool operator==(const PaintParam&, const PaintParam&) noexcept;
};

// A cable that lets a dynamic band hear something else than what comes into the EQ.
struct PaintHeard {
  Wire cable;
  bool sidechain = true;  // into its Sidechain (what the panel's picker lays); no: in front of that, into its EQ Input
  friend bool operator==(const PaintHeard&, const PaintHeard&) noexcept = default;
};
// The same sources, as loud, at the same places.
bool sameHearing(std::span<const PaintHeard> a, std::span<const PaintHeard> b) noexcept;

struct PaintBand {
  DeviceId id;           // its group
  uint32_t type = 4;     // dsp::SvfMode (4: Bell)
  uint32_t stages = 1;
  bool active = true;
  bool strokes = false;  // VS.5: the brush made it (kBandStrokesSetting)
  PaintParam frequency, q, gain;
  bool known = true;     // these controls are all it does: no cable into it, nothing else of it automated or rebuilt …
  bool moved = false;    // … which is so here
  // VS.11: it answers to the sound: `gain` is the most it does, from `threshold` on (an invalid block: it never did). Then it is
  // not known either.
  bool dynamic = false;
  PaintParam threshold, ratio, attack, release;
  DeviceId share;        // the block that says how much of it is applied now (BandInfo::dynamics)
  DeviceId sidechain;    // the group a cable from what it is to hear goes into
  std::vector<PaintHeard> hears;  // … and what comes in there while it is dynamic; empty: its own sound
  bool still() const noexcept { return !frequency.lane && !q.lane && !gain.lane && !(dynamic && threshold.lane); }  // a line, not strokes
  friend bool operator==(const PaintBand&, const PaintBand&) noexcept = default;
};

// Whether bands can be drawn into an EQ.
enum class EqForm : uint8_t {
  Plain,    // they can
  Split,    // it works on left and right, or mid and side, apart
  Rebuilt,  // it was rebuilt inside: its bands are not the series an EQ is made of
};
// What becomes of what it does on the way to the track's mixer.
enum class EqPlace : uint8_t {
  Clear,   // all of the track's sound comes out of it, and it does before what follows what it would do behind it (above): so it
           // does to a cell of a print, too
  Under,   // something that follows it is not like that: a compressor, a distortion, a reverb, a chorus
  Beside,  // only a part of the sound comes out of it, or none
};

struct PaintEq {
  DeviceId id;                   // its group
  std::string name;              // the block's ("": as it was made)
  bool nested = false;           // in another group, not a block of the chain itself
  DeviceId next;                 // the block after it (invalid: the mixer, or it leads nowhere)
  EqForm form = EqForm::Plain;
  EqPlace place = EqPlace::Clear;
  bool active = true;
  double outputDb = 0.0;
  double mix = 1.0;              // of what it does; the rest goes by it
  bool outputKnown = true, mixKnown = true;  // no: a lane or a cable moves it
  uint32_t oversample = 1;
  std::vector<PaintBand> bands;  // in series
  bool limited = false;          // nothing between it and the limiter that ends the chain but what lets it pass
  bool painted = false;          // VS.46: painting made it (kEqPaintedSetting; of an older song: the brush made all of its bands), and it has no name
  bool drawn = false;            // VS.49: painting made it, or the brush made some of its bands
  // Whether there is nothing in it but its bands, Output and Mix.
  bool known = true;
  bool told() const noexcept;    // all of what it does is known
  bool exact() const noexcept { return known && place == EqPlace::Clear; }   // what is known of it is not an estimate
  bool tells() const noexcept { return known && place != EqPlace::Beside; }  // what is known of it is at least one
  // The same sound (which ids it has, its name and its neighbours do not count).
  friend bool operator==(const PaintEq&, const PaintEq&) noexcept;
};

// Which EQ of a track (the master's: Project::master's id) is painted on. A track alone: its own choice.
struct PaintTarget {
  TrackId track;
  DeviceId eq;         // this one, while it is an EQ on the track
  bool fresh = false;  // else a new one at the end, also where there is one that would do
  PaintTarget() noexcept = default;
  PaintTarget(TrackId t, DeviceId e = {}, bool f = false) noexcept : track(t), eq(e), fresh(f) {}
  friend bool operator==(const PaintTarget&, const PaintTarget&) noexcept = default;
};

// Every EQ on `track`, in the order of the signal (an EQ inside a group where the group is; those off the chain last).
std::vector<PaintEq> paintEqs(const Project& p, TrackId track);
// VS.46: where a new line or stroke ends up: in that EQ, or in the one it is put into then (ops::gatherPaintEqs).
struct PaintHome {
  PaintEq eq;                   // as it is now
  std::vector<DeviceId> joins;  // the EQs that are put into it
};
// VS.27: all that one reading of a track says. It takes a look at every cable of the project and, at 20 bands, close to 1 ms, and an edit
// is news to many: they share one per document (ViewContext::trackEqs).
struct TrackEqs {
  std::vector<PaintEq> eqs;                  // paintEqs
  std::vector<std::vector<uint32_t>> homes;  // of each: the places in `eqs` of those it is one with once it is painted on, the one that is left first
  // That took the cables of other tracks, too: a control on this one is moved from there, and whether by a knob or by a sound is decided
  // by all that leads to it.
  bool beyond = false;
  std::optional<PaintHome> home(const PaintTarget& target) const;  // none: no EQ there, the next line makes one
};
TrackEqs trackEqs(const Project& p, TrackId track);
// How often this thread has read the EQs of a track that has any (here, or for an edit of them): tests count it.
uint64_t paintEqReads() noexcept;
// VS.27: where the cables end that are not the same in two projects. paintEqs reads a track, and the cables at its blocks, its mixer and its
// source: of one that is the same object in both and has none of the ends (`at`) it says the same of both, unless it looked `beyond` it.
class MovedCables {
public:
  MovedCables(const Project& a, const Project& b);
  bool at(const Track& t, bool beyond) const noexcept;

private:
  std::vector<uint32_t> blocks_, tracks_;  // sorted
};
// As they play while the automation of `overridden` (sorted: ViewContext::automationOverrides) is: at their knobs.
void playKnobs(std::vector<PaintEq>& eqs, std::span<const ParamRef> overridden);
// The one that is painted on (invalid: none yet, the next line makes it).
DeviceId paintEqOf(const Project& p, const PaintTarget& target);
std::optional<PaintEq> paintEq(const Project& p, const PaintTarget& target);
// … among `all`, that track's (paintEqs). Null: none.
const PaintEq* paintEqIn(const std::vector<PaintEq>& all, const PaintTarget& target) noexcept;
// VS.46: the EQ before `eq` on its way (invalid: none), and why the bands of `eq` cannot act there ("": they can, with the same sound).
struct EqMerge {
  DeviceId into;
  std::string problem;
};
EqMerge eqMerge(const Project& p, DeviceId eq);
// One side of EQ `eq` alone (`chain` 0: stereo, left or mid; 1: right or side), its bands as paintEq has them. nullopt: no EQ, or there is
// something else than bands in series in it.
std::optional<PaintEq> paintEqSide(const Project& p, DeviceId eq, uint32_t chain);
// Why nothing can be painted there ("": it can): the track is gone, frozen, or a MIDI track without an instrument (there is no
// sound yet, and an EQ would take the notes); the chosen EQ is no plain one.
std::string paintRefusal(const Project& p, const PaintTarget& target);
std::string paintRefusal(const Project& p, const PaintTarget& target, const PaintEq* eq);  // (`eq`: that target's)

// A new band's controls: units ↔ knob position (Frequency: Hz, Q, Gain: dB, Threshold: dB; any other role: 0).
double paintPosition(BandRole role, double units) noexcept;
double paintUnits(BandRole role, double position) noexcept;
const dsp::Curve* paintCurve(BandRole role) noexcept;  // … by this one

// `p` without what is known of the exact() EQs of `track`: the ones that are told() gone, their blocks, lanes and wires, and what
// they joined joined directly; of the others the bands, the Output and the Mix that are known. The main links into the track's
// mixer, and those of such a rest's bands, are numbered anew either way, by their ends: two documents that differ in nothing but
// such EQs come out equal (the Visualizer: an edit of them alone does not outdate a print). Not one that was put before another
// block since: that block's link is a new one.
Project withoutPaintEqs(Project p, TrackId track);

namespace ops {

// New points of a band's lanes over one stretch of the song, as knob positions, ticks never decreasing (two on one tick:
// a jump; Breakpoint::curve kept; ids ignored). Each list replaces its lane from its first tick to its last, as
// drawAutomation does: outside, the lane stays exactly as it was. A lane that is not there yet is made and holds the knob's
// value outside. Empty: that control is left alone.
struct PaintStretch {
  std::vector<Breakpoint> frequency, q, gain;
  std::vector<Breakpoint> threshold, ratio, attack, release;  // VS.11: of a dynamic band (refused of another one)
};
struct PaintBandEdit {
  DeviceId band;                    // invalid: a new one
  DeviceId like;                    // VS.13: a new one is a copy of this band: all that is set, cabled and automated in it, but for the lanes on
                                    // its Frequency, Q, Gain and Threshold; what is given below goes over that
  bool remove = false;              // the band and its lanes
  std::optional<uint32_t> type;     // a dsp::SvfMode (a new band: Bell)
  std::optional<uint32_t> stages;   // VS.42 (a new band: 1)
  bool strokes = false;             // VS.5: a new band is marked as the brush's
  std::optional<double> hz, q, gainDb;  // the knobs (a new band: 1 kHz, Q 0.71, 0 dB)
  std::optional<bool> dynamic;          // VS.11: it answers to the sound, or not (a new band: not)
  std::optional<double> thresholdDb;    // … from here on (a band that never was dynamic: kBandThresholdDb)
  std::vector<PaintStretch> stretches;  // in this order, a later one over an earlier one
};
// VS.46: EQ `eq` into the one before it (eqMerge), one undo step: its bands, as they are (ids, lanes, cables), after the other one's, its
// Output added to that one's; it is gone. A solo in either is released. Refused with eqMerge's problem. Edit::devices: the one that is left.
EditResult mergeEqs(const Project& p, IdSource& ids, DeviceId eq);
// VS.46: `target`'s EQ and those that painting made beside it as one, in the first one's place. nullopt: there is nothing to put together
// (the usual case, told by a look at the track's blocks where it has one EQ). paintBands with a new band and paintStroke do this first
// and go on in `doc` (after() joins the two), unless what is new has no room there. Band ids stay valid. What moves, changes or erases
// a stroke does not: it stays in the EQ it is in, also where it takes a new band.
struct GatheredEqs {
  Project doc;
  PaintTarget target;  // the EQ that is left
  std::vector<Command> commands;
  EditResult after(EditResult then) const;  // `then`, an edit of `doc`, as one of the document before: one undo step, called as `then` is
};
std::optional<GatheredEqs> gatherPaintEqs(const Project& p, IdSource& ids, const PaintTarget& target);
// The EQ of `target` (paintEqOf), a new one at the end of the chain (above) when it has none: without bands (the default EQ's four are
// left out). Edit::devices: it. The edit is empty when it is there already.
EditResult ensurePaintEq(const Project& p, IdSource& ids, const PaintTarget& target);
// All of `edits` on that EQ, which is made when missing (not for removals alone), as ONE undo step called `label`. Refused as a
// whole when one of it is (paintRefusal, a band too many, a band that is not that EQ's).
// A new band releases the solo of another one: it would not be heard.
// Edit::devices: the EQ, then the band of each edit, in order.
// While a gesture goes on: dispatch what makes a band once, then edit that band: knobs and lane points that change cost no
// compile, a band or a lane that is added does.
EditResult paintBands(const Project& p, IdSource& ids, const PaintTarget& target, std::span<const PaintBandEdit> edits, std::string label);

}  // namespace ops
}  // namespace pq::doc
