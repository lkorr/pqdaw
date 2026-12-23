#include "eq_marks.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "eq_brush_gain.h"
#include "eq_shape.h"
#include "pq/core/fast_math.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/dsp/svf_design.h"

namespace pq::views::visualizer {

namespace {

constexpr uint32_t kReadCells = 30, kColumnCells = 60;  // a group's rows at a tick; a column's texels
constexpr double kFlatDb = 0.05;                        // (EqShape's)
constexpr double kCutDb = -12.0;                        // what a kind without a gain counts as: a low cut, a notch
constexpr float kLeast = 0.02f;                         // of its dB: less leaves no mark
constexpr uint32_t kMoments = 4;                        // of a coarse column in which a dynamic band is looked at
// A tint takes this much of its colour at 0 and at 24 dB; on the brightest sound that much of it is gone.
constexpr float kTint0 = 0.10f, kTint1 = 0.30f, kTintGone = 0.75f;
constexpr uint8_t kOutline = 165;
constexpr double kLooks = 32.0, kGrowingLooks = 192.0;  // an outline is looked at this often at least (a growing stroke has no points to go by),
constexpr size_t kMostLooks = 1024;                     // … and this often at most
constexpr float kHollow = 0.22f;                        // of a dynamic one's tint, where it did nothing
constexpr float kFilled = 1.7f;                         // … and where it is filled: more, since the picture need not show what it did otherwise
constexpr float kFillEdge = 0.08f;                      // … and how soft the edge of what is filled is, in shares of its dB

// What a growing stroke makes of a sound's power, ≥ 1, at every row: BrushMask::column without its two logarithms a row (a stroke is
// asked at all of its length at every move).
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

// How far a dynamic one is filled: from its middle outwards, to its outline (where half of its dB are left) when it did all it can.
struct Fill {
  float from = 0.0f;  // the share of its dB in the middle of the edge
  explicit Fill(float worked) noexcept : from(worked > 0.0f ? 1.0f - 0.5f * worked : 2.0f) {}
  float operator()(float share) const noexcept { return kHollow + (kFilled - kHollow) * std::clamp((share - from) / kFillEdge + 0.5f, 0.0f, 1.0f); }
  __m256 operator()(__m256 share) const noexcept {
    const __m256 in = _mm256_fmadd_ps(_mm256_sub_ps(share, _mm256_set1_ps(from)), _mm256_set1_ps(1.0f / kFillEdge), _mm256_set1_ps(0.5f));
    return _mm256_fmadd_ps(_mm256_min_ps(_mm256_set1_ps(1.0f), _mm256_max_ps(_mm256_setzero_ps(), in)), _mm256_set1_ps(kFilled - kHollow), _mm256_set1_ps(kHollow));
  }
};

// The stronger of two, over the rows: below 0 it is a cut.
void put(float* to, uint32_t r, __m256 amount, __m256 sign) noexcept {
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)), was = _mm256_load_ps(to + r);
  const __m256 more = _mm256_cmp_ps(amount, _mm256_and_ps(was, magnitude), _CMP_GT_OQ);
  _mm256_store_ps(to + r, _mm256_blendv_ps(was, _mm256_or_ps(amount, sign), more));
}

}  // namespace

// ---- which there are -------------------------------------------------------------------------------------------------------

bool EqMarks::same(const Group& a, const Group& b) noexcept {
  if (a.span.from != b.span.from || a.span.to != b.span.to || a.db != b.db || a.source != b.source || a.still != b.still || a.dynamic != b.dynamic || a.most != b.most ||
      a.growing != b.growing || a.steps != b.steps || !(a.time == b.time))
    return false;
  if (a.eq == b.eq) return a.bands == b.bands;
  if (a.eq == nullptr || b.eq == nullptr || a.eq->sampleRate() != b.eq->sampleRate()) return false;
  for (size_t i = 0; i < a.bands.size(); ++i)
    if (bandDiffers(a.eq->eq().bands[a.bands[i]], b.eq->eq().bands[b.bands[i]]).overlaps(a.span.from, a.span.to)) return false;
  return true;
}

TickSpan EqMarks::heard(const Group& g, const TickSpan& s) noexcept { return s.empty() ? s : TickSpan{g.time.heard(s.from), g.time.heard(s.to)}; }

void EqMarks::add(const RowGainPtr& gain, const Layer& of, const What& what, std::vector<Group>& out) const {
  if (const auto* brush = dynamic_cast<const BrushGain*>(gain.get()); brush != nullptr) {
    if (!what.growing) return;
    for (const BrushGain::Paint& p : brush->strokes()) {
      if (p.stroke->mask.empty()) continue;
      Group g;
      g.growing = p.stroke, g.steps = p.steps, g.span = p.acts(), g.source = of.source, g.time = of.time;
      g.db = static_cast<float>(p.stroke->mask.brush().db), g.dynamic = p.stroke->dynamic;
      out.push_back(std::move(g));
    }
    return;
  }
  const auto* shape = dynamic_cast<const EqShape*>(gain.get());
  if (shape == nullptr || !what.there || !shape->eq().active) return;
  const doc::PaintEq& eq = shape->eq();
  const auto begin = [&] {
    Group g;
    g.keep = gain, g.eq = shape, g.source = of.source, g.time = of.time;
    return g;
  };
  for (const doc::PaintedStroke& s : doc::paintedStrokes(eq)) {
    Group g = begin();
    for (const doc::PaintedStroke::Part& part : s.parts)
      for (uint32_t i = 0; i < eq.bands.size(); ++i)
        if (eq.bands[i].id == part.band) g.bands.push_back(i), g.most.push_back(static_cast<float>(part.db)), g.dynamic = eq.bands[i].dynamic;
    g.span = {static_cast<double>(s.from), s.endless ? TickSpan::all().to : static_cast<double>(s.to)};
    g.db = static_cast<float>(s.db());
    if (std::fabs(g.db) >= kFlatDb) out.push_back(std::move(g));
  }
  if (!what.lines.valid() || eq.id != what.lines) return;
  for (uint32_t i = 0; i < eq.bands.size(); ++i) {
    const doc::PaintBand& b = eq.bands[i];
    if (b.strokes || !b.active || b.moved || b.type == static_cast<uint32_t>(dsp::SvfMode::Allpass)) continue;
    Group g = begin();
    g.span = bandActs(b);
    if (g.span.empty()) continue;
    double db = kCutDb;
    if (doc::bandTypeHasGain(b.type)) {  // (automated by hand: the most of its points)
      db = b.gain.at(0.0);
      if (b.gain.lane)
        for (const doc::Breakpoint& p : b.gain.lane->points)
          if (const double v = dsp::evalCurveUnits(b.gain.curve, p.value); std::fabs(v) > std::fabs(db)) db = v;
      if (std::fabs(db) < kFlatDb) continue;
    }
    g.bands = {i}, g.most = {static_cast<float>(db)}, g.db = static_cast<float>(db);
    g.still = b.still(), g.dynamic = b.dynamic;
    out.push_back(std::move(g));
  }
}

TickSpan EqMarks::set(std::vector<Layer> layers, const What& what) {
  if (!what.there && !what.growing) layers.clear();
  if (layers == layers_ && what == what_) return {};
  std::vector<Group> now;
  for (const Layer& l : layers) {
    if (l.gain == nullptr) continue;
    const std::span<const RowGainPtr> parts = l.gain->parts().empty() ? std::span<const RowGainPtr>(&l.gain, 1) : l.gain->parts();
    // A stroke that is being moved: the EQ as it will be stands for the one that is there.
    const GainInstead* instead = nullptr;
    for (const RowGainPtr& p : parts)
      if (const auto* i = dynamic_cast<const GainInstead*>(p.get()); i != nullptr) instead = i;
    for (const RowGainPtr& p : parts)
      if (instead == nullptr || instead->is() == nullptr || !p->pairs(*instead->is())) add(p, l, what, now);
    if (instead != nullptr && instead->will() != nullptr) add(instead->will(), l, what, now);
  }
  // What is in both is not made again; of a stroke that grew only what was painted since.
  TickSpan out;
  std::vector<bool> kept(groups_.size(), false);
  for (Group& g : now) {
    size_t i = 0;
    while (i < groups_.size() && (kept[i] || !same(groups_[i], g))) ++i;
    if (i < groups_.size()) {
      kept[i] = true;
      std::swap(g.rows, groups_[i].rows), g.edge = groups_[i].edge;
      std::swap(g.outline, groups_[i].outline), g.traced = groups_[i].traced;
      continue;
    }
    if (g.growing != nullptr) {
      const auto was = std::find_if(groups_.begin(), groups_.end(), [&](const Group& o) { return o.growing == g.growing; });
      if (const auto k = static_cast<size_t>(was - groups_.begin()); was != groups_.end() && !kept[k]) {
        kept[k] = true;
        for (size_t s = std::min(was->steps, g.steps); s < std::max(was->steps, g.steps); ++s) out = out | heard(g, g.growing->painted[s]);
        continue;
      }
    }
    out = out | heard(g, g.span);
  }
  for (size_t i = 0; i < groups_.size(); ++i)
    if (!kept[i]) out = out | heard(groups_[i], groups_[i].span);
  groups_ = std::move(now);
  layers_ = std::move(layers);
  what_ = what;
  dynamic_ = std::any_of(groups_.begin(), groups_.end(), [](const Group& g) { return g.dynamic; });
  stillRead_ = false;
  return out;
}

// ---- what the dynamic ones did -----------------------------------------------------------------------------------------------

// f(move) for what BandMotion knows of `source`'s bands at some moments of the stretch.
template <class F>
void EqMarks::moves(uint32_t source, double tick0, double tick1, F&& f) const {
  std::array<BandMove, doc::kMaxBandsPerChain> all;
  const double grid = (tick1 - tick0) / static_cast<double>(dsp::PrintStore::kColumnTicks);
  const uint32_t n = grid <= 1.5 ? 1u : kMoments;
  for (uint32_t i = 0; i < n; ++i) {
    const size_t count = motion_->heard(source, tick0 + (i + 0.5) * (tick1 - tick0) / n, all);
    for (size_t k = 0; k < count; ++k) f(all[k]);
  }
}

uint32_t EqMarks::did(double tick0, double tick1) const {
  if (!answers()) return 0;
  uint32_t out = 0;
  std::array<uint32_t, 4> seen;  // (the EQs of a picture have one or two sources between them)
  size_t sources = 0;
  for (const Group& g : groups_) {
    if (!g.dynamic) continue;
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to) || std::find(seen.begin(), seen.begin() + static_cast<std::ptrdiff_t>(sources), g.source) != seen.begin() + static_cast<std::ptrdiff_t>(sources)) continue;
    if (sources < seen.size()) seen[sources++] = g.source;
    moves(g.source, from, to, [&](const BandMove& m) {
      const auto steps = static_cast<uint32_t>(std::lround(2.0f * std::fabs(m.db)));  // (half a dB is not seen)
      if (steps != 0) out = out * 16777619u + (m.band.value * 131u ^ steps);
    });
  }
  return out;
}

float EqMarks::worked(const Group& g, double tick0, double tick1) const {
  float out = 0.0f;
  if (motion_ == nullptr || g.eq == nullptr) return out;
  moves(g.source, tick0, tick1, [&](const BandMove& m) {
    for (size_t i = 0; i < g.bands.size(); ++i)
      if (g.eq->eq().bands[g.bands[i]].id == m.band && std::fabs(g.most[i]) >= kFlatDb) out = std::max(out, m.db / g.most[i]);
  });
  return std::clamp(out, 0.0f, 1.0f);
}

// ---- a column ------------------------------------------------------------------------------------------------------------------

// How much of its dB is left at every row, 0 … 1.
uint32_t EqMarks::read(const Group& g, double tick, float* rows) const {
  if (!g.still && (tick < g.span.from || tick > g.span.to)) {
    std::fill_n(rows, kRows, 0.0f);
    return 1;
  }
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
  if (g.growing != nullptr) powerOf(g.growing->mask, tick, rows);
  else {
    std::fill_n(rows, kRows, 1.0f);
    for (const uint32_t b : g.bands) timesBand(g.eq->eq().bands[b], tick, g.eq->sampleRate(), rows);
  }
  // (A mask is a boost, whatever its sign.)
  const __m256 per = _mm256_set1_ps(3.01029996f / (g.growing != nullptr ? std::fabs(g.db) : g.db)), least = _mm256_set1_ps(1e-12f);
  for (uint32_t r = 0; r < kRows; r += 8)
    _mm256_store_ps(rows + r, _mm256_min_ps(one, _mm256_max_ps(zero, _mm256_mul_ps(per, fastLog2(_mm256_max_ps(least, _mm256_load_ps(rows + r)))))));
  return kReadCells * std::max(1u, static_cast<uint32_t>(g.bands.size()));
}

uint32_t EqMarks::over(double tick0, double tick1, uint32_t* texels) {
  if (still_.empty()) still_ = AlignedBuffer<float>(kRows), sheet_ = AlignedBuffer<float>(3 * size_t{kRows});
  uint32_t cells = 0;
  float *const tint = sheet_.data(), *const next = tint + kRows, *const mid = next + kRows;

  // A group's rows at the column's two ends (a, b) into a column of tints. `fill`: of a dynamic one.
  const auto lay = [&](const Group& g, const float* a, const float* b, const float* more, float* to, const Fill* fill) {
    const __m256 sign = _mm256_set1_ps(g.db < 0.0f ? -0.0f : 0.0f), half = _mm256_set1_ps(0.5f), least = _mm256_set1_ps(kLeast);
    const __m256 strong = _mm256_set1_ps(kTint0 + (kTint1 - kTint0) * std::sqrt(std::min(1.0f, std::fabs(g.db) / 24.0f)));
    for (uint32_t r = 0; r < kRows; r += 8) {
      __m256 s = _mm256_mul_ps(half, _mm256_add_ps(_mm256_load_ps(a + r), _mm256_load_ps(b + r)));
      if (more != nullptr) s = _mm256_max_ps(s, _mm256_load_ps(more + r));
      s = _mm256_and_ps(s, _mm256_cmp_ps(s, least, _CMP_GT_OQ));
      if (fill != nullptr) s = _mm256_mul_ps(s, (*fill)(s));
      put(to, r, _mm256_mul_ps(strong, s), sign);
    }
  };

  if (!stillRead_) {
    stillRead_ = true, stillAny_ = false;
    std::fill_n(still_.data(), kRows, 0.0f);
    for (Group& g : groups_) {
      if (!g.still) continue;
      if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), cells += read(g, 0.0, g.rows.data());
      if (g.dynamic) continue;
      lay(g, g.rows.data(), g.rows.data(), nullptr, still_.data(), nullptr);
      stillAny_ = true;
    }
  }
  bool any = stillAny_;
  std::copy_n(still_.data(), kRows, tint);
  for (Group& g : groups_) {
    if (g.still && !g.dynamic) continue;
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to)) continue;
    any = true;
    const Fill filled(g.dynamic ? worked(g, from, to) : 0.0f), *const fill = g.dynamic ? &filled : nullptr;
    if (g.still) {
      lay(g, g.rows.data(), g.rows.data(), nullptr, tint, fill);
      continue;
    }
    if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), g.edge = -1.0;
    if (g.edge != from || g.growing != nullptr) cells += read(g, from, g.rows.data());
    cells += read(g, to, next);
    // Shorter than a column or two: what it does between its ends.
    const bool brief = g.span.to - g.span.from < 3.0 * (to - from);
    if (brief) cells += read(g, 0.5 * (std::max(g.span.from, from) + std::min(g.span.to, to)), mid);
    lay(g, g.rows.data(), next, brief ? mid : nullptr, tint, fill);
    std::copy_n(next, kRows, g.rows.data()), g.edge = to;
  }
  if (!any) return cells + 1;

  // Onto the texels, the weaker the brighter it is there.
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f), byte = _mm256_set1_ps(255.0f), per = _mm256_set1_ps(kTintGone / 255.0f);
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  const __m256i low = _mm256_set1_epi32(255);
  const auto parts = [](ui::Rgba c) { return std::array<__m256, 3>{_mm256_set1_ps(static_cast<float>(ui::redOf(c))), _mm256_set1_ps(static_cast<float>(ui::greenOf(c))), _mm256_set1_ps(static_cast<float>(ui::blueOf(c)))}; };
  const std::array<__m256, 3> cut = parts(kMarkCut), boost = parts(kMarkBoost);
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 t = _mm256_load_ps(tint + r), strong = _mm256_and_ps(t, magnitude);
    if (_mm256_movemask_ps(_mm256_cmp_ps(strong, zero, _CMP_GT_OQ)) == 0) continue;
    const __m256i p = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(texels + r));
    const auto channel = [&](int shift) { return _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(p, shift), low)); };
    __m256 c[4] = {channel(0), channel(8), channel(16), channel(24)};
    const __m256 bright = _mm256_max_ps(c[0], _mm256_max_ps(c[1], c[2]));
    const __m256 a = _mm256_mul_ps(strong, _mm256_fnmadd_ps(per, bright, one)), rest = _mm256_sub_ps(one, a);
    for (size_t k = 0; k < 3; ++k) c[k] = _mm256_fmadd_ps(c[k], rest, _mm256_mul_ps(a, _mm256_blendv_ps(boost[k], cut[k], t)));  // (its sign bit)
    c[3] = _mm256_fmadd_ps(c[3], rest, _mm256_mul_ps(a, byte));
    __m256i out = _mm256_cvtps_epi32(c[0]);
    for (int k = 1; k < 4; ++k) out = _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvtps_epi32(c[k]), 8 * k));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(texels + r), out);
  }
  return cells + kColumnCells;
}

void EqMarks::coat(double tick0, double tick1, std::span<float> cells) {
  std::fill(cells.begin(), cells.end(), 0.0f);
  alignas(32) std::array<float, kRows> rows;
  const size_t per = kRows / cells.size();
  for (Group& g : groups_) {
    const double start = g.time.lane(tick0), end = g.time.lane(tick1);
    if (!g.span.overlaps(start, end)) continue;
    const float* from = rows.data();
    if (g.still) {
      if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), (void)read(g, 0.0, g.rows.data());
      from = g.rows.data();
    } else {
      (void)read(g, 0.5 * (std::max(g.span.from, start) + std::min(g.span.to, end)), rows.data());
    }
    const Fill fill(g.dynamic ? worked(g, start, end) : 0.0f);
    for (size_t c = 0; c < cells.size(); ++c)
      if (const float level = *std::max_element(from + c * per, from + (c + 1) * per), most = (g.dynamic ? std::min(1.0f, fill(level)) : 1.0f) * std::sqrt(level); level > kLeast && most > std::fabs(cells[c])) cells[c] = g.db < 0.0f ? -most : most;
  }
}

// ---- the outlines ------------------------------------------------------------------------------------------------------------

void EqMarks::trace(Group& g) const {
  g.traced = true;
  // Where it is looked at: at every point of its lanes and between them, all along the span.
  std::vector<double> at;
  constexpr auto kColumn = static_cast<double>(dsp::PrintStore::kColumnTicks);
  double from = g.span.from, to = g.span.to;
  if (g.growing == nullptr) {
    double first = to, last = from;
    for (const uint32_t b : g.bands) {
      const doc::PaintBand& band = g.eq->eq().bands[b];
      for (const doc::PaintParam* p : {&band.frequency, &band.q, &band.gain})
        if (p->lane)
          for (const doc::Breakpoint& k : p->lane->points) {
            const auto t = static_cast<double>(k.tick);
            first = std::min(first, t), last = std::max(last, t);
            if (t > g.span.from && t < g.span.to) at.push_back(t);
          }
    }
    if (std::isinf(from)) from = std::max(0.0, std::min(first, last));  // (before its first point it is as at that)
    if (std::isinf(to)) to = std::max(from + kColumn, last);
  }
  at.push_back(from), at.push_back(to);
  std::sort(at.begin(), at.end());
  at.erase(std::unique(at.begin(), at.end(), [](double a, double b) { return b - a < 1.0; }), at.end());
  const double step = std::max(0.5 * kColumn, (to - from) / (g.growing != nullptr ? kGrowingLooks : kLooks));
  std::vector<double> all;
  for (size_t i = 0; i < at.size(); ++i) {
    if (i > 0)
      for (int k = 1, n = static_cast<int>(std::min(256.0, std::ceil((at[i] - at[i - 1]) / step))); k < n; ++k) all.push_back(at[i - 1] + (at[i] - at[i - 1]) * k / n);
    all.push_back(at[i]);
  }
  if (all.size() > kMostLooks) {
    for (size_t i = 0; i < kMostLooks; ++i) all[i] = all[i * (all.size() - 1) / (kMostLooks - 1)];
    all.resize(kMostLooks);
  }
  traceOutline(all, [&](double t, float* rows) { (void)read(g, t, rows); }, g.outline);
  // One without an end goes on as it is at its last point; so does its beginning.
  constexpr double kEver = 1e15;
  for (OutlinePath& p : g.outline) {
    if (std::isinf(g.span.to))
      for (OutlinePoint& q : p)
        if (q.tick >= to - 1.0) q.tick = kEver;
    if (std::isinf(g.span.from) && from > 0.0)
      for (OutlinePoint& q : p)
        if (q.tick <= from + 1.0) q.tick = -1.0;
  }
}

void EqMarks::outlines(double tick0, double tick1, const std::function<void(const Outline&)>& f) {
  for (Group& g : groups_) {
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to)) continue;
    const ui::Rgba colour = ui::withAlpha(g.db < 0.0f ? kMarkCut : kMarkBoost, kOutline);
    if (g.still) {
      if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), (void)read(g, 0.0, g.rows.data());
      crossings(g.rows.data(), across_);
      for (const float row : across_) {
        const OutlinePoint ends[2] = {{tick0, row}, {tick1, row}};
        f({ends, colour, g.dynamic});
      }
      continue;
    }
    if (!g.traced) trace(g);
    for (const OutlinePath& p : g.outline)
      clipPath(p, from, to, cut_, [&](std::span<const OutlinePoint>) {  // (what it hands over is in cut_)
        if (!g.time.none())
          for (OutlinePoint& q : cut_) q.tick = g.time.heard(q.tick);
        f({cut_, colour, g.dynamic});
      });
  }
}

float EqMarks::at(double tick, uint32_t row) {
  alignas(32) std::array<float, kRows> rows;
  float out = 0.0f;
  for (const Group& g : groups_) {
    const double lane = g.time.lane(tick);
    if (!g.still && !g.span.overlaps(lane, lane + 1.0)) continue;
    (void)read(g, lane, rows.data());
    out = std::max(out, rows[row]);
  }
  return out;
}

}  // namespace pq::views::visualizer
