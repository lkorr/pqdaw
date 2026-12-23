#pragma once

// The Visualizer's analysis of ONE source (VS.1; docs/plans/VS.md): a stereo signal in, a column of 384 log rows
// (20 Hz … 20 kHz) per hop out, each cell holding the POWER that fell into it, its pan and (per 4 rows) its width. One
// analysis feeds both views: the stereo image draws newest(), the print (pq/dsp/print_store.h) keeps the columns.
//
//   two windows     2048 samples (43 ms) for the mids and highs, 128 ms for the lows on the signal decimated by 8. Both are
//                   centred on the same instant and fade into each other between 400 and 600 Hz by ROW, with weights that
//                   sum to 1: a tone there lands on the same row in both, so its power is counted once.
//   transforms      L + iR goes through ONE complex FFT per window. The Hann window, its derivative (which gives each
//                   bin's true frequency) and the time-weighted window (its true time) are short sums over neighbouring
//                   bins of that spectrum (3, 2 and 16 of them) instead of two more FFTs.
//   where the power goes   (reassignment, Auger–Flandrin; one position per bin for both channels)
//                   frequency: a bin whose neighbour points at the same frequency (a partial, its sidelobes included) puts
//                   its power there, a line one or two rows wide whatever the window's lobe; any other bin (noise,
//                   transients) spreads it over its own width, at the bottom several rows, fading into its neighbours
//                   (a tent up to their middles: no steps between bins): rows share a bin, they never repeat it. Time: a bin whose neighbour points at the same moment (an onset, a glide) puts its
//                   power into that moment's column, so an attack is a column or two wide, not a window.
//                   Every bin's power is counted exactly once, whatever is decided about its place.
//
// Units: power[r] = the mean square of L plus that of R in row r (a full-scale sine in both channels is 1 = 0 dB, hard
// left it is 0.5), so the cells of a region sum to the region's energy and shares between sources are sums (VS.3).
// Content outside 20 Hz … 20 kHz is in no cell.
//   pan    (R − L) / (R + L) in power (as the Stereo Image): exact for a panned mono source at any level
//   width  1 − Re⟨L·conj R⟩ / sqrt(⟨|L|²⟩⟨|R|²⟩), averaged over 4 rows and kWidthSeconds: 0 mono (panned or not),
//          1 unrelated channels, 2 the right the inverse of the left. An inverted source is in the centre with width 2.
//          What is averaged counts only as much as it still sounds (fadePast(), stereo.h): a mono hit after a wide one is
//          mono from its first column on. Under kSeamHiHz one that begins within half a long window (64 ms) of the wide
//          one's end has its rest in its first columns.
//   heard  the power around each width cell in the SHORT window at the column's centre, a tone's about its power: what an
//          average over the columns goes by (StereoEase). The cells' own power is no guide there: in the lows it comes in
//          spikes (reassigned in time). Of the newest column only.
//
// Spectra (VS.12): keep() hands out every window's transform beside the columns, and pushSpectra() makes columns of windows
// somebody else worked out (what is left of a sound when another one is taken off it: chain_fit.h).
//
// Delay: a column is computed once the stream is half a long window (64 ms) past it: newest(). It is final, and handed to
// the sink, another 64 ms later (no later window reaches it any more): delayFrames(), 129 ms.
//
// Silence: a source whose windows hold nothing over −120 dBFS runs no transform; its columns are the shared empty one
// (silent = true). pushSilence() does not even look at samples: about 10 ns per column.
//
// Rates of 88.2 kHz and up are halved (or quartered) first, so the transforms' cost does not grow with the rate.
// Threads: one thread for a kernel and all analysers made on it (the analysis worker). push() allocates nothing.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "pq/core/aligned_buffer.h"

namespace pq::dsp {

class ComplexFft;

struct SourceColumn {
  static constexpr uint32_t kRows = 384, kWidthRows = 4, kWidthCells = kRows / kWidthRows;
  static constexpr float kFMin = 20.0f, kFMax = 20000.0f;
  alignas(32) std::array<float, kRows> power{};       // row 0 = the lowest
  alignas(32) std::array<float, kRows> side{};        // the mean square of R minus that of L
  alignas(32) std::array<float, kWidthCells> width{};  // 0 … 2; cell c = rows [4c, 4c + 4)
  alignas(32) std::array<float, kWidthCells> heard{};  // newest() only
  double centre = 0.0;  // the stream frame at its middle; it stands for [centre − frames / 2, centre + frames / 2)
  double frames = 0.0;
  bool silent = true;   // every cell is 0

  float pan(uint32_t r) const noexcept { return power[r] > 0.0f ? side[r] / power[r] : 0.0f; }
};

// Rows as a coordinate: row r covers [r, r + 1), 20 Hz is 0, 20 kHz is kRows.
float sourceRowOf(float hz) noexcept;
float sourceRowHz(float row) noexcept;

// One column's windows as they were transformed: per window four lanes of floats, the real and imaginary parts of P = L + iR
// and Q = L − iR at every bin the analysis reads, unwindowed. Which bins: SourceKernel::laneFloats(), its chains.
struct SourceSpectra {
  double centre = 0.0;             // the stream frame at the windows' middle
  bool main = false, low = false;  // that window holds something; else its lanes are not filled in
  AlignedBuffer<float> mainLanes, lowLanes;
};
// Those still to be read, oldest first. One thread. Allocates until it was as long as it gets.
class SpectraQueue {
public:
  bool empty() const noexcept { return count_ == 0; }
  size_t size() const noexcept { return count_; }
  const SourceSpectra& front() const noexcept { return *ring_[first_]; }
  void pop() noexcept { first_ = (first_ + 1) % ring_.size(), --count_; }
  void clear() noexcept { count_ = 0; }
  SourceSpectra& push();  // to be filled in

private:
  std::vector<std::unique_ptr<SourceSpectra>> ring_;
  size_t first_ = 0, count_ = 0;
};

// The transforms, tables and scratch every source of one sample rate shares.
class SourceKernel {
public:
  static constexpr uint32_t kFft = 2048, kLowFft = 768, kLowFactor = 8, kHop = 512;  // at the base rate (≤ 48 kHz-ish)
  static constexpr uint32_t kReachCols = kLowFft / 2 * kLowFactor / kHop;  // how many columns a bin's power may move: 6
  static constexpr float kSeamLoHz = 400.0f, kSeamHiHz = 600.0f;
  static constexpr float kWidthSeconds = 0.1f;

  explicit SourceKernel(double sampleRate);  // allocates
  ~SourceKernel();
  SourceKernel(const SourceKernel&) = delete;
  SourceKernel& operator=(const SourceKernel&) = delete;
  double sampleRate() const noexcept { return sampleRate_; }
  uint32_t rateFactor() const noexcept { return factor_; }        // the input is decimated by this first (1, 2, 4)
  uint32_t hopFrames() const noexcept { return kHop * factor_; }  // input frames per column
  // How far (input frames) the stream must reach past a column's centre: for newest(), and for the final column.
  uint32_t newestDelayFrames() const noexcept { return reach_ * factor_ + inHalf_; }
  uint32_t delayFrames() const noexcept { return newestDelayFrames() + kReachCols * hopFrames(); }

private:
  friend class SourceAnalyzer;
  friend class ChainFit;
  static constexpr uint32_t kMaxBoxes = 64, kPad = 16;
  static constexpr uint32_t kTimeTerms = 8;
  static constexpr uint32_t kAroundCells = 48, kAroundBins = 40;       // the width cells up to kSeamHiHz; the short window's bins they need
  static constexpr uint32_t kOutside = SourceColumn::kRows + 1;    // the row of what is outside the axis
  static constexpr uint32_t kStride = 4 * (SourceColumn::kRows + 4);  // floats per open column: {S, side, X, 0} a row
  static constexpr uint32_t kOpen = 16;                            // open columns (≥ 2 kReachCols + 2, a power of two)
  struct Chain {
    std::unique_ptr<ComplexFft> fft;
    std::array<float, kTimeTerms> time{};  // the lines of the time-weighted window (columns from its centre)
    uint32_t k0 = 1, k1 = 1;     // the bins it analyses
    uint32_t boxes = 1;          // bins below this one are wider than a row
    float reach = 1.0f;          // half its window, columns
    float rowBase = 0.0f;        // row coordinate of bin 1, minus ½
    float scale = 1.0f;          // |X|² → mean square
    std::array<uint16_t, kMaxBoxes + 1> tentRow{}, tentAt{};  // a wide bin's first row; where its shares start in `tents`
    std::vector<float> tents;    // each wide bin's share per row, 1 in all (what lies outside the axis is not there)
  };
  void buildChain(Chain& c, uint32_t n, double rate, float hzLo, float hzHi);
  // Adds one window's bins (z: interleaved, 16-byte aligned) to the open columns around column `at` of the ring `open`;
  // weight: its share per row.
  void run(Chain& c, const float* z, const float* weight, float* open, int64_t at) noexcept;
  // The two halves of it: the transform, unpacked into the lanes, and from there into the columns.
  void transform(Chain& c, const float* z) noexcept;
  void place(Chain& c, const float* weight, float* open, int64_t at) noexcept;
  // The lanes' floats for a chain, one lane: from bin firstBin(c), a multiple of 8.
  static int32_t firstBin(const Chain& c) noexcept { return static_cast<int32_t>(c.k0) - static_cast<int32_t>(kTimeTerms) - 1; }
  static uint32_t laneFloats(const Chain& c) noexcept { return (c.k1 - c.k0 + 2 * kTimeTerms + 2 + 8 + 7) / 8 * 8; }
  void saveLanes(const Chain& c, AlignedBuffer<float>& out) const;  // allocates the first time
  void loadLanes(const Chain& c, const AlignedBuffer<float>& in) noexcept;
  // The power around each of the first kAroundCells width cells (3 bins to each side) in the short window `run` transformed last.
  void around(float* out) const noexcept;
  // Σ taps · z from frame z on (interleaved), for the two decimators.
  static void fir(const float* z, const float* taps, uint32_t n, float* out) noexcept;

  double sampleRate_ = 48000.0, baseRate_ = 48000.0;
  uint32_t factor_ = 1;
  uint32_t inHalf_ = 0, lowHalf_ = 0;    // the decimators' reach on each side (their input's frames)
  uint32_t reach_ = 0;                   // base frames past a centre the long window needs
  AlignedBuffer<float> inTaps_, lowTaps_;  // each tap twice (interleaved L, R)
  uint32_t inTapFloats_ = 0, lowTapFloats_ = 0;
  Chain main_, low_;
  float widthCoef_ = 0.1f;               // the width's averages, per hop
  std::array<uint8_t, kAroundCells> aroundBin_{};                 // around(): a cell's first bin,
  alignas(32) std::array<float, 8 * kAroundCells> aroundTaps_{};  // and what it takes of eight from there
  AlignedBuffer<float> weightMain_, weightLow_;  // per row (+ padding)
  AlignedBuffer<float> spec_;            // a transform's output
  AlignedBuffer<float> pr_, pi_, qr_, qi_;  // Z[k] and conj Z[−k]
  AlignedBuffer<float> cell_, pos_, when_;  // per bin: {S, side, X, 0}, its frequency (bins), its time (columns)
  AlignedBuffer<float> frac_, late_;     // the share of the row above, of the column after
  AlignedBuffer<int32_t> row_, col_, tonal_;
};

class SourceAnalyzer {
public:
  // `kernel` outlives it. Allocates; `frame` is the stream position of the first sample pushed.
  explicit SourceAnalyzer(SourceKernel& kernel, double frame = 0.0);
  // Starts over at stream position `frame` (nothing of the past is kept).
  void restart(double frame) noexcept;

  // Feeds samples; every final column goes to sink(const SourceColumn&), in order, kernel.hopFrames() apart, the first
  // centred on the start position, each delayFrames() behind the newest sample.
  template <class Sink>
  void push(const float* l, const float* r, uint32_t n, Sink&& sink) noexcept {
    while (n > 0) {
      const uint32_t k = std::min(n, kChunk);
      feed(l, r, k);
      l += k;
      r += k;
      n -= k;
      drain(sink);
    }
  }
  // n frames of silence, or a gap (samples the reader lost): the stream moves on, without reading anything.
  template <class Sink>
  void pushSilence(uint64_t n, Sink&& sink) noexcept {
    while (n > 0) {
      const auto k = static_cast<uint32_t>(std::min<uint64_t>(n, kChunk));
      feedSilence(k);
      n -= k;
      drain(sink);
    }
  }
  // The same for one column's windows that are given instead of samples (one a call, kernel.hopFrames() apart). An analyser is
  // fed either this way or with samples.
  template <class Sink>
  void pushSpectra(const SourceSpectra& s, Sink&& sink) noexcept {
    given(s);
    if (++frame_ > kReach) sink(finished(frame_ - 1 - kReach));
  }
  // From now on every window's spectra go into `queue` as well (null: no more), those of silence empty. Not owned.
  void keep(SpectraQueue* queue) noexcept { queue_ = queue; }
  // The newest column (its number: computed()): what a live display draws, half the delay behind the sink's. What an
  // attack puts into it from windows still to come is missing (a click reads up to 3 dB low); steady sound is whole.
  void newest(SourceColumn& out) const noexcept;
  uint64_t computed() const noexcept { return static_cast<uint64_t>(frame_); }
  double position() const noexcept { return origin_ + static_cast<double>(pushed_); }  // the stream frame pushed so far
  bool silent() const noexcept { return idle_ && opened_ < frame_ - kReach; }  // nothing left in any window or column
  uint64_t transforms() const noexcept { return ffts_; }  // tests: complex FFTs run

private:
  static constexpr uint32_t kChunk = 512;      // input frames per step
  static constexpr uint32_t kBase = 8192, kLow = 2048;  // frames the two histories hold
  static constexpr float kSilence = 1e-6f;     // −120 dBFS
  static constexpr int64_t kReach = SourceKernel::kReachCols;

  template <class Sink>
  void drain(Sink&& sink) noexcept {
    while (written_ >= frame_ * SourceKernel::kHop + static_cast<int64_t>(k_->reach_)) {
      analyse();
      if (++frame_ > kReach) sink(finished(frame_ - 1 - kReach));
    }
  }
  int64_t next() const noexcept { return frame_ * SourceKernel::kHop; }  // the next window's centre (base frames)
  void feed(const float* l, const float* r, uint32_t n) noexcept;
  void feedSilence(uint32_t n) noexcept;
  void append(uint32_t n) noexcept;   // n base frames were written at the end of base_: the low history follows
  float* room(uint32_t n) noexcept;   // the end of base_, with room for n frames
  void wake() noexcept;               // silence → sound: the histories hold zeros up to here
  void forget() noexcept;             // the averages' past
  void rest() noexcept;               // sound → silence: nothing audible is left in any window
  void analyse() noexcept;            // the windows at next() into the open columns
  void given(const SourceSpectra& s) noexcept;  // those of `s`
  void openColumns() noexcept;        // the ones the windows at next() may reach for the first time
  void widths(bool mainLoud) noexcept;  // the newest column's
  bool open(int64_t c) const noexcept { return c >= 0 && at_[static_cast<size_t>(c) % SourceKernel::kOpen] == c; }
  const SourceColumn& finished(int64_t c) noexcept;
  bool fill(int64_t c, SourceColumn& out) const noexcept;  // an open column's cells; false: nothing audible

  SourceKernel* k_;
  double origin_ = 0.0;               // the stream position of base frame 0
  uint64_t pushed_ = 0;               // input frames
  int64_t written_ = 0;               // base frames
  int64_t frame_ = 0;                 // windows analysed: the next one's column
  int64_t loud_ = INT64_MIN / 2;      // the base frame after the newest audible one
  bool idle_ = true;                  // histories not kept: all silence
  int64_t baseAt_ = 0, lowAt_ = 0, lowWritten_ = 0;  // stream index of the histories' first frame; low frames so far
  AlignedBuffer<float> base_, low_, in_;  // interleaved L, R; in_: the input decimator's history
  int64_t inAt_ = 0;                  // the input frame in_ starts at
  AlignedBuffer<float> cells_;        // the open columns: column c at (c % kOpen) · kStride
  std::array<int64_t, SourceKernel::kOpen> at_{};  // which column a slot holds
  int64_t opened_ = -1;               // the newest open column
  alignas(32) std::array<float, SourceColumn::kWidthCells> wl_{}, wr_{}, wx_{};  // the width's averages
  alignas(32) std::array<float, SourceColumn::kWidthCells> heard_{}, before_{}, mean_{};  // and what they go by: fadePast()
  alignas(32) std::array<std::array<float, SourceColumn::kWidthCells>, SourceKernel::kOpen> width_{};
  uint64_t ffts_ = 0;
  SpectraQueue* queue_ = nullptr;
  SourceColumn col_, empty_;
};

}  // namespace pq::dsp
