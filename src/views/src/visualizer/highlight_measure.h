#pragma once

// VS.3: what of every shown source lies in a highlight, measured from the prints (highlight.h has the sums).
//
//   the song       PrintStore::View::energy() over the shape's regions. A frame's worth at a time (kColumnsAFrame): 16 sources
//                  over 8 bars are one frame, over 80 bars four; meanwhile the last numbers stand.
//   stereo image   what the image shows (StereoPane::slice): stopped its one stretch, while playing the last second in
//                  slices of a few columns, each kept until its print changes. Reading them is one thing (readSound), what
//                  a shape covers of them another and quick (weigh): a loop that moves needs only that.
//   last second    the one the analysis has printed: it is kBehind late. What a source has not printed again since that
//                  moment was played (muted by a solo, its old print still there) is not in it.
//   the EQs (VS.4b)  the numbers are of the sound as it would be played now, as the picture shows it: every stretch that was heard
//                  through one EQ is weighed by now / then of its own, and all of them by what the group's or the master's EQs do to
//                  them together (setGains, rowWeights).
// UI thread.

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "highlight.h"
#include "pq/core/aligned_buffer.h"
#include "pq/views/visualizer_port.h"
#include "print_picture.h"
#include "stereo_pane.h"

namespace pq::views::visualizer {

class HighlightMeasure {
public:
  static constexpr int64_t kColumnsAFrame = 70'000;     // sources × grid columns
  static constexpr int64_t kColumnsASource = 3000;      // what a source costs besides (a loop's strips)
  static constexpr double kSeconds = 1.0, kBehind = 0.17;
  static constexpr int64_t kSlice = 4, kMostSlices = 32;  // grid columns; of a second
  struct Source {
    uint32_t source = 0, revision = 0;
    std::shared_ptr<const StillRights> still;  // PrintPicture::Source's
    friend bool operator==(const Source&, const Source&) = default;
  };

  explicit HighlightMeasure(VisualizerPort& port) : port_(port) {}
  // SourceShare::source is a place in this list. False: they are the same. `others`: not only edited since (a revision): what
  // was measured of them says nothing. Else it stands, and so does a measurement that is going on: the prints did not change.
  bool setSources(std::vector<Source> sources, bool others);
  // What the EQs do to each of them now and did when it was printed, and to `all` of them together (the picture's: as many as there
  // are sources). False: the same. The last numbers stand until they are measured again.
  // VS.12: and the chain, as the picture has it: after it, every source but what it added is weighed by what it does.
  bool setGains(std::span<const PrintPicture::Source> sources, RowGainPtr all, const PrintPicture::Chain& chain = {});
  // The last finished ones.
  const HighlightShares& shares() const noexcept { return shares_; }
  bool after() const noexcept { return chain_.gain != PrintPicture::Chain::kNone; }  // VS.12: counted after the chain
  void forget() { shares_ = {}, next_ = kIdle; }

  // ---- the song ----
  void begin(const HighlightShape& shape);
  bool busy() const noexcept { return next_ != kIdle; }
  bool step();  // a frame's worth; true: shares() are new
  // Something in the measured stretch was printed since begin().
  bool changed() const;

  // ---- the stereo image ----
  void readSound(StereoPane& pane, double now);
  void weigh(const HighlightShape& shape);
  uint32_t slicesRead() const noexcept { return read_; }  // (tests: kept ones are not read again)

private:
  // What is done to source `i` now that was not done to it when it was printed at `revision` (now / then × all_, as the picture
  // draws it), as a factor for the power of each of the kRows rows; null: nothing. The mean over `time` of what moves. Valid
  // until the next call.
  const float* rowWeights(const dsp::PrintStore::View& view, size_t i, uint32_t revision, StereoPane::Columns time);
  // chain_'s gain over `time`, the mean, on top of `out`.
  void chained(const dsp::PrintStore::View& view, StereoPane::Columns time, float* out);
  bool chains(size_t i) const noexcept { return chain_.gain != PrintPicture::Chain::kNone && sources_[i].source != chain_.added; }
  // Σ power × ticks of source `i` in regions_, each stretch of it by the weights of the EQ it was heard through; pieces of at
  // most kPieces a highlight where the EQ moves.
  double energy(const dsp::PrintStore::View& view, size_t i);
  static constexpr int64_t kPieces = 64;
  bool weighed(size_t i) const noexcept { return all_ != nullptr || chains(i) || (i < gains_.size() && gains_[i].any()); }
  struct Gain {
    RowGainPtr now;
    std::shared_ptr<const PrintedGains> then;
    friend bool operator==(const Gain&, const Gain&) = default;
    bool any() const noexcept { return now != nullptr || (then != nullptr && std::any_of(then->begin(), then->end(), [](const PrintedGain& g) { return g.gain != nullptr; })); }
  };

  static constexpr size_t kIdle = ~size_t{0};
  struct Part {
    StereoPane::Columns time;
    uint32_t since = 0;
  };
  struct Kept {
    Part part;
    uint32_t newest = 0, count = 0;  // of the columns in it that count: the newest stamp, how many
    bool weighted = false;           // by rowWeights(): read again each time, its print's stamps do not tell when that changes
    PanSlice sound;
  };
  VisualizerPort& port_;
  std::vector<Source> sources_;
  std::vector<Gain> gains_;  // by source, or none
  RowGainPtr all_;
  PrintPicture::Chain chain_;  // its gain, who does not go through it, and how much later than these prints its sum is drawn
  GainRatio ratio_;
  AlignedBuffer<float> weights_, by_;
  std::vector<dsp::PrintStore::Region> piece_;
  HighlightShares shares_, building_;
  std::vector<dsp::PrintStore::Region> regions_;
  std::vector<HighlightShape::Stretch> strips_;
  StereoPane::Columns span_;
  double ticks_ = 0.0;
  size_t next_ = kIdle;
  uint32_t stamp_ = 0;
  std::vector<Part> parts_;
  std::vector<std::vector<std::unique_ptr<Kept>>> kept_;  // by source, then part
  std::vector<std::unique_ptr<Kept>> spare_;
  std::vector<SourceShare> covered_;  // stopped: what is missing, what is old
  PanMask mask_;
  uint32_t read_ = 0;
};

}  // namespace pq::views::visualizer
