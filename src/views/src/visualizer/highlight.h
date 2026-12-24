#pragma once

// VS.3: a highlight: what somebody drew around in one of the Visualizer's pictures, and who sounds in it. Pure (no widgets):
// the gesture is highlight_tool.h, the card with the numbers highlight_readout.h.
//
//   shape         a freehand loop or a box. x: song ticks (the spectrogram) or pan −1 … +1 (the stereo image); y: rows of the
//                 PrintStore. In it is what the line goes around, whichever way and however often it winds (a circle drawn
//                 twice has no hole).
//   spectrogram   time × frequency → regions() → PrintStore::View::energy(). A box is one region; a loop is cut into at
//                 most kStrips strips of the song, on multiples of a power of two of grid columns (so each is read from
//                 one coarse column or few), each as high as the loop is at its middle.
//   stereo image  pan × frequency, over the time the picture shows → PanMask. NOT by the pan of the cells alone: a wide
//                 sound is drawn as a wide ribbon, but its cells have ONE pan (a pad with a voice left and one right: 0).
//                 Drawn around its left end, it has to be there. So a sound's power lies evenly over the ribbon that is
//                 drawn of it, its pan ± its width, and what the shape covers of the ribbon counts. For a narrow one (a
//                 panned mono track) that is the cells' own pan.
//   shares        power, summed over the cells: percent of all sources together. NOT tilted as the picture is: what counts is
//                 how much less there is when a track is turned down.
//
// UI thread. Costs (16 sources): tests/views/test_visualizer_highlight.cpp "highlight costs".

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "pq/dsp/print_store.h"
#include "pq/views/visualizer_port.h"
#include "print_compose.h"

namespace pq::views::visualizer {

struct HighlightPoint {
  double x = 0.0, row = 0.0;
  friend bool operator==(const HighlightPoint&, const HighlightPoint&) = default;
};

class HighlightShape {
public:
  struct Bounds {
    double x0 = 0.0, x1 = 0.0, row0 = 0.0, row1 = 0.0;
    friend bool operator==(const Bounds&, const Bounds&) = default;
  };
  static constexpr size_t kMaxPoints = 512;  // of a loop: longer ones get coarser
  static constexpr double kStepPx = 3.0;     // device px between its points, at least

  void clear();
  void box(HighlightPoint a, HighlightPoint b);
  void begin(HighlightPoint p);  // a loop
  // Its line goes on to p. `perX`, `perRow`: device px. True: only the line's end changed (else every point may have).
  bool extend(HighlightPoint p, double perX, double perRow);
  void moveBy(double dx, double drow);

  bool empty() const noexcept { return points_.size() < 3; }
  bool isBox() const noexcept { return box_; }
  // The outline, closed from the last to the first; the last is where the pointer is.
  std::span<const HighlightPoint> points() const noexcept { return points_; }
  const Bounds& bounds() const noexcept { return bounds_; }
  bool contains(HighlightPoint p) const noexcept;
  double area() const;  // of what is inside, in x × rows: an eight has both of its halves
  friend bool operator==(const HighlightShape& a, const HighlightShape& b) noexcept { return a.box_ == b.box_ && a.points_ == b.points_; }

  enum class Cut : uint8_t { X, Rows };
  struct Stretch {
    int64_t strip = 0;
    double a = 0.0, b = 0.0;    // the strip, as far as the shape reaches
    double lo = 0.0, hi = 0.0;  // a stretch of its middle line that is inside
  };
  // The shape in strips of width `h` (strip k: [from + k·h, from + (k + 1)·h)), of which those that touch [lo, hi): what
  // is inside along the middle of each. Ordered; no two overlap. Replaces `out`.
  void cut(Cut along, double from, double h, double lo, double hi, std::vector<Stretch>& out) const;

private:
  void measure() noexcept;
  std::vector<HighlightPoint> points_;
  Bounds bounds_;
  double step_ = kStepPx;
  bool box_ = false;
  struct Crossing {
    double at;
    int32_t way;
  };
  mutable std::vector<uint32_t> first_;
  mutable std::vector<Crossing> crossings_;
};

// ---- the spectrogram -------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kStrips = 96;
// The shape as regions that do not overlap. Replaces `out`; `scratch` keeps its memory.
void regions(const HighlightShape& shape, std::vector<dsp::PrintStore::Region>& out, std::vector<HighlightShape::Stretch>& scratch);

// ---- the stereo image ------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kPanPoints = kRows / 2 + 1;  // StereoPane::kPoints: point i is the rows 2i − 1 and 2i
inline constexpr uint32_t kPanPad = (kPanPoints + 7) & ~7u;

// One source over one stretch of time as the stereo image shows it.
struct PanSlice {
  alignas(32) std::array<float, kPanPad> power{};  // of the point's own rows (0 past the last point)
  alignas(32) std::array<float, kPanPad> pos{}, width{};  // the ribbon: −1 … +1, half its width in positions
  bool sounds = false;
};

// The shape as the pans it covers at each point.
class PanMask {
public:
  void set(const HighlightShape& shape);
  double power(const PanSlice& s) const noexcept;  // what of it lies in the shape

private:
  // One stretch per point; a shape with several at one height has more layers.
  struct Layer {
    alignas(32) std::array<float, kPanPad> lo{}, hi{}, part{};  // part: of the point's rows, 0 … 1
    uint32_t first = kPanPad, last = 0;                         // points it has anything at (multiples of 8)
  };
  std::vector<Layer> layers_;
  size_t used_ = 0;
  std::vector<HighlightShape::Stretch> scratch_;
};

// ---- the shares ------------------------------------------------------------------------------------------------------------

struct SourceShare {
  uint32_t source = 0;     // its place in what was measured
  double power = 0.0;      // its power in the highlight, the mean over the highlight's time
  float share = 0.0f;      // of all of them, 0 … 1
  float missing = 0.0f;    // the part of the time nothing is known of it: it was never printed there …
  float gaveUp = 0.0f;     // … or (this much of the time) it was, and the store gave it up for its memory
  float outdated = 0.0f;   // … printed in before its track's last edit
};
struct HighlightShares {
  std::vector<SourceShare> rows;  // the loudest first
  double power = 0.0;             // of all together
  float missing = 0.0f;           // the part of the time nothing is known of any of them (the least of theirs) …
  float gaveUp = 0.0f;            // … that one's
  void finish();                  // rows' power → the rest, and their order
};
// What of the grid columns [c0, c1) is not known of a source, and what is older than `revision` (but for what is `still` right).
void coverage(const dsp::PrintStore::View& view, uint32_t source, uint32_t revision, int64_t c0, int64_t c1, SourceShare& out, const StillRights* still = nullptr);

// Whole numbers that sum to 100 (largest remainders), for parts that sum to 1 (or are all 0). What is under a half stays 0.
void percents(std::span<const float> parts, std::span<int> out);

// ---- the last second of the song ---------------------------------------------------------------------------------------------

// Which stretches of the song were played lately, by looking at the playhead now and then: a loop that wraps and jumps
// leave out what was skipped. `stamp`: the store's at that moment: a column that was printed since has a newer one, and
// what has an older one was not played now (a track silenced by a solo keeps its print of before).
class PlayedLately {
public:
  struct Loop {
    double start = 0.0, end = 0.0;  // ticks; start ≥ end: none
  };
  void push(double now, double tick, double ticksPerSecond, Loop loop, uint32_t stamp) noexcept;
  void clear() noexcept { count_ = 0, last_ = -1.0; }
  // The stretches played in the seconds [from, to) of push's clock: f(tick0, tick1, stamp), the oldest first.
  template <class F>
  void spans(double from, double to, F&& f) const {
    for (uint32_t i = 0; i < count_; ++i) {
      const Step& s = steps_[(next_ + kSteps - count_ + i) % kSteps];
      const double a = std::max(from, s.t0), b = std::min(to, s.t1);
      if (!(b > a)) continue;
      const double per = (s.b - s.a) / (s.t1 - s.t0);
      f(s.a + (a - s.t0) * per, s.a + (b - s.t0) * per, s.stamp);
    }
  }

private:
  static constexpr uint32_t kSteps = 512;
  struct Step {
    double t0 = 0.0, t1 = 0.0, a = 0.0, b = 0.0;
    uint32_t stamp = 0;
  };
  void add(const Step& s) noexcept {
    steps_[next_] = s;
    next_ = (next_ + 1) % kSteps;
    count_ = std::min(count_ + 1, kSteps);
  }
  std::array<Step, kSteps> steps_{};
  uint32_t next_ = 0, count_ = 0;
  double last_ = -1.0, tick_ = 0.0;
  uint32_t stamp_ = 0;
};

}  // namespace pq::views::visualizer
