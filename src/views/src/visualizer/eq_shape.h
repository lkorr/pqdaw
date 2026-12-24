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

#include <array>
#include <complex>
#include <cstdint>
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
// Where a band does anything: not while its gain is 0 dB, nor while a High Pass or Low Pass that is drawn (VS.42) is open.
TickSpan bandActs(const doc::PaintBand& b) noexcept;
// |H|² of a band at `tick` for the middle of every row, multiplied into `rows` (kRows, 32-byte aligned).
void timesBand(const doc::PaintBand& b, double tick, double sampleRate, float* rows) noexcept;
// What comes through, row by row and with its phase: a Mix adds the sound as it came in to what the whole EQ makes of it, so that what a band
// is heard to do depends on what the others do.
struct Through {
  alignas(32) std::array<float, kRows> re, im;
  Through() noexcept { re.fill(1.0f), im.fill(0.0f); }
  Through& operator*=(const Through& o) noexcept;
};
// … an EQ at `tick`, its Output too, but for its dynamic bands and what is not known of it (EqShape has the same).
Through throughStill(const doc::PaintEq& e, double tick, double sampleRate) noexcept;
// … a dynamic band while it applies `db`: a share of what the band at its Gain makes of the sound, as it is heard
// (pq/dsp/band_dynamics.h; wider than a band that stands at `db`).
Through throughDynamic(const doc::PaintBand& b, double tick, double sampleRate, double db) noexcept;
// By how much more power leaves the EQ with `with` in it than with `without`: |1 + mix · (with − 1)|² / |1 + mix · (without − 1)|², kRows.
void throughMix(const Through& with, const Through& without, float mix, float* power) noexcept;
// Its response at any frequencies (Hz), h[i] *= H(hz[i]): for a curve, which is finer than the rows, and with a Mix (VS.10).
void timesBandAt(const doc::PaintBand& b, double tick, double sampleRate, std::span<const double> hz, std::complex<double>* h) noexcept;
// … with what turnsOf() makes of the frequencies, for many bands at the same ones (VS.26: it is most of the work).
void timesBandAt(const doc::PaintBand& b, double tick, double sampleRate, std::span<const std::complex<double>> turns, std::complex<double>* h) noexcept;
void turnsOf(std::span<const double> hz, double sampleRate, std::vector<std::complex<double>>& out);
// Nothing of the sound changes in it at that time (its gain is 0 dB there: before and after what is painted; a cut filter that is open).
bool restsAt(const doc::PaintBand& b, double tick) noexcept;
// It does the same at both.
bool sameAt(const doc::PaintBand& b, double tick0, double tick1) noexcept;

}  // namespace pq::views::visualizer
