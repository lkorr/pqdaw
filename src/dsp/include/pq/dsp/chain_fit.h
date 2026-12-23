#pragma once

// What a chain of effects did to a sound (VS.12; docs/plans/VS.md): from the spectra of the sound before it and after it,
//
//     after = G · before + added
//
//   G      a gain (with a phase) per channel, as smooth over frequency as a third of an octave: a fader, a pan, an EQ, a slow
//          compressor are in it, and a fast one's movement, which is one gain for everything (Stage 1).
//   added  what no such gain explains: a reverb's tail, echoes, a drive's harmonics, a chorus.
//
// The usual dual-channel measurement (Sxy / Sxx, the rest = 1 − coherence), with averages that forget. Two stages:
//   1  every hop, one real gain for all bands together (per window: the long one sees less of a quick movement): with hundreds of
//      bins it has practically no error of its own. Bands count by how loud they usually are, so the bass does not decide alone.
//   2  slowly (kSeconds), a complex gain that is a straight line from each band's middle to the next, a third of an octave on (at
//      least kLeastBins bins), of what stage 1 left over: least squares. A narrower fit would explain a reverb away: for a held
//      note it is only another gain and phase at each partial. A wider one leaves the edges of an EQ in what was added.
// What the fit cannot know it does not show (settle()). Its error is a part of the sound that it predicted, and it says itself
// how large that part is:
//   where its gain bends over frequency   it is a straight line between two bands: an EQ's curve is not (−22 dB under the bend)
//   where its gain moves over time        a window sees one gain, a compressor's attack is many (about the variance of ln g)
// A reverb does neither to it, so one that is as quiet as the error of a steep EQ is still seen.
// A band that has heard little yet explains too much: n independent averages leave (n − 1) / n of what is really added, which is
// put right; under kSure of them nothing is shown rather than something wrong.
//
// Not told apart, by nature: a harmonic that falls on a partial the sound has itself, in a fixed phase, is a gain; a filter that
// moves faster than kSeconds or is steeper than a third of an octave leaves some of the sound in what was added.
//
// Both spectra are of the same moment of the sound: the chain's latency is taken out before (whole frames; the part of one that
// remains is a phase, which G holds). One thread; step() allocates nothing after the first.

#include <array>
#include <cstdint>
#include <vector>

#include "pq/dsp/source_analyzer.h"

namespace pq::dsp {

class ChainFit {
public:
  static constexpr float kSeconds = 0.3f, kBandsPerOct = 3.0f, kLeastBins = 3.0f, kSure = 8.0f;

  explicit ChainFit(const SourceKernel& kernel);  // allocates
  void restart() noexcept;                        // the averages begin anew; the last gain stands until something is heard

  // One hop. `added` holds what is left (its lanes are made the first time). gain[r]: |G|² of row r as it is now, both channels
  // together; where nothing was heard yet, the last known one (1 at first).
  void step(const SourceSpectra& before, const SourceSpectra& after, SourceSpectra& added, float* gain);

  // Of a column made of `added`, not more than kHops hops old: only what is more than the fit's error there. `after`: the powers of
  // the same column of what left the chain. Around each row (a third of an octave) the level of what is left is compared with the
  // error: under it nothing stays, kOpen dB over it all does. A gain that moves spreads a loud sound: that error falls by kSkirt dB
  // an octave to its sides, the other by kNearSkirt. Together they are never over kMostError. (Lower or narrower, more of a drive is
  // kept, 24 -> 29 ... 40 %, but an EQ and a compressor alone show lines again.)
  static constexpr uint32_t kHops = 16;
  static constexpr float kLeastError = -40.0f, kMostError = -6.0f, kBend = -18.0f, kMove = 3.0f, kOpen = 8.0f, kSkirt = 12.0f, kNearSkirt = 20.0f;  // dB
  void settle(const float* after, SourceColumn& added) const noexcept;

private:
  static constexpr size_t kMostBands = 64;
  struct Run {  // the bins between the middles of two bands, in eights
    int32_t bin = 0;         // the first
    uint32_t at = 0, n = 0;  // in `up` and `in`; eights
  };
  struct Part {  // one of the two windows
    int32_t first = 0, bins = 0;  // the lanes' first bin; the last one that is fitted + 1
    uint32_t lane = 0;            // floats a lane
    uint32_t bands = 0;
    std::vector<Run> runs;        // bands + 1: below the first, between, above the last
    AlignedBuffer<float> up, in;  // a bin's share of the band above it; 1 for the run's bins, 0 for what fills the eight
    std::vector<float> sure;      // independent bins of a band
    // Per band and channel, the averages: |x|² by its tent squared, by its tent and the next one, y · conj x by its tent.
    std::vector<std::array<double, 2>> xx, xn, xr, xi;
    std::vector<double> up1;                        // scratch: slow()
    std::vector<std::array<float, 2>> hr, hi;       // G of stage 2
    std::vector<float> usual;                       // |x|² of both channels as it usually is
    std::vector<std::array<float, 8>> now;          // this hop: xx L, R; xr L, R; xi L, R; xn L, R
    float g = 1.0f;                                 // stage 1, this hop's
    double heard = 0.0;                             // hops averaged: 1 − (1 − a)^n
    float frames = 1.0f;                            // hops a window is long, half: how far apart two are independent
  };
  void build(Part& p, const SourceKernel::Chain& c, double binHz, float loHz, float hiHz, float independentHops);
  static void cross(Part& p, const float* x, const float* y) noexcept;
  void fast(Part& p) noexcept;
  void slow(Part& p) noexcept;
  void rest(const Part& p, const float* x, const float* y, float* e) const noexcept;

  struct Hop {  // of the last kHops: what settle() asks for
    double centre = -1e300;
    float g[2] = {}, energy[2] = {};  // ln of stage 1's gain; what it predicted (the long window's: 1)
    std::array<float, kMostBands> bend[2] = {};
  };
  void note(double centre, bool main, bool low) noexcept;
  float moved(double centre) const noexcept;

  Part main_, low_;
  std::vector<Hop> hops_;
  uint32_t hop_ = 0;  // the next one's place
  float coef_ = 0.03f;
  struct RowOf {
    uint16_t band;
    float up;
  };
  std::vector<RowOf> mainRow_, lowRow_;  // a row's place between two bands
  std::vector<float> seam_;              // how much of the main window a row is
};

}  // namespace pq::dsp
