#pragma once

// VS.13: the turned spectrogram's land for the pointer (turn_view.h): the same surface the terrain draws (its slices, its rows, its
// projection), kept on this side to be asked where the pointer meets it.
//
//          pointer                 The line of sight through the pointer enters the box and goes on until it is at or under the
//             ╲                    surface: the first place it meets, also where another ridge lies behind it. Where it comes in
//      ╭─╮     ╲   ╭──╮            through a cut (the front wall, a side) below the land's height, that is the place.
//   ───╯ ╰──────●──╯  ╰───
//
//   cloth    A note is a row of blades, one for each harmonic, with gaps down to the ground between them: a pointer that moves over
//            them would jump far back at every gap. So what touches the land (the pointer, the brush's ring, the marks' outlines)
//            touches a cloth that lies over it: it falls off a peak by no more than kFall a row, and so spans the gaps. Only gaps: with
//            nothing on their other side within kGap rows it falls with the land, or open ground that is seen beside a note would
//            be under a tent, and the pointer half a bar before the place it is over.
//   led      Only a gesture's start is met like that. From there on the pointer goes over a plane (led()): the level one at the
//            height it started at. Over the land itself about half of all straight drags of 150 px jumped behind a ridge by half a
//            bar or more, and what a tool does is done all along the way. Over the plane a straight drag is a straight stroke, it
//            comes back the way it went, and the land may sink, rise or run on under it. The price: over a valley the pointer is
//            above the place it is at, 30 px in the median of such drags; so that place is shown (TurnView::paintTool). Evened out
//            over a bar by an octave the land still made 11 to 24 % of them jump, and was hardly nearer.
//
// UI thread. One look: some 5 to 15 µs. No GPU, nothing read back.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "pq/ui/terrain.h"
#include "turn_pose.h"

namespace pq::views::visualizer {

class Land {
public:
  static constexpr uint32_t kRows = dsp::SourceColumn::kRows;
  struct Place {
    float F = 0.0f, H = 0.0f, T = 0.0f;  // in the box (turn_pose.h)
  };

  // What the terrain was given: a slice's heights (kRows, 0 … 1) and its second ones (null: it has one height), those of now.
  void put(uint32_t slot, const float* heights, const float* second = nullptr);
  void putNow(const float* heights) { put(ui::kTerrainLiveSlot, heights); }
  // The rows as they are drawn, and from where; `way`: how far from the slices' heights to their second ones (TerrainPicture::second).
  void lay(std::span<const ui::TerrainRow> rows, std::span<const ui::TerrainRowLook> looks, const turn::Lens& view, const turn::Across& across, float way = 0.0f);
  void clear();  // nothing is turned: no memory
  uint64_t stamp() const noexcept { return stamp_; }  // another one after anything of it changed (the view is not of it)

  // Where the pointer (device px) meets the land; null: nowhere.
  std::optional<Place> under(ui::Vec2 px) const;
  // Where the pointer goes that started at `from`; at the nearest place of the box when that is outside of it.
  Place led(ui::Vec2 px, const Place& from) const;
  Place past(ui::Vec2 px, const Place& from) const;  // … outside of it
  float cloth(float F, float T) const;  // how high it is there
  // Nothing of the land stands before that place (looked at coarsely: 8 rows at once).
  bool seen(const Place& p) const;

private:
  static constexpr float kFall = 0.02f;                // of the whole height
  static constexpr uint32_t kGap = 12;                 // rows: a gap of up to twice this is spanned
  static constexpr uint32_t kBlock = 8, kBins = 128;   // rows; of the time axis
  static constexpr uint32_t kSecond = ui::kTerrainSlots + 1, kSlots = kSecond + ui::kTerrainSlots;  // where the slots' second ones begin; all
  static constexpr float kLeast = 30.0f;               // degrees: the plane is seen no flatter than this
  static constexpr float kNear = 0.25f;                // its horizon: where it is this much of what it was at the start (> 10 boxes away)
  struct Row {
    uint32_t a = 0, b = 0;
    float mix = 0.0f, T = 0.0f, rise = 1.0f;
    bool operator==(const Row&) const = default;
  };
  using Sight = turn::Sight;
  float rowAt(float F) const;
  float along(const Row& r, uint32_t row, float mix) const noexcept;
  // Of `each` values a slot, the one at `of` for that slot, as it is drawn: on the way between its two. (Halfway the cloth is the one between
  // both cloths: nowhere under what is drawn.)
  float drawn(const float* of, size_t each, uint32_t slot) const noexcept {
    const float a = of[slot * each];
    return way_ == 0.0f || slot >= ui::kTerrainSlots ? a : a + (of[(kSecond + slot) * each] - a) * way_;
  }
  static float drape(const float* heights, float* cloth, float* tops) noexcept;  // the highest of them
  bool clip(Sight& s) const noexcept;  // to the box; false: it passes it by

  std::vector<float> cloth_, tops_;  // kRows a slot; the highest of every kBlock rows as they are drawn
  std::array<float, kSlots> top_{};  // … of a slot
  float way_ = 0.0f;
  float highest_ = turn::kHeight;   // of all that is drawn
  std::vector<Row> rows_;
  uint64_t stamp_ = 0;
  std::array<uint16_t, kBins> rowIn_{};  // the row nearest to the middle of each bin
  turn::Lens view_;
  turn::Across across_;
  // The picture's row at F = −1 … 1 (Across::rowOf, looked up).
  static constexpr uint32_t kAcross = 512;
  mutable std::array<float, kAcross + 1> rowAt_{};
  mutable bool rowsRead_ = false;
};

}  // namespace pq::views::visualizer
