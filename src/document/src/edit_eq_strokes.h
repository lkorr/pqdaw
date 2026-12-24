#pragma once

// VS.5, VS.42: the strokes in the lanes of an EQ's bands, for the builders that write them (edit_eq_brush.cpp: the bells of the brush, and moving,
// changing and removing of all kinds; edit_eq_path.cpp: the drawn filters). Private to pq_doc.

#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "edit_paths.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"

namespace pq::doc::strokes {

constexpr double kZeroPos = kBrushZeroDb / 48.0;  // from the middle of the gain's position
inline double away(float position) noexcept { return static_cast<double>(position) - 0.5; }
inline bool isZero(double a) noexcept { return std::fabs(a) <= kZeroPos; }

// The control of a band that says when it does something, and where that one is while it does nothing (its position): the Gain at 0 dB; of a
// kind without one the Frequency where the filter is open (bandTypeOpenAt). None: a kind that is never at rest.
struct Acting {
  const PaintParam* param = nullptr;
  float rest = kStrokeRest;
  bool gain = true;
};
std::optional<Acting> actingOf(const PaintBand& b) noexcept;
bool rests(const PaintBand& b) noexcept;  // its knob is there: where it has no stroke it does nothing

// A stretch of one band between two moments where it rests.
struct Stretch {
  Ticks from = 0, to = 0;
  bool endless = false;
  Ticks loudest = 0;  // where it does the most
  double peak = 0.0;  // signed, position from the rest (a filter without a gain: below 0)
};
std::vector<Stretch> stretches(const PaintBand& band);

const PaintBand* bandOf(const PaintEq& eq, DeviceId id) noexcept;

// A band of the brush's that rests from `from` to `to`.
struct Free {
  const PaintBand* band;
  Ticks before = 0;            // where the stroke before that ends
  std::optional<Ticks> after;  // where the next one begins
};
std::vector<Free> freeBands(const PaintEq& eq, Ticks from, Ticks to, std::span<const PaintedStroke> gone = {});

// What a stroke needs of a band (edit_eq_brush.cpp says why).
struct Need {
  bool dynamic = false;
  uint32_t type = 4;               // a bell
  const PaintBand* own = nullptr;  // of one that is moved: the band it is in
  uint32_t stages = 1;             // of one that is not
};
bool suits(const PaintBand& b, const Need& need) noexcept;
// `open`: the bands that are free there.
std::string noRoom(std::span<const Free> open, const Need& need);

}  // namespace pq::doc::strokes

namespace pq::doc::ops::detail {

// Those of its bands that hold no stroke any more are removed, unless the user made something else of one: its knob does something
// where there is no lane, a cable or other automation moves it.
Status sweepStrokes(Steps& k, IdSource& ids, const PaintTarget& target, std::span<const PaintedStroke::Part> parts);
// Which strokes of its bands are as painted now: those that were, and what this edit wrote if that is (`painted`: it is a stroke of
// the brush, or changes one that was as painted). `p`: before it.
Status markStrokes(Steps& k, const Project& p, const PaintTarget& target, bool painted);

}  // namespace pq::doc::ops::detail
