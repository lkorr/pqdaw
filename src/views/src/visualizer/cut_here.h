#pragma once

// VS.17c: "this, less of it": the sound that is pointed at, cut on ITS track, without a tool and without leaving what is shown. A right
// click in the spectrogram while nothing is in hand, and the EQ button of the highlight's card, open one menu (VisualizerWindow::openCutMenu):
//
//   Cut in this section                        a stroke over the sound that is there (edit_eq_brush.h): the highlight's bars. A right click: "Cut only
//                                              this moment", momentOf()
//   Cut in this section when it gets loud      a dynamic stroke there, its Threshold from what is printed there (band_level.h)
//   Cut in the whole song                      an EQ line (pq/document/paint_eq.h)
//   Cut in the whole song when it gets loud    a dynamic line
//
// VS.50: THE SECTION. What is cut in a section does nothing outside it. It is all the stretches of the song that are highlighted (over a loop's end,
// or drawn with Shift, there are several): a stroke in each, between what is highlighted lowest and highest there, one undo step for all of them.
//
// Ordinary edits, one undo step each: what they made is what EQ Line and EQ Brush would have made, and those go on with it.
// Again at the same place: kCutStepDb more of the same, no second band beside the first (lineThere, strokeThere). Small steps that add up; the menu says
// what it will be then, and offers only what would be heard. More of a dynamic one takes the Threshold along: else it would be allowed to take
// more and never would.
//
// Pure functions, UI thread.

#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/print_store.h"
#include "band_level.h"

namespace pq::views::visualizer {

inline constexpr double kCutStepDb = 3.0, kMostCutDb = 24.0;  // the EQ's Gain ends there
inline constexpr double kCutOctaves = 0.5;                // where a sound is pointed at
inline constexpr Ticks kCutFade = kPpq / 8;               // before and after the section; half of what lies between two of its stretches when that is less
inline constexpr float kMomentDb = 12.0f;                 // so much under what is pointed at the sound is over

enum class Cut : uint8_t { Section, SectionLoud, Song, SongLoud };
constexpr bool whenLoud(Cut how) noexcept { return how == Cut::SectionLoud || how == Cut::SongLoud; }

struct CutPart {               // a stretch of the section
  double from = 0.0, to = 0.0;  // ticks of the track's lanes
  double hz = 1000.0, octaves = kCutOctaves;  // the middle and the width of what is highlighted there
};
struct CutPlace {
  double hz = 1000.0, octaves = kCutOctaves;  // … of all of it: over the whole song
  std::vector<CutPart> parts;                 // the section, as sectionOf() makes it; none: there is none
  bool drawn = false;                         // a highlight: what was cut before in one with other edges is another place, and stays as it is
};
// In the order of the song and apart: those that overlap, or have less than a quarter of kCutFade between them, are one.
std::vector<CutPart> sectionOf(std::vector<CutPart> parts);

// What is there already and does this: a line that is a bell at about that place, static or dynamic; a stroke of that kind over about the same time as
// part `i`. It is what kCutStepDb more go into. Not one that hears another sound, or that something else moves.
const doc::PaintBand* lineThere(const std::optional<doc::PaintEq>& eq, const CutPlace& at, bool dynamic) noexcept;
const doc::PaintedStroke* strokeThere(const doc::PaintEq& eq, std::span<const doc::PaintedStroke> strokes, const CutPlace& at, size_t i, bool dynamic) noexcept;

// How much it will be cut by (dB, below 0), and whether there is any cut left to make.
struct CutSize {
  enum class More : uint8_t {
    Yes,
    End,     // the EQ's Gain ends here
    Steady,  // when it gets loud: it takes all that it can of what stands out there; what is about as loud all the time has no loud moments
  };
  double db = -kCutStepDb;
  More more = More::Yes;
  bool apart = false;  // the section's stretches are not cut alike: `db` is the most of them, and each gets kCutStepDb more
};
// `loud`: how loud it is there to what is there already, or to the new one's band (band_level.h): one for the whole song, or one for each part.
// None of a part: what is known of another one. Only when it gets loud.
using CutLoudness = std::vector<std::optional<Loudness>>;
CutSize cutSize(const std::optional<doc::PaintEq>& eq, const CutPlace& at, Cut how, const CutLoudness& loud = {});

doc::ops::EditResult cutHere(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& target, const CutPlace& at, Cut how, const CutLoudness& loud = {});

// How long the sound at (tick, row) of print `source` lasts: from where it comes up to kMomentDb under what it is there, to where it goes under that
// again, but no more than [least, most) (a chord held for bars: the bar that is pointed at). None: nothing sounds there. A few hundred columns are read.
std::optional<std::pair<double, double>> momentOf(dsp::PrintStore& store, uint32_t source, double tick, double row, double least, double most);

}  // namespace pq::views::visualizer
