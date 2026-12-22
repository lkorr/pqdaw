#pragma once

// VS.2: the Visualizer's texels: one column of the song for all shown sources together (pure functions).
//   hue          that of the strongest source of the cell: the mean of the sources' colours, each weighted by its power
//                share squared
//   brightness   the total level: the sum of the powers, tilted by kTiltDb an octave (music falls off towards the highs)
//   layer        a source's levels in the column, times its gain per row, in its colour per 8 rows. The gain is a pointer
//                per source AND column: what dims a source while another name is hovered goes through it, and VS.4's EQ is
//                nothing but another table here (the response of the bands at that column, as power).
// Premultiplied RGBA8 out, one texel per row, the lowest frequency first. What cannot be seen costs next to nothing: rows
// are taken 8 at a time, and a source 24 dB under the strongest one in all 8 of them is left out (it could change neither
// the hue nor, by more than 0.1 dB, the brightness).

#include <array>
#include <cstdint>

#include "pq/dsp/print_store.h"

namespace pq::views::visualizer {

inline constexpr uint32_t kRows = dsp::PrintStore::kRows;
inline constexpr uint32_t kRowGroups = kRows / 8;

inline constexpr float kTiltDb = 1.5f;       // per octave, 0 at 1 kHz (on rows of equal width in octaves: pink noise falls by it)
inline constexpr float kFloorDb = -82.0f;    // black
inline constexpr float kCeilDb = -24.0f;     // full brightness

struct PrintLayer {
  const uint8_t* levels = nullptr;  // PrintStore bytes, kRows of them (never null: kNoLevels)
  const float* gain = nullptr;      // power factors, kRows
  const float* colour = nullptr;    // red, green, blue, 0 for each group of 8 rows; 0 … 255 at full brightness
  int8_t gainLo = 0, gainHi = 0;    // what `gain` lies between, in steps of 0.5 dB (decides what is left out)
};
extern const uint8_t kNoLevels[kRows];

// At most 64 layers. Returns how many source × 8-row cells it took (what the work is measured in).
uint32_t composeColumn(const PrintLayer* layers, uint32_t count, uint32_t* texels) noexcept;

}  // namespace pq::views::visualizer
