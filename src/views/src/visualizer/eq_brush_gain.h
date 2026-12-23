#pragma once

// VS.5: what the EQ brush shows before it is in the document, as the picture's gain (row_gain.h; PlotTool::preview):
//   BrushGain   the paint of the strokes that are not in it yet: the one going on, and those whose bands are being looked for
//   GainInstead what the EQ will be, over what it is (a stroke that is being moved: gone here, there again)
//
// UI thread. Costs: tests/views/test_eq_brush_tool.cpp "eq brush perf".

#include <memory>
#include <utility>
#include <vector>

#include "pq/document/eq_brush.h"
#include "row_gain.h"

namespace pq::views::visualizer {

// A stroke while it grows. Every BrushGain with it reads the same mask, as far as it is painted now; what makes a later one
// another gain than an earlier one is what was painted between them.
struct GrowingStroke {
  explicit GrowingStroke(const doc::EqBrush& b) : mask(b) {}
  doc::BrushMask mask;
  std::vector<TickSpan> painted;  // by each step
  bool dynamic = false;           // VS.11: it will answer to the sound: what it does cannot be shown before it is played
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

}  // namespace pq::views::visualizer
