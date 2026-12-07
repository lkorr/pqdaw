#pragma once

// LV.2 (pq/document/modules.h "FD.4: the Matrix", Face): the Matrix's ROUTING VIEW ("matrixroute"), unfolded under the
// face by its chevron — N input dots on the left, N output dots on the right and a micro cable for every weight of the
// Mix matrix between them (colour: the sign, value / signal; alpha and width: |w|; |w| < kShownBelow not drawn), so
// Mix 0 shows N straight lines and Mix 1 the full Hadamard fan. With Stages S > 1, S such bundles left to right (the
// real signal path), the per-lane delays of "Delays k" between them as bars (length: doc::matrixStageTime). Lanes the
// Matrix's lane mask switches off are dimmed. Mix is the bound control's shown position (the ghost pass: the modulated
// one).
//
//   binding  slot 0: the Mix control (a Control binding on the Mix value block); slot 1: the Matrix group's
//            kLaneCountSetting (the group: N, Stages and the lane mask are read from it once per document revision).
//   cost     the weights are computed only when N or Mix changes (MatrixRouteWeights: doc::matrixMixWeights into a
//            fixed array, no allocation); a paint is ≤ S · N² + (S − 1) · N lines and 2 · S · N dots.
//
// UI thread only.

#include <array>
#include <cstdint>

namespace pq::views::panel {

// The Mix matrix the view draws, cached by (lanes, mix).
class MatrixRouteWeights {
public:
  static constexpr uint32_t kMaxLanes = 16;
  static constexpr double kShownBelow = 1e-3;  // a weight this small draws no cable
  // The weights at `lanes` (2, 4, 8, 16; else none) and `mix` (clamped to 0 … 1); recomputed only when either changed.
  // Returns whether it recomputed.
  bool update(uint32_t lanes, double mix) noexcept;
  uint32_t lanes() const noexcept { return lanes_; }
  double mix() const noexcept { return mix_; }
  // out[i] = Σ_j weight(i, j) · in[j] (doc::matrixMixReference's layout).
  double weight(uint32_t out, uint32_t in) const noexcept { return m_[static_cast<size_t>(out) * lanes_ + in]; }
  bool shown(uint32_t out, uint32_t in) const noexcept;
  uint32_t shownCount() const noexcept;  // the cables one bundle draws
  uint64_t computations() const noexcept { return computed_; }

private:
  std::array<double, kMaxLanes * kMaxLanes> m_{};
  uint32_t lanes_ = 0;
  double mix_ = -1.0;
  uint64_t computed_ = 0;
};

}  // namespace pq::views::panel
