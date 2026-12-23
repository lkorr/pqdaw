#pragma once

// VS.13: the marks the paint EQs leave in the Visualizer's picture: where a line or a stroke acts, by frequency, width and time.
//
//        ┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄   a line: over the whole song
//        ░░░░░░░░░░░░░░░░░░░░░░   its outline: where half of its dB are left
//        ┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄       ╭─────╮
//                                    │░░▒░░│   a stroke: from its first tick to its last
//                                    ╰─────╯
//
//   tint       Blended into the picture's own columns (PrintPicture), after everything else about them: the flat view and the
//              turned one, whose land wears the picture, show the very same, and only columns whose marks changed are made again.
//              The weaker, the brighter the sound under it: that stays what is looked at. Off: not one texel is another one.
//   outline    A thin line (eq_outline.h) that both views draw over the picture: PrintPane flat, TurnView laid over its land.
//   which     Cut blue, boost amber, as the tools have them; the deeper, the stronger. What answers to the sound (VS.11) is hollow
//              with a broken outline, and filled from its middle as far as it worked at that moment, to its outline when it did all it
//              can, once that is known (BandMotion).
//   whose     Strokes of every EQ in the picture: there are none but those that were painted. Lines of one EQ only, the one that is
//              named beside the tools: other EQs' bands are nobody's marks.
//   when       Behind a Track Delay a mark is where what it acts on is heard, as the sound in the picture (VS.15, lane_time.h). Every
//              tick from outside is the picture's; inside, all that is made of a gain is in the ticks of its lanes.
//
// UI thread. Costs: tests/views/test_visualizer_land.cpp "visualizer marks costs (perf)".

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "band_motion.h"
#include "eq_outline.h"
#include "lane_time.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/ids.h"
#include "pq/ui/color.h"
#include "print_compose.h"
#include "row_gain.h"

namespace pq::views::visualizer {

// What both views draw of them: the colours; an outline, logical px.
inline constexpr ui::Rgba kMarkCut = ui::rgba(120, 175, 255), kMarkBoost = ui::rgba(255, 190, 90);
inline constexpr float kMarkWidth = 1.25f, kMarkDash = 6.0f, kMarkGap = 4.0f;

class EqShape;
struct GrowingStroke;

class EqMarks {
public:
  // A gain in the picture, in the ticks of its lanes (not a gainHeard()); whose it is: the number BandMotion knows its dynamic bands
  // by; and where its lanes are in the picture.
  struct Layer {
    RowGainPtr gain;
    uint32_t source = BandMotion::kMaster;
    LaneTime time;
    friend bool operator==(const Layer&, const Layer&) = default;
  };
  struct What {
    bool there = false;    // what is in the document
    bool growing = false;  // strokes that are only being painted, or found bands for
    doc::DeviceId lines;   // the EQ whose lines are marked; invalid: none
    friend bool operator==(const What&, const What&) = default;
  };
  // Where the marks are not what they were.
  TickSpan set(std::vector<Layer> layers, const What& what);
  bool any() const noexcept { return !groups_.empty(); }
  // What is asked how much the dynamic ones did (null: nobody). They are asked about again.
  void setMotion(const BandMotion* m) noexcept { motion_ = m; }
  bool answers() const noexcept { return motion_ != nullptr && dynamic_; }
  // What the dynamic ones did over the ticks [tick0, tick1), as a number: the same for what looks the same.
  uint32_t did(double tick0, double tick1) const;

  // The tints in a column of the picture that spans [tick0, tick1), over its kRows texels (premultiplied, print_compose.h).
  // Returns what it took, in composeColumn's cells.
  uint32_t over(double tick0, double tick1, uint32_t* texels);

  // The same for the land of the turned view, which is coated with it: over a slice, the most there is in each of `cells` even parts
  // of the rows, 0 … 1 (the root of the share of its dB: seen from the side, the slopes of a mark count too); below 0 it is a cut.
  void coat(double tick0, double tick1, std::span<float> cells);

  // The outlines, as far as they lie between two ticks. Each is found once, when it is first asked for.
  struct Outline {
    std::span<const OutlinePoint> points;
    ui::Rgba colour = 0;
    bool dynamic = false;  // a broken line
  };
  void outlines(double tick0, double tick1, const std::function<void(const Outline&)>& f);

  // Tests: how much of the mark there is at a place, 0 … 1 of the most it does (0.5: its outline); the strongest one's.
  float at(double tick, uint32_t row);
  size_t size() const noexcept { return groups_.size(); }

private:
  // One line or one stroke.
  struct Group {
    std::shared_ptr<const RowGain> keep;  // holds eq
    const EqShape* eq = nullptr;
    std::vector<uint32_t> bands;          // in eq's
    std::vector<float> most;              // the most each of them does, dB
    std::shared_ptr<const GrowingStroke> growing;  // instead
    size_t steps = 0;
    LaneTime time;
    TickSpan span;                        // of the lanes, as every tick here
    float db = 0.0f;                      // the most it does
    uint32_t source = BandMotion::kMaster;
    bool still = false, dynamic = false;
    // Over the rows, 0 … 1 of `db`: at the tick `edge` (a still one: at any).
    AlignedBuffer<float> rows;
    double edge = -1.0;
    std::vector<OutlinePath> outline;     // … of one that is not still
    bool traced = false;
  };
  static bool same(const Group& a, const Group& b) noexcept;
  static TickSpan heard(const Group& g, const TickSpan& s) noexcept;  // … in the picture
  void add(const RowGainPtr& gain, const Layer& of, const What& what, std::vector<Group>& out) const;
  uint32_t read(const Group& g, double tick, float* rows) const;  // cells
  void trace(Group& g) const;
  float worked(const Group& g, double tick0, double tick1) const;
  template <class F>
  void moves(uint32_t source, double tick0, double tick1, F&& f) const;

  std::vector<Layer> layers_;
  What what_;
  std::vector<Group> groups_;
  const BandMotion* motion_ = nullptr;
  bool dynamic_ = false;
  // The still ones that are not dynamic, all together: the same in every column.
  AlignedBuffer<float> still_;   // signed (below 0: a cut), how much of its colour
  bool stillRead_ = false, stillAny_ = false;
  AlignedBuffer<float> sheet_;   // a column of the same; and rows at its end and in its middle
  std::vector<float> across_;
  OutlinePath cut_;
};

}  // namespace pq::views::visualizer
