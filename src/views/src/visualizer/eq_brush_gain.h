#pragma once

// VS.5: what the EQ brush shows before it is in the document, as the picture's gain (row_gain.h; PlotTool::preview):
//   BrushGain   the paint of the strokes that are not in it yet: the one going on, and those whose bands are being looked for
//   GainInstead what the EQ will be, over what it is (a stroke that is being moved: gone here, there again)
//   ErasedGain  VS.41: what an eraser that is not in the document yet leaves of the strokes there, over what they are
//
// UI thread. Costs: tests/views/test_eq_brush_tool.cpp "eq brush perf".

#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "eq_shape.h"
#include "pq/document/eq_brush.h"
#include "row_gain.h"

namespace pq::views::visualizer {

// A stroke while it grows. Every BrushGain with it reads the same mask, as far as it is painted now; what makes a later one
// another gain than an earlier one is what was painted between them.
struct GrowingStroke {
  explicit GrowingStroke(const doc::EqBrush& b) : mask(b), measure(b.db) {}
  // What was painted just now, into `painted`: all of it once it gives more than it is measured by. (That goes in steps of a twelfth, about
  // one for each pass: a stroke that is drawn a piece at a time has one measure in all of them.)
  TickSpan step(const doc::BrushMask::Range& now) {
    const double most = std::fabs(mask.most());
    const bool more = erases == 0.0 && most > 1.001 * std::fabs(measure);  // (an eraser is no share of anything)
    if (more) measure = std::copysign(std::exp2(std::ceil(8.0 * std::log2(most)) / 8.0), mask.brush().db);
    painted.push_back(more ? TickSpan{mask.from(), mask.to()} : TickSpan{now.from, now.to});
    return painted.back();
  }
  doc::BrushMask mask;
  std::vector<TickSpan> painted;  // by each step: what is to be drawn again
  double measure;                 // dB: what its tint and its marks are shares of: the most it gives, a little rounded up
  bool dynamic = false;           // VS.11: it will answer to the sound: what it does cannot be shown before it is played
  // VS.41: an eraser (doc::eraserBrush), which takes `share` with each pass.
  void erase(double share) noexcept;
  double erases = 0.0;            // … that; 0: it paints
  std::array<float, 26> leaves{};  // … doc::eraserLeaves of 0, 1, 2 … passes
};

class BrushGain final : public RowGain {
public:
  explicit BrushGain(std::shared_ptr<const GrowingStroke> s) { add(std::move(s)); }
  explicit BrushGain(const std::vector<std::shared_ptr<const GrowingStroke>>& strokes) {
    for (const auto& s : strokes) add(s);
  }
  TickSpan acts() const noexcept override {
    TickSpan out;
    for (const Paint& p : paint_) out = out | p.acts();
    return out;
  }
  TickSpan differs(const RowGain& o) const noexcept override;
  bool pairs(const RowGain& o) const noexcept override;  // any paint: one stroke further on, one stroke fewer
  uint32_t over(double tick0, double tick1, float* out) const noexcept override;

  // A stroke, as far as it was painted when this was made.
  struct Paint {
    std::shared_ptr<const GrowingStroke> stroke;
    size_t steps = 0;
    TickSpan acts() const noexcept { return stroke->mask.empty() ? TickSpan{} : TickSpan{stroke->mask.from(), stroke->mask.to()}; }
  };
  const std::vector<Paint>& strokes() const noexcept { return paint_; }  // (their marks, eq_marks.h)

private:
  void add(std::shared_ptr<const GrowingStroke> s) {
    const size_t steps = s->painted.size();
    paint_.push_back({std::move(s), steps});
  }
  std::vector<Paint> paint_;
};

class GainInstead final : public RowGain {
public:
  // Null: nothing is done.
  GainInstead(RowGainPtr will, RowGainPtr is) : will_(std::move(will)), is_(std::move(is)) {}
  TickSpan acts() const noexcept override { return visualizer::differs(will_.get(), is_.get()); }
  TickSpan differs(const RowGain& o) const noexcept override;
  bool pairs(const RowGain& o) const noexcept override;  // over the same EQ
  uint32_t over(double tick0, double tick1, float* out) const noexcept override;
  const RowGainPtr& will() const noexcept { return will_; }
  const RowGainPtr& is() const noexcept { return is_; }

private:
  RowGainPtr will_, is_;
};

// VS.41: what an eraser leaves of the strokes at a tick of their lanes (pq/document/eq_eraser.h).
class ErasedAt {
public:
  ErasedAt(const GrowingStroke& eraser, double tick) noexcept;
  bool any() const noexcept { return any_; }  // it was there at all
  // It is that one, as far as it is painted now, there. (While `eraser` lives.)
  bool is(const GrowingStroke& eraser, double tick) const noexcept { return eraser_ == &eraser && steps_ == eraser.painted.size() && tick_ == tick; }
  // A band there over the kRows rows (32-byte aligned), dB, as it is and erased.
  void of(const doc::PaintBand& b, double sampleRate, float* is, float* erased) const noexcept;

private:
  const GrowingStroke* eraser_;
  size_t steps_;
  double tick_;
  bool any_ = false;
  alignas(32) std::array<float, kRows> leaves_;
};

class ErasedGain final : public RowGain {
public:
  ErasedGain(std::shared_ptr<const GrowingStroke> eraser, std::shared_ptr<const EqShape> is) : eraser_{std::move(eraser), 0}, is_(std::move(is)) { eraser_.steps = eraser_.stroke->painted.size(); }
  TickSpan acts() const noexcept override { return eraser_.acts(); }
  TickSpan differs(const RowGain& o) const noexcept override;
  bool pairs(const RowGain& o) const noexcept override { return dynamic_cast<const ErasedGain*>(&o) != nullptr; }
  uint32_t over(double tick0, double tick1, float* out) const noexcept override;  // (of the static ones: what a dynamic one does is not known)
  const BrushGain::Paint& eraser() const noexcept { return eraser_; }
  const std::shared_ptr<const EqShape>& is() const noexcept { return is_; }

private:
  BrushGain::Paint eraser_;
  std::shared_ptr<const EqShape> is_;
};

}  // namespace pq::views::visualizer
