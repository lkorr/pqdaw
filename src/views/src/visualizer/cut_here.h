#pragma once

// VS.17c: "this, less of it": the sound that is pointed at, cut on ITS track, without a tool and without leaving what is shown. A right
// click in the spectrogram while nothing is in hand, and the EQ button of the highlight's card, open one menu (VisualizerWindow::openCutMenu):
//
//   Cut here, whole song         an EQ line (pq/document/paint_eq.h)
//   Cut here, only this moment   a stroke over the sound that is there (edit_eq_brush.h): momentOf(); the card: over the highlight's bars
//   Cut here when it gets loud   a dynamic line, its Threshold from what is printed (band_level.h). More of it takes the Threshold along: else
//                                the line would be allowed to take more and never would
//
// Ordinary edits, one undo step each: what they made is what EQ Line and EQ Brush would have made, and those go on with it.
// Again at the same place: kCutStepDb more of the same, no second band beside the first (lineThere, strokeThere). Small steps that add up; the menu says
// what it will be then, and offers only what would be heard.
//
// Pure functions, UI thread.

#include <optional>
#include <span>
#include <utility>

#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/print_store.h"
#include "band_level.h"

namespace pq::views::visualizer {

inline constexpr double kCutStepDb = 3.0, kMostCutDb = 24.0;  // the EQ's Gain ends there
inline constexpr double kCutOctaves = 0.5;                // where a sound is pointed at
inline constexpr Ticks kCutFade = kPpq / 8;               // before and after the moment
inline constexpr float kMomentDb = 12.0f;                 // so much under what is pointed at the sound is over

enum class Cut : uint8_t { Song, Moment, Loud };

struct CutPlace {
  double hz = 1000.0, octaves = kCutOctaves;  // its middle and its width
  double from = 0.0, to = 0.0;                // the moment, in ticks of the track's lanes; from ≥ to: there is none
};

// What is there already and does this: a line of that kind (Song: static, Loud: dynamic), or a stroke over about the same moment, that is
// a bell at about that place. It is what kCutStepDb more go into.
const doc::PaintBand* lineThere(const std::optional<doc::PaintEq>& eq, const CutPlace& at, bool dynamic) noexcept;
const doc::PaintedStroke* strokeThere(std::span<const doc::PaintedStroke> strokes, const CutPlace& at) noexcept;

// How much it will be cut by (dB, below 0), and whether there is any cut left to make.
struct CutSize {
  enum class More : uint8_t {
    Yes,
    End,     // the EQ's Gain ends here
    Steady,  // Loud: it takes all that it can of what stands out there; what is about as loud all the time has no loud moments
  };
  double db = -kCutStepDb;
  More more = More::Yes;
};
// `loud`: how loud it is there to that line's band, or to the new one's (band_level.h); Loud only.
CutSize cutSize(const std::optional<doc::PaintEq>& eq, const CutPlace& at, Cut how, const std::optional<Loudness>& loud = std::nullopt);

doc::ops::EditResult cutHere(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& target, const CutPlace& at, Cut how, const std::optional<Loudness>& loud = std::nullopt);

// How long the sound at (tick, row) of print `source` lasts: from where it comes up to kMomentDb under what it is there, to where it goes under that
// again, but no more than [least, most) (a chord held for bars: the bar that is pointed at). None: nothing sounds there. A few hundred columns are read.
std::optional<std::pair<double, double>> momentOf(dsp::PrintStore& store, uint32_t source, double tick, double row, double least, double most);

}  // namespace pq::views::visualizer
