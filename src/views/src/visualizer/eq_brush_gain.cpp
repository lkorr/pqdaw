#include "eq_brush_gain.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <utility>

#include "pq/core/fast_math.h"
#include "pq/document/eq_eraser.h"
#include "pq/dsp/svf_design.h"

namespace pq::views::visualizer {

namespace {
// 10^(dB / 10), within what a factor may be (row_gain.h).
__forceinline __m256 factorOf(__m256 db) noexcept {
  const __m256 most = _mm256_set1_ps(kMostFactorDb), least = _mm256_set1_ps(-kMostFactorDb);
  return fastExp2(_mm256_mul_ps(_mm256_set1_ps(0.332192809f), _mm256_min_ps(most, _mm256_max_ps(least, db))));  // log2(10) / 10
}

constexpr uint32_t kColumnCells = 40;  // a moment of the mask over all rows, in composeColumn's cells
constexpr uint32_t kErasedCells = 90;   // … of a band that is erased
constexpr uint32_t kBetweenCells = 10;  // … between two moments that are known

}  // namespace

void powerOf(const doc::BrushMask& mask, double tick, float* rows) noexcept {
  const double s = mask.empty() ? -2.0 : (tick - mask.sliceTick(0)) / mask.step(), at = std::floor(s);
  if (at < -1.0 || at >= mask.slices()) {
    std::fill_n(rows, kRows, 1.0f);
    return;
  }
  const float* a = at >= 0.0 ? mask.slice(static_cast<int>(at)).data() : nullptr;
  const float* b = at + 1.0 < mask.slices() ? mask.slice(static_cast<int>(at) + 1).data() : nullptr;
  const float per = static_cast<float>(mask.rows() - 1) / static_cast<float>(kRows);
  const __m256 one = _mm256_set1_ps(1.0f), wide = _mm256_set1_ps(per), share = _mm256_set1_ps(static_cast<float>(s - at));
  const __m256i last = _mm256_set1_epi32(mask.rows() - 2);
  __m256 row = _mm256_setr_ps(0.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f, 6.5f, 7.5f);
  for (uint32_t r = 0; r < kRows; r += 8, row = _mm256_add_ps(row, _mm256_set1_ps(8.0f))) {
    const __m256 x = _mm256_mul_ps(row, wide);
    const __m256i i = _mm256_min_epi32(_mm256_cvttps_epi32(x), last);
    const __m256 v = _mm256_sub_ps(x, _mm256_cvtepi32_ps(i));
    const auto of = [&](const float* p) {
      if (p == nullptr) return one;
      const __m256 lo = _mm256_i32gather_ps(p, i, 4);
      return _mm256_fmadd_ps(_mm256_sub_ps(_mm256_i32gather_ps(p + 1, i, 4), lo), v, lo);
    };
    const __m256 pa = of(a);
    _mm256_store_ps(rows + r, _mm256_fmadd_ps(_mm256_sub_ps(of(b), pa), share, pa));
  }
}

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
  const __m256 per = _mm256_set1_ps(1.0f / static_cast<float>(n));
  for (uint32_t i = 0; i < n; ++i) {
    bool any = false;
    for (const Paint& p : paint_) {
      if (!p.acts().overlaps(tick0, tick1)) continue;
      p.stroke->mask.column(tick0 + (i + 0.5) * width / n, any ? more : db);
      if (std::exchange(any, true))
        for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(db.data() + r, _mm256_add_ps(_mm256_load_ps(db.data() + r), _mm256_load_ps(more.data() + r)));
    }
    for (uint32_t r = 0; r < kRows; r += 8) {
      const __m256 p = _mm256_mul_ps(per, factorOf(_mm256_load_ps(db.data() + r)));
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
  // (Going on over what is gone changes nothing: no column is drawn again for it.)
  if (const auto gone = std::find(leaves.begin(), leaves.end(), 0.0f); gone != leaves.end()) mask.limit(static_cast<double>(gone - leaves.begin()));
}

double erasedGrid(const GrowingStroke& eraser, double width) noexcept {
  constexpr auto kColumn = static_cast<double>(dsp::PrintStore::kColumnTicks);
  const double grid = kColumn * std::exp2(std::floor(std::log2(std::min(2.0 * eraser.mask.step(), 4.5 * width) / kColumn)));
  return grid > 1.5 * width ? grid : 0.0;
}

ErasedAt::ErasedAt(const GrowingStroke& eraser, double tick) noexcept : eraser_(&eraser), steps_(eraser.painted.size()), tick_(tick) {
  leaves_.fill(1.0f);
  const doc::BrushMask& mask = eraser.mask;
  if (mask.empty() || tick < mask.from() || tick > mask.to()) return;
  alignas(32) std::array<float, kRows> power;
  powerOf(mask, tick, power.data());  // (a pass is a dB)
  // doc::eraserLeaves, looked up: it is straight between whole passes.
  const __m256 toPasses = _mm256_set1_ps(3.01029996f), one = _mm256_set1_ps(1.0f), none = _mm256_set1_ps(1e-3f), most = _mm256_set1_ps(static_cast<float>(eraser.leaves.size() - 2));
  uint32_t first = kRows, last = 0;
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 passes = _mm256_min_ps(most, _mm256_mul_ps(toPasses, fastLog2(_mm256_max_ps(one, _mm256_load_ps(power.data() + r))))), some = _mm256_cmp_ps(passes, none, _CMP_GE_OQ);
    const auto on = static_cast<uint32_t>(_mm256_movemask_ps(some));
    if (on == 0) continue;
    const __m256i i = _mm256_cvttps_epi32(passes);
    const __m256 whole = _mm256_i32gather_ps(eraser.leaves.data(), i, 4), next = _mm256_i32gather_ps(eraser.leaves.data() + 1, i, 4);
    _mm256_store_ps(leaves_.data() + r, _mm256_blendv_ps(one, _mm256_fmadd_ps(_mm256_sub_ps(next, whole), _mm256_sub_ps(passes, _mm256_cvtepi32_ps(i)), whole), some));
    first = std::min(first, r + static_cast<uint32_t>(std::countr_zero(on))), last = r + 31u - static_cast<uint32_t>(std::countl_zero(on));
    any_ = true;
  }
  if (any_) low_ = static_cast<double>(dsp::sourceRowHz(static_cast<float>(first))), high_ = static_cast<double>(dsp::sourceRowHz(static_cast<float>(last + 1)));
}

bool ErasedAt::touches(const doc::PaintBand& b, double seen) const noexcept {
  if (!any_ || b.type != static_cast<uint32_t>(dsp::SvfMode::Bell)) return any_;
  const double hz = b.frequency.at(tick_), nearest = std::clamp(hz, low_, high_);
  return nearest == hz || std::fabs(doc::bellDb(hz, b.q.at(tick_), b.gain.at(tick_), nearest)) > seen;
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
  const __m256 one = _mm256_set1_ps(1.0f);
  uint32_t cells = 0;
  if (const double grid = erasedGrid(*eraser_.stroke, width); grid > 0.0) {
    const double at = 0.5 * (tick0 + tick1) / grid, first = std::floor(at) * grid;
    const auto known = [&](double tick) { return std::find_if(looks_.begin(), looks_.end(), [&](const Look& l) { return l.tick == tick && l.steps == eraser_.stroke->painted.size(); }); };
    for (const double tick : {first, first + grid})
      if (known(tick) == looks_.end()) cells += look(tick, looks_[looks_[0].tick == (tick == first ? first + grid : first) ? 1 : 0]);
    const Look &a = *known(first), &b = *known(first + grid);
    if (!a.any && !b.any) return cells + 2;
    const __m256 share = _mm256_set1_ps(static_cast<float>(at - std::floor(at)));
    for (uint32_t r = 0; r < kRows; r += 8) {
      const __m256 from = _mm256_load_ps(a.db.data() + r);
      _mm256_store_ps(out + r, factorOf(_mm256_fmadd_ps(_mm256_sub_ps(_mm256_load_ps(b.db.data() + r), from), share, from)));
    }
    return cells + kBetweenCells;
  }
  const auto n = static_cast<uint32_t>(std::clamp(std::ceil(width / std::max(eraser_.stroke->mask.step(), static_cast<double>(dsp::PrintStore::kColumnTicks))), 1.0, 8.0));
  const __m256 per = _mm256_set1_ps(1.0f / static_cast<float>(n));
  Look now;
  for (uint32_t i = 0; i < n; ++i) {
    cells += look(tick0 + (i + 0.5) * width / n, now);
    if (!now.any) continue;  // (1 of the n is 1 already)
    for (uint32_t r = 0; r < kRows; r += 8)
      _mm256_store_ps(out + r, _mm256_fmadd_ps(per, _mm256_sub_ps(factorOf(_mm256_load_ps(now.db.data() + r)), one), _mm256_load_ps(out + r)));
  }
  return cells;
}

uint32_t ErasedGain::look(double tick, Look& out) const noexcept {
  const ErasedAt at(*eraser_.stroke, tick);
  out.tick = tick, out.steps = eraser_.stroke->painted.size(), out.any = false;
  out.db.fill(0.0f);
  uint32_t cells = kColumnCells;
  if (!at.any()) return cells;
  alignas(32) std::array<float, kRows> was, left;
  for (const doc::PaintBand& b : is_->eq().bands) {
    if (!b.strokes || !b.active || b.dynamic || !doc::bandTypeHasGain(b.type) || !(std::fabs(b.gain.at(tick)) > doc::kBrushZeroDb) || !at.touches(b)) continue;
    at.of(b, is_->sampleRate(), was.data(), left.data());
    out.any = true, cells += kErasedCells;
    for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(out.db.data() + r, _mm256_add_ps(_mm256_load_ps(out.db.data() + r), _mm256_sub_ps(_mm256_load_ps(left.data() + r), _mm256_load_ps(was.data() + r))));
  }
  return cells;
}

}  // namespace pq::views::visualizer
