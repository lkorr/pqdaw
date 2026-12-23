#pragma once

// VS.4: an EQ (pq/document/paint_eq.h) as the picture's gain: the response the audio engine plays, designed by the same
// code (pq/dsp/svf_design.h: the kernel's own coefficients), at the middle of every row and, for bands with lanes, at the ticks
// of each column. The bands that do not move are one table; a moving one costs a design and a pass over the rows per moment,
// where its gain is not 0 dB.
//   moments    1, 2, 4 or 8 in a column of 1, 4, 16 or 64 grid columns; the mean of their power, as the print's coarse
//              columns are means
//   differs    tight: only from the first to the last point of a lane that is not the same, and only where the band does
//              anything: a new stroke draws the columns under it again, not the song
//
// UI thread. Costs: tests/views/test_eq_lines.cpp "eq shape perf".

#include <complex>
#include <optional>
#include <span>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/document/paint_eq.h"
#include "row_gain.h"

namespace pq::views::visualizer {

class EqShape final : public RowGain {
public:
  EqShape(doc::PaintEq eq, double sampleRate);
  const doc::PaintEq& eq() const noexcept { return eq_; }
  double sampleRate() const noexcept { return rate_; }

  TickSpan acts() const noexcept override;
  TickSpan differs(const RowGain& o) const noexcept override;
  bool pairs(const RowGain& o) const noexcept override;  // the same block
  const float* still() const noexcept override { return moving_.empty() ? still_.data() : nullptr; }
  uint32_t over(double tick0, double tick1, float* out) const noexcept override;

private:
  void mixed(const float* wet, float* out) const noexcept;
  struct Moving {
    uint32_t band = 0;  // in eq_
    TickSpan acts;
  };
  doc::PaintEq eq_;
  double rate_;
  float mix_ = 1.0f;
  AlignedBuffer<float> still_;    // the bands that do not move, and the output (and the Mix, when nothing moves)
  AlignedBuffer<float> through_;  // with a Mix: the same with its phase, before it (kRows re, kRows im)
  bool flat_ = true;            // still_ is all 1
  std::vector<Moving> moving_;
};

// Where the bands of an EQ in two states do something else (its Output, its Mix and whether it is on are the same).
TickSpan bandsDiffer(const doc::PaintEq& a, const doc::PaintEq& b) noexcept;
// Where two states of a band are not the same, whether it does anything there or not: from the first to the last point of a lane that
// is another one, or everywhere (another type, a knob, switched off).
TickSpan bandDiffers(const doc::PaintBand& a, const doc::PaintBand& b) noexcept;
TickSpan laneDiffers(const doc::PaintParam& a, const doc::PaintParam& b) noexcept;  // … of one of its controls
// Where a band does anything: not while its gain is 0 dB.
TickSpan bandActs(const doc::PaintBand& b) noexcept;
// |H|² of a band at `tick` for the middle of every row, multiplied into `rows` (kRows, 32-byte aligned).
// `db`: of a dynamic band, the gain it applies at that moment: the sound with a share of what the band at its Gain makes of it, as it is
// heard (pq/dsp/band_dynamics.h; wider than a band that stands at `db`).
void timesBand(const doc::PaintBand& b, double tick, double sampleRate, float* rows, std::optional<double> db = {}) noexcept;
// Its response at any frequencies (Hz), h[i] *= H(hz[i]): for a curve, which is finer than the rows, and with a Mix (VS.10).
void timesBandAt(const doc::PaintBand& b, double tick, double sampleRate, std::span<const double> hz, std::complex<double>* h) noexcept;

}  // namespace pq::views::visualizer
