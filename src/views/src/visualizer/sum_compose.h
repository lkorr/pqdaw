#pragma once

// VS.12: one column of the song as ONE sound: the print of a sum (visualizer_port.h, VisualizerChain), coloured by what it is made of.
//   level     the sum's own, as it was analysed. What cancels out is gone, whatever its parts are.
//   share     how much of it a part is, per cell: Re(Xi · conj X) / |X|², which adds up to 1 over the parts. The prints hold powers,
//             no phases, but the sum's print says how all of them lie to each other together: I = |X|² − Σ|Xi|² is what
//             interference puts on top or takes away. Every pair is given the part of it that fits its amplitudes, a half to each:
//                 share_i = (Pi + I · ai (A − ai) / (A² − Σ P)) / |X|²,   ai = √Pi, A = Σ ai
//             exact for two parts, a good guess for more. So two partials that beat pulse in the colour of the
//             stronger one and mix while they add up, as well as in level.
//             Over five rows the powers are averaged first (a binomial: ± a third of a semitone), and a print's window is ten
//             columns long: no border between two parts is hard.
//   blend     OKLab, each part's colour by the square of its share: 3 : 1 is 90 % the first one's, so the strongest keeps its own.
//             A mix of two hues lies on the line between them, which passes the grey: half of the chroma that costs (as a ratio) is
//             given back. Only near the middle between two opposite hues it is pale, and nowhere a third hue, that of another track.
//   nobody's  where the sum is 30 dB and more over all parts in phase, it is somebody else's: grey.
//   apart     what an effect added (a reverb): its phases have nothing to do with the others', it has its power's share.
//   edits     a part's EQ was changed since: the sum of then is raised or lowered as the parts' powers are. An estimate: how the
//             phases lie after the edit nobody knows until it is played, so such a column counts as outdated.
// UI thread. A column of 16 parts takes about 9 µs.

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include "pq/core/aligned_buffer.h"
#include "print_compose.h"
#include "source_colours.h"

namespace pq::views::visualizer {

// A colour as the parts' are mixed: OKLab and its chroma, for a stored sRGB one of 0 … 1.
std::array<float, 4> mixable(float r, float g, float b) noexcept;

// The blend of column() for one place: `weights` as it hands them out in `shares`, one a colour (they need not add up to 1).
Rgbf blended(std::span<const float> weights, std::span<const std::array<float, 4>> colours) noexcept;

inline constexpr const char* kOtherName = "Other sound";  // what is grey in a sum, in the lists

class SumMixer {
public:
  // Grey (mixable()): what is that much louder than all parts could be in phase is none of theirs (30 dB: below it a partial's power
  // went to a louder one's row in the sum). otherShare(): how much of a cell's colour that is; `amplitudes`: Σ √power of the parts,
  // `apart`: Σ power of those apart.
  static constexpr std::array<float, 4> kUnknown{0.72f, 0.0f, 0.0f, 0.0f};
  static constexpr float kForeign = 1000.0f;
  static float otherShare(float all, float amplitudes, float apart) noexcept {
    return all > 0.0f ? std::max(0.0f, all - kForeign * (amplitudes * amplitudes + apart)) / all : 0.0f;
  }
  struct Part {
    const uint8_t* levels = kNoLevels;  // PrintStore bytes, kRows of them
    const float* gain = nullptr;        // what an edit does to them (power factors); null: nothing
    const float* colour = nullptr;      // mixable(), for each group of 8 rows
    bool apart = false;
    float over = 1.0f;                  // VS.34: how much of it goes in: its groups' faders (PrintPicture::Source::over)
    const float* beside = nullptr;      // … where that is not the same for all rows (they are panned): this instead, and `gain` has it too
  };
  // `powers`: PrintStore::levelPowers(). `whole`: the sum's levels, times `gain` (null: 1). `chain`: what is done to every part
  // but those apart before it is in the sum (null: nothing). Into `levels` and `colours` what mixColumn() makes (lightColumn() draws
  // it). `shares`: the parts' weights in the blend, kRows each, 0 … 1. Returns what it took, in composeColumn's cells.
  uint32_t column(std::span<const Part> parts, const float* powers, const uint8_t* whole, const float* gain, const float* chain, uint16_t* levels,
                  uint32_t* colours, float* shares = nullptr);

  // Where clearly more goes in than comes out (of a Part: levels, over, beside): 0 … 255 for each row. From kLostDb on (two equal ones 140° apart), whole at kGoneDb.
  // Of a stretch longer than a beat of two partials that merely drift through each other (kLostColumns), or that would be marked.
  static constexpr float kLostDb = 9.0f, kGoneDb = 15.0f;
  static constexpr uint32_t kLostLevel = 2;  // of the PrintStore: 16 grid columns, 1/3 of a beat
  // `down`: how many dB less comes out of each row (null: not wanted).
  uint32_t lost(std::span<const Part> parts, const float* powers, const uint8_t* whole, uint8_t* out, float* down = nullptr);
  // Those places as patches that can be seen: what nearly touches is one, and none is under 2 · kReach + 1 rows high. `now`: lost(), the
  // most of each row over what the patch lasts at least (a few pixels: the stretch itself and those shortly before it); `before`:
  // the same of the stretch before this one, where the column is the first of its own (null: it is not): there one begins or ends.
  enum class Patch : uint8_t { None, Inside, Edge };
  static constexpr uint32_t kReach = 6;     // rows: 3 px of the usual picture
  static constexpr uint8_t kPatchFrom = 48;  // of lost(): 10.1 dB
  static void patches(const uint8_t* now, const uint8_t* before, Patch* out) noexcept;
  // Drawn on the texels of column `node`: the ground darker, hatched, with a light edge. (No sound looks like that, nor what is not printed.)
  static void hatch(const Patch* patch, int64_t node, uint32_t* texels) noexcept;

private:
  static constexpr uint32_t kPad = 8, kLine = kRows + 2 * kPad;
  float* line(size_t i) noexcept { return lines_.data() + i * kLine + kPad; }
  void room(size_t parts);
  AlignedBuffer<float> lines_;  // the parts' powers, then the sum's, then their total: each with kPad zeros on both sides
  AlignedBuffer<float> soft_;   // the parts' in 8 rows, averaged; their amplitudes; their weights
};

}  // namespace pq::views::visualizer
