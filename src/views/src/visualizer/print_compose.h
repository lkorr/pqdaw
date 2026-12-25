#pragma once

// VS.2: the Visualizer's texels: one column of the song for all shown sources together (pure functions).
//   hue          that of the strongest source of the cell: the mean of the sources' colours, each weighted by the 4th power
//                of its power (3 dB more: 16 : 1). Two sources mix only where they are as good as equal: a mixture of two
//                hues is mud, or looks like a third source
//   brightness   the total level: the sum of the powers, tilted by kTiltDb an octave (music falls off towards the highs),
//                in a straight line towards a floor that rises towards the lows (floorDbAt), and never there: VS.51, Foot
//   chroma       the darker, the more: scaling a colour to black takes its chroma too, and every quiet source turned the
//                same brown-grey (kVivid)
//   layer        a source's levels in the column, times its gain per row, in its colour per 8 rows. The gain is a pointer
//                per source AND column: what dims a source while another name is hovered goes through it, and what its paint EQ
//                does now and did not do when the column was printed (VS.4: row_gain.h, PrintPicture). A cell nothing was
//                printed in stays dark whatever the gain.
//   height       (VS.10, VS.43) the same level by a law of its own (RowHeights): tilted as the user sets it, as high a dB in every row. Only
//                when it is asked for (`heights`: kRows of them, 0 … 65535).
// Premultiplied RGBA8 out, one texel per row, the lowest frequency first. What cannot be seen costs next to nothing: rows
// are taken 8 at a time, and a source 16 dB under the strongest one in all 8 of them is left out (it could change neither
// the hue nor, by more than 0.1 dB, the brightness).

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "pq/dsp/print_store.h"

namespace pq::views::visualizer {

inline constexpr uint32_t kRows = dsp::PrintStore::kRows;
inline constexpr uint32_t kRowGroups = kRows / 8;

inline constexpr float kTiltDb = 1.5f;       // per octave, 0 at 1 kHz (on rows of equal width in octaves: pink noise falls by it)
inline constexpr float kFloorDb = -82.0f;    // where its line would end, from 800 Hz up
inline constexpr float kLowFloorDb = -70.0f; // and up to 200 Hz
inline constexpr float kCeilDb = -24.0f;     // full brightness
inline constexpr float kVivid = 0.8f;        // how much chroma the darkest colours gain (0: none)

// As good as black, at a frequency. In the lows that is higher: the ear hears nothing there at such levels (at 50 Hz the threshold is some
// 40 dB over that at 1 kHz), and what a note's start and end leave in the 128 ms window of the lows, 40 to 60 dB under the
// note and up to 60 ms beside it, stood around every kick and bass note as a curtain.
inline float floorDbAt(float hz) noexcept {
  return kLowFloorDb + (kFloorDb - kLowFloorDb) * std::clamp(0.5f * std::log2(hz / 200.0f), 0.0f, 1.0f);
}

// VS.51: nothing that sounds is quite gone. A level's way to what is drawn of it (its height, its brightness) is a straight line in dB down to a
// knee. All that lies between the knee and silence shares what is left under it: the quieter the closer together, without an edge at either end.
// Silence is the print's own (a level byte of 0); 24 bits' noise, below −150 dB in a row, is that.
//   x   where between silence and the knee, 0 … 1
//   bend   how soon it falls away under the knee: the way from silence up to there in dB of the line, over what the line has left there, to go on
//          as the line came; more is steeper: the lower the more it is, by so much an octave (floorDbAt says why)
inline constexpr float kLowBend = 0.2f, kLowBendHz = 8000.0f;
inline constexpr float kSilenceDb = dsp::PrintStore::kDbFloor - dsp::PrintStore::kDbStep;
struct Foot {
  static float bent(float line, float left, float hz) noexcept { return line / left * (1.0f + kLowBend * std::max(std::log2(kLowBendHz / hz), 0.0f)); }
  static float of(float x, float bend) noexcept { return x / (x + bend * (1.0f - x)); }  // 0 … 1 of what the knee has
  static float back(float y, float bend) noexcept { return bend * y / (1.0f - y + bend * y); }
  static __m256 of(__m256 x, __m256 bend) noexcept { return _mm256_div_ps(x, _mm256_fmadd_ps(bend, _mm256_sub_ps(_mm256_set1_ps(1.0f), x), x)); }
  static __m256 back(__m256 y, __m256 bend) noexcept {
    const __m256 much = _mm256_mul_ps(bend, y);
    return _mm256_div_ps(much, _mm256_add_ps(_mm256_sub_ps(_mm256_set1_ps(1.0f), y), much));
  }
};

// How bright one is at a frequency: 1 at kCeilDb, over 1 beyond. Its knee doesn't go with the land's tilt, which leaves the brightness as it is.
inline constexpr float kDarkKnee = 0.2f;
inline constexpr float kLeastBright = 0.02f;  // what is told from the ground (2 of 255). It has a name; less has none,
inline constexpr float kLeastHigh = 0.003f;   // nor has what stands less than that over it at the front edge (a pixel)
inline float brightnessAt(float hz, float db) noexcept {
  const float floor = floorDbAt(hz), per = 1.0f / (kCeilDb - floor), up = kTiltDb * std::log2(hz / 1000.0f) - floor, b = (db + up) * per, silent = (kSilenceDb + up) * per;
  return b >= kDarkKnee ? b : kDarkKnee * Foot::of(std::max((b - silent) / (kDarkKnee - silent), 0.0f), Foot::bent(kDarkKnee - silent, kDarkKnee, hz));
}

// VS.43: how high a level stands in a row. `slope` is in the terms of a spectrum analyzer: dB an octave by which it lifts the highs of a
// transform's bins, all as wide in Hz; at 3 pink noise is level there. A row is as wide in octaves and has 3 dB an octave more noise in it, so
// here the tilt is the slope less 3, and a tone of one level is as high at every frequency at 3. It is 0 at kPivotHz: no slope lifts the lows.
//   a dB       kHeightPerDb, the same in every row, up to full scale; what the tilt lifts over that gets closer together (kFullHeight), so a
//              louder sound is always higher
//   the foot   (VS.51) up from the knee, kKneeDb over where that line meets the ground. The knee goes with the tilt, so no tilt hides anything.
//              Where the lows are as good as black the line ends kSettleDb over that already, and goes down faster (floorDbAt says why)
inline constexpr float kLeastSlope = -3.0f, kMostSlope = 6.0f, kSlope = 1.5f;
inline constexpr float kBinsToRows = 3.01029996f;
inline constexpr float kPivotHz = 40.0f;
inline constexpr float kKneeDb = 24.0f, kSettleDb = 12.0f;
inline constexpr float kHeightPerDb = 1.0f / 86.0f;
inline constexpr float kFullHeight = -kFloorDb * kHeightPerDb, kOverHeight = 1.0f - kFullHeight;
class RowHeights {
public:
  explicit RowHeights(float slope = kSlope) noexcept;
  float slope() const noexcept { return slope_; }
  static float tiltDb(float slope, float hz) noexcept { return (slope - kBinsToRows) * std::log2(hz / kPivotHz); }
  // 0 … 1 for a level as it was printed, and back (of 0: silence).
  float heightOf(uint32_t row, float db) const noexcept {
    if (db < knee[row]) return at[row] * Foot::of(std::max((db - kSilenceDb) * per[row], 0.0f), bend[row]);
    const float way = (db - ground[row]) * kHeightPerDb, more = std::max(way - kFullHeight, 0.0f);
    return std::min(way, kFullHeight) + kOverHeight * more / (kOverHeight + more);
  }
  float levelDb(uint32_t row, float height) const noexcept {
    if (height < at[row]) return kSilenceDb + Foot::back(std::max(height, 0.0f) / at[row], bend[row]) / per[row];
    const float over = std::clamp(height - kFullHeight, 0.0f, 0.999f * kOverHeight);
    return ground[row] + (std::min(height, kFullHeight) + kOverHeight * over / (kOverHeight - over)) / kHeightPerDb;
  }
  // The same of eight rows from r on.
  __m256 heightsOf(uint32_t r, __m256 db) const noexcept {
    const __m256 zero = _mm256_setzero_ps(), full = _mm256_set1_ps(kFullHeight), room = _mm256_set1_ps(kOverHeight), k = _mm256_load_ps(knee.data() + r);
    const __m256 way = _mm256_mul_ps(_mm256_sub_ps(db, _mm256_load_ps(ground.data() + r)), _mm256_set1_ps(kHeightPerDb)), more = _mm256_max_ps(_mm256_sub_ps(way, full), zero);
    const __m256 high = _mm256_add_ps(_mm256_min_ps(way, full), _mm256_div_ps(_mm256_mul_ps(room, more), _mm256_add_ps(room, more)));
    const __m256 x = _mm256_max_ps(_mm256_mul_ps(_mm256_sub_ps(db, _mm256_set1_ps(kSilenceDb)), _mm256_load_ps(per.data() + r)), zero);
    const __m256 low = _mm256_mul_ps(_mm256_load_ps(at.data() + r), Foot::of(_mm256_min_ps(x, _mm256_set1_ps(1.0f)), _mm256_load_ps(bend.data() + r)));
    return _mm256_blendv_ps(high, low, _mm256_cmp_ps(db, k, _CMP_LT_OQ));
  }
  __m256 levelsDb(uint32_t r, __m256 height) const noexcept {
    const __m256 zero = _mm256_setzero_ps(), full = _mm256_set1_ps(kFullHeight), room = _mm256_set1_ps(kOverHeight), top = _mm256_load_ps(at.data() + r);
    const __m256 over = _mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(height, full), zero), _mm256_set1_ps(0.999f * kOverHeight));
    const __m256 way = _mm256_add_ps(_mm256_min_ps(height, full), _mm256_div_ps(_mm256_mul_ps(room, over), _mm256_sub_ps(room, over)));
    const __m256 high = _mm256_fmadd_ps(way, _mm256_set1_ps(1.0f / kHeightPerDb), _mm256_load_ps(ground.data() + r));
    const __m256 y = _mm256_min_ps(_mm256_div_ps(_mm256_max_ps(height, zero), top), _mm256_set1_ps(1.0f));
    const __m256 low = _mm256_add_ps(_mm256_set1_ps(kSilenceDb), _mm256_div_ps(Foot::back(y, _mm256_load_ps(bend.data() + r)), _mm256_load_ps(per.data() + r)));
    return _mm256_blendv_ps(high, low, _mm256_cmp_ps(height, top, _CMP_LT_OQ));
  }
  // The height of something there when it gets `db` louder.
  float moved(uint32_t row, float height, float db) const noexcept { return heightOf(row, levelDb(row, height) + db); }
  // dB: where the line meets the ground, where it ends; how high it is there; 1 / the dB from silence to there, and how that is bent (Foot).
  alignas(32) std::array<float, kRows> ground, knee, at, per, bend;

private:
  float slope_;
};

struct PrintLayer {
  const uint8_t* levels = nullptr;  // PrintStore bytes, kRows of them (never null: kNoLevels)
  const float* gain = nullptr;      // power factors, kRows
  const float* colour = nullptr;    // red, green, blue, 0 for each group of 8 rows; 0 … 255 at full brightness
  int16_t gainLo = 0, gainHi = 0;   // what `gain` lies between, in steps of 0.5 dB (decides what is left out), ±255 at most: all of a level's
};
extern const uint8_t kNoLevels[kRows];

// At most 64 layers. Returns how many source × 8-row cells it took (what the work is measured in).
// `heights`: by `by`. `colours`: the cells' own before brightness and chroma, RGB8 (where nothing counts they stay as they are).
uint32_t composeColumn(const PrintLayer* layers, uint32_t count, uint32_t* texels, uint16_t* heights = nullptr, const RowHeights* by = nullptr, uint32_t* colours = nullptr) noexcept;

// VS.4b: the same in two steps, for what is done to all sources TOGETHER after they were printed (the master's EQ): it changes
// how bright a cell is, never its colour, so while it changes only the second step runs again, whatever the number of sources.
//   mix      per cell the total power (`levels`, log2 in steps of 0.003 dB; 0: nothing was printed there, and nothing makes
//            something out of it) and the sources' colour before brightness and chroma (`colours`, RGB8). Nothing is left out
//            because it cannot be seen: it may be raised.
//   light    the texels, `all` being the power factor of each row (null: 1)
// A mixed column lit with null is composeColumn's, to a step or two of rounding.
inline constexpr float kMixLeastLog2 = -40.0f, kMixSteps = 1023.0f;  // a mixed level: 1 + (log2(power) − kMixLeastLog2) · kMixSteps
uint32_t mixColumn(const PrintLayer* layers, uint32_t count, uint16_t* levels, uint32_t* colours) noexcept;
void lightColumn(const uint16_t* levels, const uint32_t* colours, const float* all, uint32_t* texels, uint16_t* heights = nullptr, const RowHeights* by = nullptr) noexcept;

}  // namespace pq::views::visualizer
