#pragma once

// VS.2: the Visualizer's texels: one column of the song for all shown sources together (pure functions).
//   hue          that of the strongest source of the cell: the mean of the sources' colours, each weighted by the 4th power
//                of its power (3 dB more: 16 : 1). Two sources mix only where they are as good as equal: a mixture of two
//                hues is mud, or looks like a third source
//   brightness   the total level: the sum of the powers, tilted by kTiltDb an octave (music falls off towards the highs),
//                over a floor that rises towards the lows (floorDbAt)
//   chroma       the darker, the more: scaling a colour to black takes its chroma too, and every quiet source turned the
//                same brown-grey (kVivid)
//   layer        a source's levels in the column, times its gain per row, in its colour per 8 rows. The gain is a pointer
//                per source AND column: what dims a source while another name is hovered goes through it, and what its paint EQ
//                does now and did not do when the column was printed (VS.4: row_gain.h, PrintPicture). A cell nothing was
//                printed in stays dark whatever the gain.
//   height       (VS.10) the same level over the same floor, but up to kPeakDb: what is at full brightness still has peaks. Only
//                when it is asked for (`heights`: kRows of them, 0 … 65535).
// Premultiplied RGBA8 out, one texel per row, the lowest frequency first. What cannot be seen costs next to nothing: rows
// are taken 8 at a time, and a source 16 dB under the strongest one in all 8 of them is left out (it could change neither
// the hue nor, by more than 0.1 dB, the brightness).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "pq/dsp/print_store.h"

namespace pq::views::visualizer {

inline constexpr uint32_t kRows = dsp::PrintStore::kRows;
inline constexpr uint32_t kRowGroups = kRows / 8;

inline constexpr float kTiltDb = 1.5f;       // per octave, 0 at 1 kHz (on rows of equal width in octaves: pink noise falls by it)
inline constexpr float kFloorDb = -82.0f;    // black, from 800 Hz up
inline constexpr float kLowFloorDb = -70.0f; // black, up to 200 Hz
inline constexpr float kCeilDb = -24.0f;     // full brightness
inline constexpr float kPeakDb = -4.0f;      // full height
inline constexpr float kVivid = 0.8f;        // how much chroma the darkest colours gain (0: none)

// Black at a frequency. In the lows it is higher: the ear hears nothing there at such levels (at 50 Hz the threshold is some
// 40 dB over that at 1 kHz), and what a note's start and end leave in the 128 ms window of the lows, 40 to 60 dB under the
// note and up to 60 ms beside it, stood around every kick and bass note as a curtain.
inline float floorDbAt(float hz) noexcept {
  return kLowFloorDb + (kFloorDb - kLowFloorDb) * std::clamp(0.5f * std::log2(hz / 200.0f), 0.0f, 1.0f);
}

struct PrintLayer {
  const uint8_t* levels = nullptr;  // PrintStore bytes, kRows of them (never null: kNoLevels)
  const float* gain = nullptr;      // power factors, kRows
  const float* colour = nullptr;    // red, green, blue, 0 for each group of 8 rows; 0 … 255 at full brightness
  int8_t gainLo = 0, gainHi = 0;    // what `gain` lies between, in steps of 0.5 dB (decides what is left out), ±127 at most
};
extern const uint8_t kNoLevels[kRows];

// At most 64 layers. Returns how many source × 8-row cells it took (what the work is measured in).
uint32_t composeColumn(const PrintLayer* layers, uint32_t count, uint32_t* texels, uint16_t* heights = nullptr) noexcept;

// VS.4b: the same in two steps, for what is done to all sources TOGETHER after they were printed (the master's EQ): it changes
// how bright a cell is, never its colour, so while it changes only the second step runs again, whatever the number of sources.
//   mix      per cell the total power (`levels`, log2 in steps of 0.003 dB; 0: nothing was printed there, and nothing makes
//            something out of it) and the sources' colour before brightness and chroma (`colours`, RGB8). Nothing is left out
//            because it cannot be seen: it may be raised.
//   light    the texels, `all` being the power factor of each row (null: 1)
// A mixed column lit with null is composeColumn's, to a step or two of rounding.
inline constexpr float kMixLeastLog2 = -40.0f, kMixSteps = 1023.0f;  // a mixed level: 1 + (log2(power) − kMixLeastLog2) · kMixSteps
uint32_t mixColumn(const PrintLayer* layers, uint32_t count, uint16_t* levels, uint32_t* colours) noexcept;
void lightColumn(const uint16_t* levels, const uint32_t* colours, const float* all, uint32_t* texels, uint16_t* heights = nullptr) noexcept;

}  // namespace pq::views::visualizer
