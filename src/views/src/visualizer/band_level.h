#pragma once

// VS.11: how loud what is printed is to a band's detector (pq/dsp/band_dynamics.h), and where the Threshold of a band that is
// drawn as a dynamic one starts, so that it acts at once.
//
//   the scale   A print's cell holds the mean squares of both channels in its row (dsp::SourceColumn), the detector's level is
//               the peak of a sine behind the band's filter, of the louder channel. So a column's level is
//                 10 log10(2 · Σ rows  power of the channel · bandHearsPower(the row's frequency)):
//               the same number for a steady tone. The detector follows peaks: where K partials of like power, or noise, share
//               the band their peaks add up now and then, and it reads up to kCrest more than their power says. So
//                 + kCrest · (1 - 1 / K),  K = (Σ p)² / Σ p_r (p_r-1 + p_r + p_r+1)   (a line is one or two rows wide: K = 1).
//               On the fixture's instruments and on noise that is from 5 dB too low (hi-hats) to 2.5 dB too high (a kick, whose
//               sweep is spread as widely as partials are) and mostly within 2 dB; without it up to 8 dB too low.
//   what is heard   What comes INTO the EQ. A print was taken behind it: what the EQs did to it is taken out (Source::then), what
//               they do now put in (now), less what this one does (`own`), and less the track's fader (`db`). What else
//               changes the level between the EQ and the fader (a Utility) is not looked for.
//   loud, typical   The levels that every tenth and every other of the sounding moments is over: kMoments columns from all over
//               the stretch, those within kSounds of the loudest. Not the loudest one: a single hit would leave the band idle
//               for the rest.
//   threshold   As far under `loud` as makes the band do half its Gain there, but not under `typical`: a band answers to the loud
//               moments and rests in the others. What is always as loud (a held chord, noise) has no loud moments: there
//               it is kActs under them, so that the band does something from the start.
//
// UI thread. A line over 100 bars of 16 tracks: 2 to 3 ms (tests/views/test_band_level.cpp), most of it memory; only for a new line,
// with every move of the pointer until it is let go.

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/print_store.h"
#include "print_picture.h"
#include "row_gain.h"

namespace pq::views::visualizer {

struct LevelSource {
  uint32_t number = 0;                       // in the PrintStore
  RowGainPtr now;                            // as PrintPicture::Source has them
  std::shared_ptr<const PrintedGains> then;
  doc::SideGains over;
};

struct LevelBand {
  dsp::BandHears hears = dsp::BandHears::Bell;
  double hz = 1000.0, q = 1.0;
  std::function<std::pair<double, double>(double tick)> at;  // … where they move: Hz and Q
};

inline constexpr uint32_t kMoments = 256;
inline constexpr double kSounds = 40.0;  // dB
inline constexpr double kCrest = 3.0, kActs = 2.0;  // dB

struct Loudness {
  double loud = 0.0, typical = 0.0;  // dB on the detector's scale
};

// None: nothing that sounds is printed in [from, to) ticks where the band hears it (one at 0 Hz hears nothing, and so does one whose
// frequency or Q is no number). `own`: what the EQ itself does (null: it is not in `sources`, a group's or the master's); `db`: the
// fader after it.
std::optional<Loudness> loudUnder(dsp::PrintStore& prints, std::span<const LevelSource> sources, const LevelBand& band, double from, double to, double sampleRate,
                                  const RowGainPtr& own = nullptr, double db = 0.0);

// The Threshold ("threshold" above) of a band of `gainDb`.
double thresholdFor(const Loudness& l, double gainDb, double ratio) noexcept;

}  // namespace pq::views::visualizer
