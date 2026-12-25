#pragma once

// VS.49: the bells of a stroke of the EQ brush while it is painted. What is painted is to be heard at once, and to stay as it is while the hand goes on;
// so this finds nothing anew. (fitBrush looks for the fewest bells for the whole of it: that is for when the button is up.)
//
//   a pass      the way of the pointer until it turns back in time (by more than EqBrush::back, as the mask has it) is one bell: at each moment as high and as
//               wide as what the pass has painted there. Moments that get no more paint keep theirs. (The lanes leave out
//               points that say nothing new, anew each time: kSame.)
//   its band    one of a few that are there, free over the pass. Where it comes to something else in its band it goes on in another one: paint adds up, so a
//               pass can be cut anywhere. A band serves again at another time.
//   none free   two passes that lie nearly on top of each other become one bell (kFine); there are none: what is new goes into the bell that is nearest to it, as
//               well as it can (tight()). The stroke as a whole makes up for that.
//
// Cost: some 5 µs for each moment that got paint. UI thread; not RT code.

#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <span>
#include <utility>
#include <vector>

#include "pq/document/eq_brush.h"

namespace pq::doc {

class LiveBells {
public:
  static constexpr Ticks kNoEnd = std::numeric_limits<Ticks>::max();
  struct Band {
    DeviceId id;
    Ticks from = 0, to = kNoEnd;  // it is free there: another stroke of its ends at `from` (0: none), and one begins at `to`
  };
  // The lanes of a band anew, knob positions: its gain from `from` to `to`, the other two as far as they go. (No points in those: it is at rest there.)
  struct Track {
    DeviceId band;
    Ticks from = 0, to = 0;
    std::vector<Breakpoint> gain, frequency, q;
  };

  explicit LiveBells(const EqBrush& brush);
  void add(std::span<const Band> bands);  // … it may use, those first that are first here (one that it has: nothing). What is painted before that waits for them

  // Before each BrushMask::moveTo, with the same: where the pointer will be. After it what changed (BrushMask::takeChanged).
  void moves(const BrushMask& mask, double tick, int pen = 0);
  void painted(BrushMask::Range r) noexcept;

  // What is different since laid(). Asked for again without that: all of it, with what came since.
  std::vector<Track> next(const BrushMask& mask);
  void laid() { asked_.clear(); }
  // It had no band for something that was painted since this was asked last, and what is heard is off by more than kPoor.
  bool tight() noexcept { return std::exchange(tight_, false); }

  static constexpr double kFine = 0.5, kPoor = 1.5;  // dB
  static constexpr double kSame = 0.02;              // … what a lane may be off by for a point less, each of the three

private:
  struct Bell {
    float oct = 0.0f, half = 0.1f, db = 0.0f;  // above BrushMask::kLowHz; octaves to half of its dB; ≥ 0
  };
  struct Pass {
    int band = 0;
    int64_t first = 0;                      // the number of its first moment
    std::vector<Bell> bells;                // one a moment
    std::vector<std::vector<float>> paint;  // … and what it is of, dB by row, while the pass goes on
    int64_t last() const noexcept { return first + static_cast<int64_t>(bells.size()) - 1; }
    Bell at(int64_t n) const noexcept { return n < first || n > last() ? Bell{} : bells[static_cast<size_t>(n - first)]; }
  };
  struct Pen {
    bool down = false;
    double tick = 0.0, turn = 0.0;  // where it is; as far as it went, the way it goes
    int way = 0;                    // 1: later, −1: earlier
    size_t pass = kNone;
  };
  struct Span {
    int64_t a = 0, b = -1;
  };
  static constexpr size_t kNone = static_cast<size_t>(-1);

  Bell bellOf(std::span<const float> paint) const noexcept;
  Bell merged(const Bell& a, const Bell& b) const noexcept;
  double loss(const Pass& a, const Pass& b, int64_t from, int64_t to) const noexcept;  // the most that merged() is off, dB
  bool may(int band, int64_t a, int64_t b, size_t but = kNone) const noexcept;
  int bandFor(int64_t a, int64_t b, int way) const noexcept;  // −1: none
  bool makeRoom(int64_t a, int64_t b);
  void put(Pen& pen, int64_t a, std::vector<std::vector<float>> paint);
  void fold(const Pass& what);
  void into(Pass& to, const Pass& what);
  void dirty(int band, int64_t a, int64_t b);
  void catchUp(const BrushMask& mask);
  Track track(int band, Span& s) const;
  Ticks tickOf(int64_t n) const noexcept;

  double radius_, back_, sign_, step_;
  int64_t gap_;  // moments between two passes in a band
  size_t rows_;
  double rowStep_;
  std::vector<Band> bands_;
  std::vector<Pass> passes_;  // (one that was put into another has no bells)
  std::array<Pen, BrushMask::kPens> pens_;
  std::map<int64_t, std::vector<float>> seen_;  // all that is in the passes, by moment: dB by row
  BrushMask::Range changed_;
  std::vector<float> column_;
  std::map<int, Span> dirty_, asked_;  // by band: where its lanes are others: since next() was asked last, and before that since laid()
  bool tight_ = false;
};

}  // namespace pq::doc
