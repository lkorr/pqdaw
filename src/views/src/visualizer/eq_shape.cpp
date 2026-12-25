#include "eq_shape.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <span>
#include <utility>

#include "pq/core/automation_curve.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/svf_design.h"

namespace pq::views::visualizer {

namespace {

constexpr double kFlatDb = 0.005;         // less than this is nothing
constexpr uint32_t kBandCells = 40;       // a band's design and its pass over the rows, in composeColumn's cells
constexpr uint32_t kMostMoments = 8;

// u = e^jω − 1 and u² at the middle of every row (svf_design.h svfSectionPoly).
struct RowGrid {
  double rate = 0.0;
  alignas(32) std::array<float, kRows> ur, ui, vr, vi;
  explicit RowGrid(double r) : rate(r) {
    constexpr double kPi = 3.14159265358979323846;
    for (uint32_t i = 0; i < kRows; ++i) {
      const double hz = dsp::sourceRowHz(static_cast<float>(i) + 0.5f);
      const std::complex<double> u = dsp::svfEjwMinus1(std::min(2.0 * kPi * hz / r, 0.999 * kPi)), v = u * u;
      ur[i] = static_cast<float>(u.real()), ui[i] = static_cast<float>(u.imag());
      vr[i] = static_cast<float>(v.real()), vi[i] = static_cast<float>(v.imag());
    }
  }
};
const RowGrid& grid(double rate) {
  static std::unique_ptr<RowGrid> g;  // lint-static-ok: UI thread
  if (g == nullptr || g->rate != rate) g = std::make_unique<RowGrid>(rate);
  return *g;
}

// rows[r] *= |H(row r)|² of the design, within what a factor may be (row_gain.h).
void times(const dsp::SvfParams& p, float* rows) noexcept {
  if (dsp::svfOpen(p.mode, p.cutoffHz)) return;
  const __m256 least = _mm256_set1_ps(kLeastFactor), most = _mm256_set1_ps(kMostFactor);
  std::array<dsp::SvfSection, dsp::kSvfMaxStages> sections;
  const uint32_t n = dsp::svfDesign(p, sections.data());
  const RowGrid& g = grid(p.sampleRate);
  for (uint32_t s = 0; s < n; ++s) {
    const dsp::SvfSectionPoly q = dsp::svfSectionPoly(dsp::svfKernelCoefs(sections[s]));
    const __m256 n2 = _mm256_set1_ps(static_cast<float>(q.n2)), n1 = _mm256_set1_ps(static_cast<float>(q.n1));
    const __m256 n0 = _mm256_set1_ps(static_cast<float>(q.n0)), e1 = _mm256_set1_ps(static_cast<float>(q.e1));
    const __m256 e0 = _mm256_set1_ps(static_cast<float>(q.e0));
    const bool constant = q.e1 == 0.0 && q.e0 == 0.0;  // (H = n2)
    if (constant) {
      const __m256 k = _mm256_mul_ps(n2, n2);
      for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(rows + r, _mm256_min_ps(most, _mm256_max_ps(least, _mm256_mul_ps(_mm256_load_ps(rows + r), k))));
      continue;
    }
    for (uint32_t r = 0; r < kRows; r += 8) {
      const __m256 ur = _mm256_load_ps(g.ur.data() + r), ui = _mm256_load_ps(g.ui.data() + r);
      const __m256 vr = _mm256_load_ps(g.vr.data() + r), vi = _mm256_load_ps(g.vi.data() + r);
      const __m256 a = _mm256_fmadd_ps(n2, vr, _mm256_fmadd_ps(n1, ur, n0)), b = _mm256_fmadd_ps(n2, vi, _mm256_mul_ps(n1, ui));
      const __m256 c = _mm256_add_ps(vr, _mm256_fmadd_ps(e1, ur, e0)), d = _mm256_fmadd_ps(e1, ui, vi);
      const __m256 up = _mm256_fmadd_ps(a, a, _mm256_mul_ps(b, b)), down = _mm256_fmadd_ps(c, c, _mm256_mul_ps(d, d));
      _mm256_store_ps(rows + r, _mm256_min_ps(most, _mm256_max_ps(least, _mm256_mul_ps(_mm256_load_ps(rows + r), _mm256_div_ps(up, down)))));
    }
  }
}

// (re, im)[r] *= H(row r): the same sections with their phase, for a Mix, which adds the sound as it came in.
void timesComplex(const dsp::SvfParams& p, float* re, float* im) noexcept {
  if (dsp::svfOpen(p.mode, p.cutoffHz)) return;
  std::array<dsp::SvfSection, dsp::kSvfMaxStages> sections;
  const uint32_t n = dsp::svfDesign(p, sections.data());
  const RowGrid& g = grid(p.sampleRate);
  for (uint32_t s = 0; s < n; ++s) {
    const dsp::SvfSectionPoly q = dsp::svfSectionPoly(dsp::svfKernelCoefs(sections[s]));
    const auto n2 = static_cast<float>(q.n2), n1 = static_cast<float>(q.n1), n0 = static_cast<float>(q.n0), e1 = static_cast<float>(q.e1), e0 = static_cast<float>(q.e0);
    const bool constant = q.e1 == 0.0 && q.e0 == 0.0;  // (H = n2)
    for (uint32_t r = 0; r < kRows; ++r) {
      const float a = constant ? n2 : n2 * g.vr[r] + n1 * g.ur[r] + n0, b = constant ? 0.0f : n2 * g.vi[r] + n1 * g.ui[r];
      const float c = constant ? 1.0f : g.vr[r] + e1 * g.ur[r] + e0, d = constant ? 0.0f : e1 * g.ui[r] + g.vi[r];
      const float down = 1.0f / (c * c + d * d), hr = (a * c + b * d) * down, hi = (b * c - a * d) * down, x = re[r];
      re[r] = x * hr - im[r] * hi, im[r] = x * hi + im[r] * hr;
    }
  }
}

struct Moment {  // (Without values at first: over() has room for kMaxBandsPerChain × kMostMoments of them, and fills in those of the bands there are.)
  double hz, q, db;
  bool open;  // VS.42: a High Pass or a Low Pass where it takes nothing away (dsp::svfOpen)
  friend bool operator==(const Moment&, const Moment&) noexcept = default;
};
Moment momentOf(const doc::PaintBand& b, double tick) noexcept {
  return {b.frequency.at(tick), b.q.at(tick), b.gain.at(tick), doc::bandOpen(b.type, b.frequency.positionAt(tick))};
}
bool rests(const doc::PaintBand& b, const Moment& m) noexcept { return doc::bandTypeHasGain(b.type) ? std::abs(m.db) < kFlatDb : m.open; }

// What the svf atom makes of its float inputs (the same rounding as in the sound).
dsp::SvfParams paramsOf(const doc::PaintBand& b, const Moment& m, double rate) noexcept {
  const auto gain = static_cast<float>(std::pow(10.0, m.db / 20.0));
  return dsp::svfParamsFromInputs(static_cast<float>(m.hz), static_cast<float>(m.q), gain, static_cast<float>(b.type),
                                  static_cast<float>(b.stages), 0.0f, rate);
}

using Points = std::span<const doc::Breakpoint>;
}  // namespace

// From where to where two envelopes are not the same; one without a lane is one value (`held`).
TickSpan laneDiffers(const doc::PaintParam& a, const doc::PaintParam& b) noexcept {
  constexpr double kInf = std::numeric_limits<double>::infinity();
  if (a.lane == b.lane && (a.lane || a.position == b.position)) return {};
  if (!a.lane && !b.lane) return TickSpan::all();
  doc::Breakpoint ha, hb;
  ha.value = static_cast<float>(a.position), hb.value = static_cast<float>(b.position);
  const Points x = a.lane ? Points(a.lane->points) : Points(&ha, 1), y = b.lane ? Points(b.lane->points) : Points(&hb, 1);
  const auto same = [](const doc::Breakpoint& p, const doc::Breakpoint& q) { return p.tick == q.tick && p.value == q.value && p.curve == q.curve; };
  // A held value meets a lane where the lane begins and ends on that value.
  const auto valueOnly = [](Points p, float v, bool front) {
    size_t n = 0;
    while (n < p.size() && (front ? p[n] : p[p.size() - 1 - n]).value == v) ++n;
    return n;  // points that hold it
  };
  if (!a.lane || !b.lane) {
    const Points p = a.lane ? x : y;
    const float v = a.lane ? hb.value : ha.value;
    const size_t f = valueOnly(p, v, true), l = valueOnly(p, v, false);
    if (f == p.size()) return {};
    return {f > 0 ? static_cast<double>(p[f - 1].tick) : -kInf, l > 0 ? static_cast<double>(p[p.size() - l].tick) : kInf};
  }
  const size_t most = std::min(x.size(), y.size());
  size_t f = 0, l = 0;
  while (f < most && same(x[f], y[f])) ++f;
  if (f == x.size() && f == y.size()) return {};
  while (l < most - f && same(x[x.size() - 1 - l], y[y.size() - 1 - l])) ++l;
  return {f > 0 ? static_cast<double>(x[f - 1].tick) : -kInf, l > 0 ? static_cast<double>(x[x.size() - l].tick) : kInf};
}

TickSpan bandDiffers(const doc::PaintBand& a, const doc::PaintBand& b) noexcept {
  const bool same = a.known == b.known && a.active == b.active && a.type == b.type && a.stages == b.stages && a.frequency.curve == b.frequency.curve &&
                    a.q.curve == b.q.curve && a.gain.curve == b.gain.curve;
  return same ? laneDiffers(a.frequency, b.frequency) | laneDiffers(a.q, b.q) | laneDiffers(a.gain, b.gain) : TickSpan::all();
}

TickSpan bandActs(const doc::PaintBand& b) noexcept {
  constexpr double kInf = std::numeric_limits<double>::infinity();
  if (!b.active) return {};
  // (VS.42: a High Pass or a Low Pass does nothing where it is open.)
  const bool gains = doc::bandTypeHasGain(b.type);
  if (!gains && !doc::bandTypeOpenAt(b.type)) return TickSpan::all();
  const auto flat = [&](double position) { return gains ? std::abs(dsp::evalCurveUnits(b.gain.curve, position)) < kFlatDb : doc::bandOpen(b.type, position); };
  const doc::PaintParam& acting = gains ? b.gain : b.frequency;
  if (!acting.lane) return flat(acting.position) ? TickSpan{} : TickSpan::all();
  const Points p = acting.lane->points;
  size_t f = 0, l = 0;
  while (f < p.size() && flat(p[f].value)) ++f;
  if (f == p.size()) return {};
  while (flat(p[p.size() - 1 - l].value)) ++l;
  return {f > 0 ? static_cast<double>(p[f - 1].tick) : -kInf, l > 0 ? static_cast<double>(p[p.size() - l].tick) : kInf};
}

namespace {
TickSpan actsOf(const doc::PaintBand& b) noexcept { return b.known ? bandActs(b) : TickSpan{}; }
double outputOf(const doc::PaintEq& e) noexcept { return e.outputKnown ? e.outputDb : 0.0; }
double mixOf(const doc::PaintEq& e) noexcept { return e.mixKnown ? e.mix : 1.0; }
}  // namespace

void timesBand(const doc::PaintBand& b, double tick, double sampleRate, float* rows) noexcept {
  if (b.active) times(paramsOf(b, momentOf(b, tick), sampleRate), rows);
}

Through& Through::operator*=(const Through& o) noexcept {
  for (uint32_t r = 0; r < kRows; ++r) {
    const float x = re[r], y = im[r];
    re[r] = x * o.re[r] - y * o.im[r], im[r] = x * o.im[r] + y * o.re[r];
  }
  return *this;
}

Through throughStill(const doc::PaintEq& e, double tick, double sampleRate) noexcept {
  Through out;
  if (!e.active) return out;
  out.re.fill(static_cast<float>(std::pow(10.0, outputOf(e) / 20.0)));
  for (const doc::PaintBand& b : e.bands)
    if (const TickSpan on = actsOf(b); tick >= on.from && tick <= on.to)
      if (const Moment m = momentOf(b, tick); !m.open) timesComplex(paramsOf(b, m, sampleRate), out.re.data(), out.im.data());
  return out;
}

Through throughDynamic(const doc::PaintBand& b, double tick, double sampleRate, double db) noexcept {
  Through out;
  if (!b.active) return out;
  const Moment m = momentOf(b, tick);
  timesComplex(paramsOf(b, m, sampleRate), out.re.data(), out.im.data());
  const auto s = static_cast<float>(dsp::bandDynamicsShare(std::fabs(db), m.db));
  for (uint32_t r = 0; r < kRows; ++r) out.re[r] = 1.0f + s * (out.re[r] - 1.0f), out.im[r] *= s;
  return out;
}

void throughMix(const Through& with, const Through& without, float mix, float* power) noexcept {
  for (uint32_t r = 0; r < kRows; ++r) {
    const float a = 1.0f + mix * (with.re[r] - 1.0f), b = mix * with.im[r], c = 1.0f + mix * (without.re[r] - 1.0f), d = mix * without.im[r];
    power[r] = (a * a + b * b) / std::max(c * c + d * d, 1e-9f);
  }
}

bool restsAt(const doc::PaintBand& b, double tick) noexcept { return !b.active || rests(b, momentOf(b, tick)); }

bool sameAt(const doc::PaintBand& b, double tick0, double tick1) noexcept {
  if (!b.active || b.still() || tick0 == tick1) return true;
  const Moment m0 = momentOf(b, tick0), m1 = momentOf(b, tick1);
  return m0 == m1 || (rests(b, m0) && rests(b, m1));
}

namespace {
std::complex<double> turnOf(double hz, double sampleRate) noexcept {
  constexpr double kPi = 3.14159265358979323846;
  return dsp::svfEjwMinus1(std::min(2.0 * kPi * hz / sampleRate, 0.999 * kPi));
}

template <class Turn>
void timesAt(const doc::PaintBand& b, double tick, double sampleRate, size_t count, Turn turn, std::complex<double>* h) noexcept {
  if (!b.active) return;
  std::array<dsp::SvfSection, dsp::kSvfMaxStages> sections;
  const dsp::SvfParams p = paramsOf(b, momentOf(b, tick), sampleRate);
  if (dsp::svfOpen(p.mode, p.cutoffHz)) return;
  const uint32_t n = dsp::svfDesign(p, sections.data());
  std::array<dsp::SvfSectionPoly, dsp::kSvfMaxStages> polys;
  for (uint32_t s = 0; s < n; ++s) polys[s] = dsp::svfSectionPoly(dsp::svfKernelCoefs(sections[s]));
  for (size_t i = 0; i < count; ++i) h[i] *= dsp::svfCascadeResponseAt(polys.data(), n, turn(i));
}
}  // namespace

void timesBandAt(const doc::PaintBand& b, double tick, double sampleRate, std::span<const double> hz, std::complex<double>* h) noexcept {
  timesAt(b, tick, sampleRate, hz.size(), [&](size_t i) { return turnOf(hz[i], sampleRate); }, h);
}

void timesBandAt(const doc::PaintBand& b, double tick, double sampleRate, std::span<const std::complex<double>> turns, std::complex<double>* h) noexcept {
  timesAt(b, tick, sampleRate, turns.size(), [&](size_t i) { return turns[i]; }, h);
}

void turnsOf(std::span<const double> hz, double sampleRate, std::vector<std::complex<double>>& out) {
  out.resize(hz.size());
  for (size_t i = 0; i < hz.size(); ++i) out[i] = turnOf(hz[i], sampleRate);
}

EqShape::EqShape(doc::PaintEq eq, double sampleRate) : eq_(std::move(eq)), rate_(sampleRate * eq_.oversample), mix_(static_cast<float>(mixOf(eq_))), still_(kRows) {
  std::fill_n(still_.data(), kRows, 1.0f);
  if (!eq_.active || mix_ <= 0.0f) return;
  const double output = outputOf(eq_);
  if (std::abs(output) >= kFlatDb) {
    flat_ = false;
    std::fill_n(still_.data(), kRows, static_cast<float>(std::pow(10.0, output / 10.0)));
  }
  if (mix_ < 1.0f) {
    through_ = AlignedBuffer<float>(2 * size_t{kRows});
    std::fill_n(through_.data(), kRows, static_cast<float>(std::pow(10.0, output / 20.0)));
    std::fill_n(through_.data() + kRows, kRows, 0.0f);
  }
  for (uint32_t i = 0; i < eq_.bands.size(); ++i) {
    const doc::PaintBand& b = eq_.bands[i];
    const TickSpan on = actsOf(b);
    if (on.empty()) continue;
    if (!b.still()) {
      moving_.push_back({i, on});
      continue;
    }
    flat_ = false;
    if (mix_ < 1.0f) timesComplex(paramsOf(b, momentOf(b, 0.0), rate_), through_.data(), through_.data() + kRows);
    else timesBand(b, 0.0, rate_, still_.data());
  }
  if (mix_ < 1.0f) mixed(through_.data(), still_.data());
}

// |dry + mix · (wet − dry)|² of the wet's (re, im).
void EqShape::mixed(const float* wet, float* out) const noexcept {
  for (uint32_t r = 0; r < kRows; ++r) {
    const float re = 1.0f + mix_ * (wet[r] - 1.0f), im = mix_ * wet[kRows + r];
    out[r] = std::min(kMostFactor, re * re + im * im);  // (that also where it is no number any more)
  }
}

TickSpan EqShape::acts() const noexcept {
  if (!flat_) return TickSpan::all();
  TickSpan out;
  for (const Moving& m : moving_) out = out | m.acts;
  return out;
}

bool EqShape::pairs(const RowGain& other) const noexcept {
  const auto* o = dynamic_cast<const EqShape*>(&other);
  return o != nullptr && o->eq_.id == eq_.id;
}

TickSpan EqShape::differs(const RowGain& other) const noexcept {
  const auto* o = dynamic_cast<const EqShape*>(&other);
  if (o == nullptr) return RowGain::differs(other);
  if (o == this) return {};
  if (rate_ != o->rate_ || eq_.active != o->eq_.active || outputOf(eq_) != outputOf(o->eq_) || mix_ != o->mix_) return acts() | o->acts();
  return eq_.active ? bandsDiffer(eq_, o->eq_) : TickSpan{};
}

// Band by band: the same one in both (its group), else where it does anything.
TickSpan bandsDiffer(const doc::PaintEq& a, const doc::PaintEq& o) noexcept {
  TickSpan out;
  const auto findBand = [](const doc::PaintEq& e, doc::DeviceId id) -> const doc::PaintBand* {
    for (const doc::PaintBand& b : e.bands)
      if (b.id == id) return &b;
    return nullptr;
  };
  for (const doc::PaintBand& b : a.bands) {
    const doc::PaintBand* c = findBand(o, b.id);
    if (c == nullptr) {
      out = out | actsOf(b);
      continue;
    }
    const TickSpan on = actsOf(b) | actsOf(*c);
    if (!on.empty()) out = out | (bandDiffers(b, *c) & on);
  }
  for (const doc::PaintBand& c : o.bands)
    if (findBand(a, c.id) == nullptr) out = out | actsOf(c);
  return out;
}

uint32_t EqShape::over(double tick0, double tick1, float* out) const noexcept {
  std::copy_n(still_.data(), kRows, out);
  if (moving_.empty()) return 1;
  const double columns = (tick1 - tick0) / static_cast<double>(dsp::PrintStore::kColumnTicks);
  const uint32_t moments = columns <= 1.5 ? 1u : columns <= 6.0 ? 2u : columns <= 24.0 ? 4u : kMostMoments;
  const double step = (tick1 - tick0) / moments;
  // The bands that do something here, and what they are at each moment.
  struct Here {
    const doc::PaintBand* band;
    std::array<Moment, kMostMoments> at;
  };
  std::array<Here, doc::kMaxBandsPerChain> here;
  uint32_t count = 0;
  bool holds = true;  // all of them the same at every moment
  for (const Moving& m : moving_) {
    if (!m.acts.overlaps(tick0, tick1) || count == here.size()) continue;
    Here& h = here[count];
    h.band = &eq_.bands[m.band];
    bool on = false;
    for (uint32_t i = 0; i < moments; ++i) {
      h.at[i] = momentOf(*h.band, tick0 + (i + 0.5) * step);
      on = on || !rests(*h.band, h.at[i]);
    }
    if (!on) continue;
    for (uint32_t i = 1; i < moments; ++i) holds = holds && h.at[i] == h.at[0];
    ++count;
  }
  if (count == 0) return 4;
  alignas(32) std::array<float, kRows> sum{}, one;
  const uint32_t n = holds ? 1 : moments;
  uint32_t cells = 4;
  if (mix_ < 1.0f) {
    alignas(32) std::array<float, 2 * size_t{kRows}> wet;
    for (uint32_t i = 0; i < n; ++i) {
      std::copy_n(through_.data(), wet.size(), wet.data());
      for (uint32_t b = 0; b < count; ++b) {
        if (rests(*here[b].band, here[b].at[i])) continue;
        timesComplex(paramsOf(*here[b].band, here[b].at[i], rate_), wet.data(), wet.data() + kRows);
        cells += 2 * kBandCells;
      }
      mixed(wet.data(), one.data());
      for (uint32_t r = 0; r < kRows; ++r) sum[r] += one[r];
    }
    for (uint32_t r = 0; r < kRows; ++r) out[r] = sum[r] / static_cast<float>(n);
    return cells;
  }
  for (uint32_t i = 0; i < n; ++i) {
    one.fill(1.0f);
    for (uint32_t b = 0; b < count; ++b) {
      if (rests(*here[b].band, here[b].at[i])) continue;
      times(paramsOf(*here[b].band, here[b].at[i], rate_), one.data());
      cells += kBandCells;
    }
    for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(sum.data() + r, _mm256_add_ps(_mm256_load_ps(sum.data() + r), _mm256_load_ps(one.data() + r)));
  }
  const __m256 per = _mm256_set1_ps(1.0f / static_cast<float>(n));
  for (uint32_t r = 0; r < kRows; r += 8)
    _mm256_store_ps(out + r, _mm256_mul_ps(_mm256_load_ps(out + r), _mm256_mul_ps(per, _mm256_load_ps(sum.data() + r))));
  return cells;
}

}  // namespace pq::views::visualizer

namespace pq::views {

std::pair<double, double> paintDiffers(const doc::PaintEq& a, const doc::PaintEq& b) noexcept {
  using namespace visualizer;
  const auto acts = [](const doc::PaintEq& e) {
    TickSpan out;
    if (!e.active) return out;
    if (outputOf(e) != 0.0) return TickSpan::all();
    for (const doc::PaintBand& x : e.bands) out = out | actsOf(x);
    return out;
  };
  TickSpan out;
  if (a.active != b.active || outputOf(a) != outputOf(b) || mixOf(a) != mixOf(b)) out = acts(a) | acts(b);
  else if (a.active) out = bandsDiffer(a, b);
  return {out.from, out.to};
}

}  // namespace pq::views
