#pragma once

// VS.30: the heights of the land's slices (turn_view.h), without what the analysis cannot tell.
//
// As they are printed the lows are rags and the noise in the highs is grass. A window of the analysis takes 128 ms in the lows, a dozen
// columns, and what it finds is put where its energy lies in time: spikes, and holes next to them. In the highs what it finds is put where it
// lies across, and noise lies elsewhere in every column: a slice's peaks of it are 4 to 5 dB over its mean, another set of them in each slice.
//
//   lows     what is there falls away as its window does: the holes after it are a slope.
//   highs    noise is as high as it is on average, over the slice and the rows around it. A tone stays as high as its peak. What tells
//            the two apart: a tone stays in its row, so the row's mean over time in dB stands out; noise leaves holes in every row.
//   across   a peak has a skirt, about as steep as its window's.
//   in time  what ends does so over two slices.
//
// It looks back only: the analysis knows to a column where something begins, so there the land is steep; and a slice is done with its last
// column, while the song plays too. What it looks back to before a slice is reach() columns.
// So nothing that lasts gets lower or moves, and what is only there for a moment stays if it is kOnce dB over the noise.
//
// A slope is no print: it has no colour in the picture (print_picture.h). Whose it is goes with its height: tints(), the colour of the cell it
// comes from, before anything was marked on it.
//
// UI thread. What it made is kept, a slice at a time, until forget() is told that the columns under it are others.

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include "print_compose.h"

namespace pq::views::visualizer {

class PrintPicture;

class LandEase {
public:
  static constexpr int kReach = 12;      // columns before a slice that have a say in it,
  static constexpr int64_t kSlices = 2;  // and slices
  static constexpr float kOnce = 8.0f;
  // The columns there are begin with `first`: the song jumps there.
  struct Part {
    int64_t first = 0;
    bool operator==(const Part&) const = default;
  };
  static int64_t reach(int64_t per) noexcept { return kReach + kSlices * per; }
  // How much of it can be seen by a slice.
  static Part near(const Part& p, int64_t slice, int64_t per) noexcept;

  // `law`: the picture's heights. `per`: columns a slice, each about `seconds` long. True: every slice is another one now (by another law
  // they are once their columns are).
  bool set(const RowHeights& law, int64_t per, double seconds);
  // The columns [from, to) are not what they were.
  void forget(int64_t from, int64_t to);
  // Slice `n` of what the picture has composed, kRows of 0 … 1.
  void slice(const PrintPicture& picture, int64_t n, const Part& part, float* out);
  // Of that slice's rows, RGB8; 0: nothing there has one.
  const std::array<uint32_t, kRows>& tints() const noexcept { return tints_; }

private:
  static constexpr size_t kKept = 512;  // slices
  struct Made {
    int64_t slice = std::numeric_limits<int64_t>::min();
    Part part;
  };
  struct Alone {
    const float* dB;
    const uint32_t* tints;
  };
  Alone alone(const PrintPicture& picture, int64_t n, const Part& part);

  alignas(32) std::array<float, kRows> foot_{}, low_{}, high_{}, across_{};  // foot_: dB, up to there there is no height; all in here is over it
  int64_t per_ = 0;
  double seconds_ = 0.0;
  float slope_ = 0.0f;
  float skirt_ = 0.5f;          // dB a column², in the lows
  alignas(32) std::array<uint32_t, kRows> tints_{};
  std::vector<float> kept_;     // kKept · kRows, dB over the foot
  std::vector<uint32_t> keptTints_;
  std::vector<Made> made_;
  std::vector<float> dB_;       // the columns it is made from
  std::vector<const uint32_t*> colours_;
};

}  // namespace pq::views::visualizer
