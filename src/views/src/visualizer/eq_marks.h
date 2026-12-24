#pragma once

// VS.13: the marks the paint EQs leave in the Visualizer's picture: where a line or a stroke acts, by frequency, width and time.
//
//        ┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄   a line: over the whole song
//        ░░░░░░░░░░░░░░░░░░░░░░   its outline: where half of its dB are left
//        ┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄       ╭─────╮
//                                    │░░▒░░│   a stroke: from its first tick to its last
//                                    ╰─────╯
//
//   looks      (VS.17, MarkLook)
//              Cloud      As much of it as there is of its dB at a place, by how many they are: no edge, no step. What lies over each other
//                         adds up as its dB do. A line has half: it runs through all of the song.
//              Outline    An even tint with a line around it, where half of its dB are left.
//              Contours   Lines of equal gain. Flat only: the steep land would tear them, it has the cloud.
//              Off        The sound alone: not one texel is another one.
//   where      The tints are blended into the picture's own columns (PrintPicture), after everything else about them: the flat view and
//              the turned one, whose land wears the picture, show the very same, and only columns whose marks changed are made again.
//              Whose the sound is stays what is looked at: a cut makes it darker, a boost brighter, with a hint of the mark's colour; the
//              colour itself is seen where there is no sound. The lines
//              (eq_outline.h) are drawn over it by PrintPane; on the land by the terrain (land()).
//   Flat       Strokes are more than that there, blue and amber: a layer over the picture (PrintPicture::drawStrokes) that is gone a few
//              degrees out of Flat, so that the land needs no other picture. An EQ line, which runs through all of the song, is not in it.
//   which      Cut blue, boost amber, as the tools have them; the deeper, the stronger. What answers to the sound (VS.11) is hollow with
//              a broken outline, a striped cloud, and filled from its middle as far as it worked at that moment, once that is known
//              (BandMotion).
//   held       Of Cloud and Contours the stroke that is pointed at or selected has its outline too, in white (outlineOf, PlotTool::held).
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
#include <optional>
#include <span>
#include <vector>

#include "band_motion.h"
#include "eq_brush_gain.h"
#include "eq_outline.h"
#include "lane_time.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/ids.h"
#include "pq/ui/color.h"
#include "pq/views/view_context.h"
#include "print_compose.h"
#include "row_gain.h"

namespace pq::views::visualizer {

// What both views draw of them: the colours; an outline, logical px.
inline constexpr ui::Rgba kMarkCut = ui::rgba(120, 175, 255), kMarkBoost = ui::rgba(255, 190, 90);
inline constexpr uint8_t kMarkInk = 165;
inline constexpr float kMarkWidth = 1.25f, kMarkDash = 6.0f, kMarkGap = 4.0f;
inline constexpr float kMarkOnLand = 2.0f;  // … how wide on the land: most of it is steep

// How much of a cloud there is at a place (0 … 1) where `share` of the `db` (> 0) of its strongest one are.
float cloudOf(double share, double db) noexcept;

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
    MarkLook look = MarkLook::Off;  // of what is in the document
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

  // The marks in a column of the picture that spans [tick0, tick1), on its kRows texels (premultiplied, print_compose.h). `laid`: strokes
  // are there; then `layer`, as many texels, is what Flat lays over them, for the strokes to be blue and amber (else it is not touched).
  // Returns what it took, in composeColumn's cells.
  uint32_t over(double tick0, double tick1, uint32_t* texels, uint32_t* layer, bool& laid);

  // What the land of the turned view has of them beside the picture it wears, in even parts of the rows, over a slice: below 0 it is of a cut.
  struct OnLand {
    std::span<float> coat;      // Outline: how much of their colour, the most there is in the part, 0 … 1 (the root of the share of its dB: seen from the
                                // side, the slopes of a mark count too)
    std::span<float> field;     // ui::TerrainPicture::Field. Outline: the share of its dB, of the strongest one: the line is where it passes a half. Cloud:
                                // how much more of the colour the land takes than the picture has: a small one is lost among the peaks else
    std::span<uint8_t> broken;  // … of a dynamic one
  };
  void land(double tick0, double tick1, const OnLand& out);

  // The outlines, as far as they lie between two ticks. Each is found once, when it is first asked for.
  struct Outline {
    std::span<const OutlinePoint> points;
    ui::Rgba colour = 0;
    bool dynamic = false;  // a broken line
    float width = kMarkWidth;
  };
  void outlines(double tick0, double tick1, const std::function<void(const Outline&)>& f);
  // The one of the stroke that has this band and begins at that tick of its lanes, whatever the look; white.
  void outlineOf(doc::DeviceId band, double from, double tick0, double tick1, const std::function<void(const Outline&)>& f);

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
    std::shared_ptr<const GrowingStroke> erased;   // VS.41: … or an eraser that is over them, and not in the document yet
    size_t steps = 0;                     // of either
    LaneTime time;
    TickSpan span;                        // of the lanes, as every tick here
    float db = 0.0f;                      // the most it does
    uint32_t source = BandMotion::kMaster;
    bool still = false, dynamic = false;
    // Over the rows, 0 … 1 of `db`: at the tick `edge` (a still one: at any).
    AlignedBuffer<float> rows;
    double edge = -1.0;
    size_t edgeSteps = 0;                 // … with so much painted, as far as `most` of read()
    float edgeMost = 0.0f;
    AlignedBuffer<float> looks;           // VS.41: one that is being erased, at erasedGrid()'s last two ticks: twice kRows, not held to the most there is
    std::array<double, 2> looksAt{-1.0, -1.0};
    size_t looksSteps = 0;
    std::vector<OutlinePath> outline;     // … of one that is not still
    bool traced = false;
  };
  // Contours: strokes that meet along the song make one landscape (each dynamic one its own; the EQ lines are not in it).
  struct Hills {
    TickSpan span;                 // in the picture
    std::vector<uint32_t> of;      // groups_
    std::vector<Contour> lines;
    bool dynamic = false, traced = false;
  };
  static bool same(const Group& a, const Group& b) noexcept;
  static bool sameBands(const Group& a, const Group& b) noexcept;  // … but for what an eraser did to them
  static TickSpan heard(const Group& g, const TickSpan& s) noexcept;  // … in the picture
  void add(const RowGainPtr& gain, const Layer& of, const What& what, const ErasedGain* erased, std::vector<Group>& out) const;
  uint32_t read(const Group& g, double tick, float* rows, float most = 1.0f) const;  // cells
  const ErasedAt& erasedAt(const GrowingStroke& eraser, double tick, uint32_t& cells) const;
  // One that is being erased, in a column: `share` of the way from the rows `a` to the rows `b`, not held to the most there is. False: read() it.
  struct Between {
    const float *a = nullptr, *b = nullptr;
    float share = 0.0f;
  };
  bool between(Group& g, double from, double to, Between& out, uint32_t& cells) const;
  static bool reached(const Group& g, const std::vector<ErasedAt>& looks) noexcept;  // … was it, there, so far in that its outline is another
  uint32_t edgeAt(Group& g, double tick, float most) const;  // cells
  void leaveEdge(Group& g, double tick, float most, const float* rows) const;
  static size_t paintedOf(const Group& g) noexcept;
  uint32_t readStill();                                     // still_ …
  MarkLook lookOf(const Group& g) const noexcept { return what_.look == MarkLook::Off && g.growing != nullptr ? MarkLook::Cloud : what_.look; }
  uint32_t cloud(double tick0, double tick1, uint32_t* texels, uint32_t* layer, bool& laid);
  std::vector<double> looks(const Group& g, double& from, double& to) const;
  void trace(Group& g) const;
  void outline(Group& g, double tick0, double tick1, ui::Rgba colour, const std::function<void(const Outline&)>& f);
  void gather(const std::vector<int>& was);  // hills_
  void trace(Hills& h);
  void contours(double tick0, double tick1, const std::function<void(const Outline&)>& f);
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
  AlignedBuffer<float> stillDb_, stillShare_;  // the dB of them all, and the most any of them has of its own
  std::vector<Hills> hills_;
  AlignedBuffer<float> sheet_;   // a column of the same; and rows at its end and in its middle
  std::vector<float> across_;
  // VS.41: what an eraser leaves is the same for every stroke at a tick, and a column begins where the one before it ends: the last two of them.
  mutable std::array<std::optional<ErasedAt>, 2> erasedAt_;
  mutable size_t erasedLast_ = 0;
  OutlinePath cut_;
};

}  // namespace pq::views::visualizer
