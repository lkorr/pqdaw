#pragma once

// What the prints are worth now, for whoever adds them up (the stereo image, the highlight's numbers): every stretch of a source as
// it would be played, which is as the spectrogram draws it (PrintPicture has the same gains, column by column).
//   each       what a source was heard through when it was printed is taken out, what is done to it now put in (now / then,
//              row_gain.h). A dynamic band is in neither: what it does is not known before it is played.
//   all        on top of it the EQs of the group's or the master's that all of them go through; those are in no print
//   the chain  (VS.12) with After instead of them what the chain did to all of them there, measured, and its EQs' edits since. Where
//              it was never printed: as before the chain. What the chain added has it in it.
//   earlier    (VS.15) what goes into a sum that is heard later lies that much earlier in the prints: under()
// The last two are the same for all sources of a stretch, and made once for all of them (from begin() on).
// UI thread.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "highlight.h"
#include "pq/core/aligned_buffer.h"
#include "pq/views/visualizer_port.h"
#include "print_picture.h"

namespace pq::views::visualizer {

// A stretch of the song in the PrintStore's grid columns: [c0, c1).
struct GridColumns {
  int64_t c0 = 0, c1 = 0;
  friend bool operator==(const GridColumns&, const GridColumns&) = default;
};

class PrintWeights {
public:
  explicit PrintWeights(VisualizerPort& port) : port_(port) {}
  // PrintPicture::Source::now, ::then and ::over; the other calls' `i` is a place in this list. False: the same.
  bool setSources(std::span<const PrintPicture::Source> sources);
  // PrintPicture::setAll, setChain. False: the same.
  bool setAll(RowGainPtr all, const PrintPicture::Chain& chain);
  void clearSources() noexcept { gains_.clear(); }
  // The prints may have changed since the last calls.
  void begin() noexcept { kept_ = 0; }

  bool after() const noexcept { return chain_.gain != PrintPicture::Chain::kNone; }
  // Whether anything is done to source `i`, whose prints are under the number `source`.
  bool any(size_t i, uint32_t source) const noexcept { return all_ != nullptr || !chain_.sides.one() || goesThrough(source) || (i < gains_.size() && gains_[i].any()); }
  // What is done to it now that was not done to it when it was printed at `revision`, as a factor for the power of each of the kRows
  // rows; null: nothing. The mean over `time` of what moves. Valid until the next call. That is for a cell in the middle, of others it is
  // (1 + lean() · their pan) of it (doc::SideGains).
  const float* of(const dsp::PrintStore::View& view, size_t i, uint32_t source, uint32_t revision, GridColumns time);
  // Of the last of(): the groups of 8 rows there is nothing to be told from any more (GainRatio).
  uint64_t lost() const noexcept { return lost_; }
  float lean() const noexcept { return lean_; }
  // f(stretch, of() it) for all that is printed of the source in `time`: no stretch has two in it that were heard through different
  // EQs, and where something moves none goes over a multiple of `most`.
  template <class F>
  void pieces(const dsp::PrintStore::View& view, size_t i, uint32_t source, GridColumns time, int64_t most, F&& f) {
    const PrintedGains* const then = i < gains_.size() ? gains_[i].then.get() : nullptr;
    const bool moving = moves(i, source);
    for (int64_t c = time.c0; c < time.c1;) {
      int64_t end = moving ? std::min(time.c1, (c / most + 1) * most) : time.c1;
      uint32_t revision = 0;  // (columns that were never printed hold nothing: they belong to any stretch)
      if (then != nullptr) {
        const RowGain *first = nullptr, *here = nullptr;
        bool known = false;
        for (int64_t k = c; k < end; ++k) {
          const uint32_t r = view.revision(source, k);
          if (r == 0 || r == revision) continue;
          if (revision == 0) {
            known = gainThen(then, revision = r, first);
          } else if (gainThen(then, r, here) != known || here != first) {
            end = k;
          }
        }
      }
      if (then == nullptr || revision != 0) f(GridColumns{c, end}, of(view, i, source, revision, {c, end}));
      c = end;
    }
  }
  // Where in the prints what the picture shows at `time` is.
  GridColumns under(GridColumns time) const noexcept;
  // After: what is not known of the chain there, and what is from before an edit (coverage()).
  SourceShare chainAge(const dsp::PrintStore::View& view, GridColumns time) const;
  const LaneTime& late() const noexcept { return chain_.late; }

private:
  struct Gain {
    RowGainPtr now;
    std::shared_ptr<const PrintedGains> then;
    doc::SideGains over;
    friend bool operator==(const Gain&, const Gain&) = default;
    bool any() const noexcept { return !over.one() || now != nullptr || (then != nullptr && std::any_of(then->begin(), then->end(), [](const PrintedGain& g) { return g.gain != nullptr; })); }
  };
  bool goesThrough(uint32_t source) const noexcept { return after() && source != chain_.added; }
  bool moves(size_t i, uint32_t source) const noexcept;
  // all_ and, for who goes through it, the chain's gain, over `time`; in `sides` what its mixer's edits are of that.
  const float* shared(const dsp::PrintStore::View& view, bool withChain, GridColumns time, doc::SideGains& sides);
  // The chain's gain over `time`, the mean, on top of `out`.
  void addChain(const dsp::PrintStore::View& view, GridColumns time, float* out, doc::SideGains& sides);

  static constexpr size_t kKept = 72;  // stretches: more than a highlight or an image has
  struct Shared {
    GridColumns time;
    bool chain = false;
    AlignedBuffer<float> by;
    doc::SideGains sides;
  };
  VisualizerPort& port_;
  std::vector<Gain> gains_;  // by source, or none
  RowGainPtr all_;
  PrintPicture::Chain chain_;  // its gain, who does not go through it, and how much later than these prints its sum is drawn
  GainRatio ratio_;
  AlignedBuffer<float> own_, sum_, edit_;
  std::vector<Shared> shared_;
  size_t kept_ = 0, at_ = 0;  // so many of them are of now; the last one asked for
  uint64_t lost_ = 0;
  float lean_ = 0.0f;
};

}  // namespace pq::views::visualizer
