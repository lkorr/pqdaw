#include "eq_brush_gain.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "pq/core/fast_math.h"
#include "pq/document/eq_eraser.h"

namespace pq::views::visualizer {

namespace {

constexpr uint32_t kColumnCells = 40;  // a moment of the mask over all rows, in composeColumn's cells
constexpr uint32_t kErasedCells = 160;  // … of a band that is erased

}  // namespace

TickSpan BrushGain::differs(const RowGain& other) const noexcept {
  const auto* o = dynamic_cast<const BrushGain*>(&other);
  if (o == nullptr) return RowGain::differs(other);
  TickSpan out;
  const auto in = [](const std::vector<Paint>& all, const Paint& p) {
    return std::find_if(all.begin(), all.end(), [&](const Paint& q) { return q.stroke == p.stroke; });
  };
  for (const Paint& p : paint_) {
    const auto q = in(o->paint_, p);
    if (q == o->paint_.end()) out = out | p.acts();
    else
      for (size_t i = std::min(p.steps, q->steps); i < std::max(p.steps, q->steps); ++i) out = out | p.stroke->painted[i];
  }
  for (const Paint& q : o->paint_)
    if (in(paint_, q) == paint_.end()) out = out | q.acts();
  return out;
}

bool BrushGain::pairs(const RowGain& other) const noexcept { return dynamic_cast<const BrushGain*>(&other) != nullptr; }

uint32_t BrushGain::over(double tick0, double tick1, float* out) const noexcept {
  if (!acts().overlaps(tick0, tick1)) {
    std::fill_n(out, kRows, 1.0f);
    return 2;
  }
  // The moments as in EqShape::over, but not more than the masks have.
  const double width = tick1 - tick0;
  double step = width;
  uint32_t strokes = 0;
  for (const Paint& p : paint_)
    if (p.acts().overlaps(tick0, tick1)) step = std::min(step, p.stroke->mask.step()), ++strokes;
  if (strokes == 0) {  // (between two of them: acts() is from the first one to the last)
    std::fill_n(out, kRows, 1.0f);
    return 2;
  }
  const auto n = static_cast<uint32_t>(std::clamp(std::ceil(width / std::max(step, static_cast<double>(dsp::PrintStore::kColumnTicks))), 1.0, 8.0));
  alignas(32) std::array<float, kRows> db, more;
  const __m256 toExp = _mm256_set1_ps(0.332192809f), per = _mm256_set1_ps(1.0f / static_cast<float>(n));  // log2(10) / 10
  for (uint32_t i = 0; i < n; ++i) {
    bool any = false;
    for (const Paint& p : paint_) {
      if (!p.acts().overlaps(tick0, tick1)) continue;
      p.stroke->mask.column(tick0 + (i + 0.5) * width / n, any ? more : db);
      if (std::exchange(any, true))
        for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(db.data() + r, _mm256_add_ps(_mm256_load_ps(db.data() + r), _mm256_load_ps(more.data() + r)));
    }
    for (uint32_t r = 0; r < kRows; r += 8) {
      const __m256 p = _mm256_mul_ps(per, fastExp2(_mm256_mul_ps(toExp, _mm256_load_ps(db.data() + r))));
      _mm256_store_ps(out + r, i == 0 ? p : _mm256_add_ps(p, _mm256_load_ps(out + r)));
    }
  }
  return n * strokes * kColumnCells;
}

TickSpan GainInstead::differs(const RowGain& other) const noexcept {
  const auto* o = dynamic_cast<const GainInstead*>(&other);
  if (o == nullptr || o->is_ != is_) return RowGain::differs(other);
  return visualizer::differs(will_.get(), o->will_.get());
}

bool GainInstead::pairs(const RowGain& other) const noexcept {
  const auto* o = dynamic_cast<const GainInstead*>(&other);
  return o != nullptr && o->is_ == is_;
}

uint32_t GainInstead::over(double tick0, double tick1, float* out) const noexcept {
  uint32_t cells = 2;
  if (will_ != nullptr) cells += will_->over(tick0, tick1, out);
  else std::fill_n(out, kRows, 1.0f);
  if (is_ == nullptr) return cells;
  alignas(32) std::array<float, kRows> now;
  cells += is_->over(tick0, tick1, now.data());
  const __m256 least = _mm256_set1_ps(1e-12f);  // (a notch: nothing is left of it either way)
  for (uint32_t r = 0; r < kRows; r += 8)
    _mm256_store_ps(out + r, _mm256_div_ps(_mm256_load_ps(out + r), _mm256_max_ps(least, _mm256_load_ps(now.data() + r))));
  return cells;
}

// ---- the eraser ---------------------------------------------------------------------------------------------------------------

void GrowingStroke::erase(double share) noexcept {
  erases = share;
  for (size_t p = 0; p < leaves.size(); ++p) leaves[p] = static_cast<float>(doc::eraserLeaves(static_cast<double>(p), share));
}

ErasedAt::ErasedAt(const GrowingStroke& eraser, double tick) noexcept : eraser_(&eraser), steps_(eraser.painted.size()), tick_(tick) {
  leaves_.fill(1.0f);
  const doc::BrushMask& mask = eraser.mask;
  if (mask.empty() || tick < mask.from() || tick > mask.to()) return;
  mask.column(tick, leaves_);  // (passes)
  // doc::eraserLeaves, looked up: it is straight between whole passes.
  const auto& whole = eraser.leaves;
  for (float& v : leaves_) {
    const float p = std::clamp(v, 0.0f, static_cast<float>(whole.size() - 2));
    if (p < 1e-3f) {
      v = 1.0f;
      continue;
    }
    const auto i = static_cast<size_t>(p);
    v = whole[i] + (whole[i + 1] - whole[i]) * (p - static_cast<float>(i));
    any_ = true;
  }
}

void ErasedAt::of(const doc::PaintBand& b, double sampleRate, float* is, float* erased) const noexcept {
  std::fill_n(is, kRows, 1.0f);
  timesBand(b, tick_, sampleRate, is);
  const __m256 toDb = _mm256_set1_ps(3.01029996f), least = _mm256_set1_ps(1e-12f);
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 db = _mm256_mul_ps(toDb, fastLog2(_mm256_max_ps(least, _mm256_load_ps(is + r))));
    _mm256_store_ps(is + r, db), _mm256_store_ps(erased + r, db);
  }
  (void)doc::eraseBell({erased, kRows}, leaves_);
}

TickSpan ErasedGain::differs(const RowGain& other) const noexcept {
  const auto* o = dynamic_cast<const ErasedGain*>(&other);
  if (o == nullptr || o->is_ != is_ || o->eraser_.stroke != eraser_.stroke) return RowGain::differs(other);
  TickSpan out;
  for (size_t i = std::min(eraser_.steps, o->eraser_.steps); i < std::max(eraser_.steps, o->eraser_.steps); ++i) out = out | eraser_.stroke->painted[i];
  return out;
}

uint32_t ErasedGain::over(double tick0, double tick1, float* out) const noexcept {
  std::fill_n(out, kRows, 1.0f);
  if (is_ == nullptr || !is_->eq().active || !acts().overlaps(tick0, tick1)) return 2;
  const double width = tick1 - tick0;
  const auto n = static_cast<uint32_t>(std::clamp(std::ceil(width / std::max(eraser_.stroke->mask.step(), static_cast<double>(dsp::PrintStore::kColumnTicks))), 1.0, 8.0));
  const __m256 toExp = _mm256_set1_ps(0.332192809f), per = _mm256_set1_ps(1.0f / static_cast<float>(n)), one = _mm256_set1_ps(1.0f);
  alignas(32) std::array<float, kRows> db, was, left;
  uint32_t cells = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const double tick = tick0 + (i + 0.5) * width / n;
    const ErasedAt at(*eraser_.stroke, tick);
    cells += kColumnCells;
    if (!at.any()) continue;  // (1 of the n is 1 already)
    db.fill(0.0f);
    for (const doc::PaintBand& b : is_->eq().bands) {
      if (!b.strokes || !b.active || b.dynamic || !doc::bandTypeHasGain(b.type) || !(std::fabs(b.gain.at(tick)) > doc::kBrushZeroDb)) continue;
      at.of(b, is_->sampleRate(), was.data(), left.data());
      cells += kErasedCells;
      for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(db.data() + r, _mm256_add_ps(_mm256_load_ps(db.data() + r), _mm256_sub_ps(_mm256_load_ps(left.data() + r), _mm256_load_ps(was.data() + r))));
    }
    for (uint32_t r = 0; r < kRows; r += 8)
      _mm256_store_ps(out + r, _mm256_fmadd_ps(per, _mm256_sub_ps(fastExp2(_mm256_mul_ps(toExp, _mm256_load_ps(db.data() + r))), one), _mm256_load_ps(out + r)));
  }
  return cells;
}

}  // namespace pq::views::visualizer
