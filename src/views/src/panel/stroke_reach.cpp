#include "stroke_reach.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <limits>
#include <memory>
#include <numbers>

#include "../visualizer/eq_shape.h"
#include "eq_plot.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/svf_design.h"

namespace pq::views::panel {

namespace {

bool strokes(const doc::PaintEq& e) noexcept {
  bool moves = false;
  for (const doc::PaintBand& b : e.bands) {
    if (!b.active) continue;
    if (!b.known && !b.dynamic) return false;
    moves = moves || b.frequency.lane || b.q.lane || b.gain.lane;
  }
  return moves && e.form == doc::EqForm::Plain;
}

// How far (octaves) a band may go from one looked at moment to the next: 0.3 of the width of its sharpest resonance (svf_design.h: a bell's
// poles are the narrower the more it does; N stages spread their Qs, and the user's scales the highest), of a flat bell or shelf a part
// of the width where half its dB are left, of a filter a quarter of an octave at most. With this step, and partsOf, what lies between is
// within 0.3 dB (the tests "nothing is missed between two moments"). (Where a Notch comes by nothing is left: pass().)
double stepOf(const doc::PaintBand& b, double q, double db) noexcept {
  constexpr double kFlat = std::numbers::sqrt2 / 2.0;
  const double n = std::max(b.stages, 1u);
  const auto wide = [](double at) { return std::asinh(0.5 / at) / std::numbers::ln2; };
  const double sharpest = n == 1.0 ? q : q > 1.035 * kFlat ? q / kFlat * 0.5 / std::sin(std::numbers::pi / (4.0 * n)) : kFlat;  // (up to there its tip is under 0.3 dB)
  switch (static_cast<dsp::SvfMode>(b.type)) {
    case dsp::SvfMode::Lowpass:
    case dsp::SvfMode::Highpass: return std::min(0.25, 0.3 / sharpest);
    case dsp::SvfMode::Notch: return std::min(0.12, 0.15 / q);  // (steep beside the places it passes)
    case dsp::SvfMode::Bandpass: return std::min(0.25, 0.3 / q) / std::sqrt(n);
    case dsp::SvfMode::Bell: return std::min(0.5 * wide(q), 0.3 / (q * std::pow(10.0, std::fabs(db) / 40.0)));
    case dsp::SvfMode::LowShelf:
    case dsp::SvfMode::HighShelf: return 0.35 * wide(sharpest);
    case dsp::SvfMode::Allpass: break;  // (as loud everywhere)
  }
  return 10.0;
}

// In how many parts what `b` does between two moments is looked at, if it goes evenly there. At one place its dB are bent over the time by
// its going past there (`way`, in steps), by its gain or its Q changing (`turn`, dB), and most where it does both at once: the least and
// the most of a sum of such bands lie anywhere between two moments, and the miss goes with the square of what a part is long.
struct Shown {
  double hz, q, db, step;
};
Shown shownAt(const doc::PaintBand& b, double t) noexcept {
  const double q = std::max(b.q.at(t), 0.01), db = doc::bandTypeHasGain(b.type) ? b.gain.at(t) : 0.0;
  return {std::max(b.frequency.at(t), 1.0), q, db, stepOf(b, q, db)};
}
double partsOf(const doc::PaintBand& b, const Shown& u, const Shown& v) noexcept {
  // (A shelf's corner goes with its gain: its poles are at fc / root A, A = 10^(dB / 40) of each stage.)
  const bool shelf = b.type == static_cast<uint32_t>(dsp::SvfMode::LowShelf) || b.type == static_cast<uint32_t>(dsp::SvfMode::HighShelf);
  const double octaves = std::fabs(std::log2(v.hz / u.hz)) + (shelf ? std::fabs(v.db - u.db) * (0.0415 / std::max(b.stages, 1u)) : 0.0);
  const double way = octaves / std::min(u.step, v.step);
  const double turn = std::fabs(v.db - u.db) + std::fabs(std::log(v.q / u.q)) * std::max({std::fabs(u.db), std::fabs(v.db), 8.7});  // (8.7 dB: what a filter's Q itself does, e-fold)
  return std::sqrt(way * way + 0.8 * way * turn + 0.02 * turn * turn);
}
// … and as it goes: a segment of a lane may be bent (Breakpoint::curve: one end of it six times as fast as the whole), and a knob is not
// even in octaves (the lowest go by faster). `whole`: were it even; `fastest`: were all of it like the fastest of its quarters.
struct Pace {
  double whole = 0.0, fastest = 0.0;
};
Pace paceOf(const doc::PaintBand& b, double t0, double t1) noexcept {
  Pace p;
  Shown u = shownAt(b, t0);
  const Shown end = shownAt(b, t1);
  if (partsOf(b, u, end) < 0.3) return p;  // (next to nothing, however it goes there)
  for (int k = 1; k <= 4; ++k) {
    const Shown v = k == 4 ? end : shownAt(b, t0 + (t1 - t0) * k / 4);
    const double parts = partsOf(b, u, v);
    p.whole += parts;
    p.fastest = std::max(p.fastest, 4.0 * parts);
    u = v;
  }
  return p;
}

}  // namespace

bool StrokeReach::set(std::shared_ptr<const doc::PaintEq> eq, double sampleRate) {
  if (eq == nullptr || !strokes(*eq)) {
    const bool had = eq_ != nullptr;
    clear();
    return had;
  }
  if (eq_ != nullptr && rate_ == sampleRate && eq_->bands == eq->bands && eq_->oversample == eq->oversample) return false;
  eq_ = std::move(eq);
  rate_ = sampleRate;
  begin();
  return true;
}

void StrokeReach::clear() {
  eq_.reset();
  busy_ = false;
  if (!low_.empty()) ++version_;
  low_.clear();
  high_.clear();
}

void StrokeReach::begin() {
  busy_ = true;
  band_ = bend_ = 0;
  bends_.clear();
  cuts_.clear();
  part_ = parts_ = 0;
  moving_.clear();
  last_.clear();
  std::fill_n(still_.data(), kPlaces, 1.0f);
  std::fill_n(least_.data(), kPlaces, std::numeric_limits<float>::infinity());
  std::fill_n(most_.data(), kPlaces, 0.0f);
  const double rate = rate_ * eq_->oversample;
  if (turnsRate_ != rate) {
    turnsRate_ = rate;
    float* t = turns_.data();
    for (uint32_t k = 0; k < kPlaces; ++k) {
      const double hz = hzOfT(std::max(static_cast<double>(k), 0.125) / (kPlaces - 1));  // (not 0 Hz itself, where a cut leaves nothing)
      const std::complex<double> u = dsp::svfEjwMinus1(std::min(2.0 * std::numbers::pi * hz / rate, 0.999 * std::numbers::pi)), v = u * u;
      t[k] = static_cast<float>(u.real()), t[kPlaces + k] = static_cast<float>(u.imag());
      t[2 * kPlaces + k] = static_cast<float>(v.real()), t[3 * kPlaces + k] = static_cast<float>(v.imag());
    }
  }
  for (uint32_t i = 0; i < eq_->bands.size(); ++i) {
    const doc::PaintBand& b = eq_->bands[i];
    const visualizer::TickSpan acts = visualizer::bandActs(b);
    if (acts.empty()) continue;
    if (!b.frequency.lane && !b.q.lane && !b.gain.lane) times(b, {b.frequency.at(0.0), b.q.at(0.0), b.gain.at(0.0)}, still_.data());
    else moving_.push_back({i, acts.from, acts.to});
  }
}

// Where the lanes of a band bend while it acts, in order.
void StrokeReach::bendsOf(const Moving& m) {
  const doc::PaintBand& b = eq_->bands[m.band];
  bends_.clear();
  for (const doc::PaintParam* p : {&b.frequency, &b.q, &b.gain})
    if (p->lane)
      for (size_t k = 0; k < p->lane->points.size(); ++k) {
        const auto t = static_cast<double>(p->lane->points[k].tick);
        if (t < m.from || t > m.to) continue;
        bends_.push_back(t);
        if (k > 0 && p->lane->points[k - 1].tick == p->lane->points[k].tick) bends_.push_back(t - 0.01);  // (it jumps: up to here it has the other value)
      }
  std::sort(bends_.begin(), bends_.end());
  bends_.erase(std::unique(bends_.begin(), bends_.end()), bends_.end());
  if (bends_.empty()) bends_.push_back(std::isfinite(m.from) ? m.from : 0.0);  // (it stands, off 0 dB)
}

std::optional<double> StrokeReach::nextMoment() {
  for (;;) {
    if (part_ < parts_) return from_ + (to_ - from_) * part_++ / parts_;
    if (cuts_.empty() && bend_ == bends_.size()) {
      if (band_ == moving_.size()) return std::nullopt;
      bendsOf(moving_[band_++]);
      bend_ = 0;
      cuts_.push_back(bends_[bend_++]);
    }
    // From the next cut to the one after it, or to the next bend.
    from_ = cuts_.back();
    cuts_.pop_back();
    part_ = 1, parts_ = 0;
    if (cuts_.empty()) {
      if (bend_ == bends_.size()) return from_;
      cuts_.push_back(bends_[bend_++]);
    }
    to_ = cuts_.back();
    const doc::PaintBand& b = eq_->bands[moving_[band_ - 1].band];
    if (to_ - from_ <= 1.0) return from_;  // (within a tick there is nothing: it jumps there)
    if (b.type == static_cast<uint32_t>(dsp::SvfMode::Notch)) pass(b.frequency.at(from_), b.frequency.at(to_));
    if (visualizer::sameAt(b, from_, to_) && visualizer::sameAt(b, from_, 0.5 * (from_ + to_))) return from_;
    // Where it is uneven it is cut in two, and the first half again, until even parts will do.
    Pace p = paceOf(b, from_, to_);
    while (p.fastest > 2.0 && p.fastest > 1.25 * p.whole && to_ - from_ > 2.0 && cuts_.size() < 12) {
      to_ = 0.5 * (from_ + to_);
      cuts_.push_back(to_);
      p = paceOf(b, from_, to_);
    }
    parts_ = static_cast<uint32_t>(std::clamp(std::ceil(p.fastest), 2.0, static_cast<double>(kBetween)));
    return from_;
  }
}

// A Notch goes from one frequency to the other: at every place on the way there is a moment when nothing is left, whatever the others do.
void StrokeReach::pass(double hz0, double hz1) noexcept {
  const auto [a, b] = std::minmax({tOfHz(hz0) * (kPlaces - 1), tOfHz(hz1) * (kPlaces - 1)});
  for (auto k = static_cast<uint32_t>(std::ceil(a)); k < kPlaces && k <= b; ++k) least_.data()[k] = 0.0f;
}

bool StrokeReach::work(double us) {
  if (!busy_) return false;
  const auto t0 = std::chrono::steady_clock::now();
  const auto over = [&](double most) { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() >= most; };
  uint32_t done = 0;
  while (const std::optional<double> tick = nextMoment()) {
    done += moment(*tick);
    if (done < 32) continue;  // (some microseconds)
    done = 0;
    if (over(us)) return false;
  }
  if (over(0.25 * us)) return false;  // (then it is drawn anew: that and a step are too much for one frame. The next one ends here at once.)
  finish();
  return true;
}

uint32_t StrokeReach::moment(double tick) {
  at_.resize(moving_.size());
  for (size_t i = 0; i < moving_.size(); ++i) {
    const Moving& m = moving_[i];
    const doc::PaintBand& b = eq_->bands[m.band];
    at_[i] = {};
    if (tick < m.from || tick > m.to || visualizer::restsAt(b, tick)) continue;
    at_[i] = {b.frequency.at(tick), b.q.at(tick), b.gain.at(tick)};
  }
  if (at_ == last_) return 1;  // (it holds, or nothing acts: that was looked at)
  last_ = at_;
  ++worked_;
  std::copy_n(still_.data(), kPlaces, power_.data());
  uint32_t cost = 2;
  for (size_t i = 0; i < moving_.size(); ++i)
    if (at_[i].q > 0.0) cost += times(eq_->bands[moving_[i].band], at_[i], power_.data());
  for (uint32_t k = 0; k < kPlaces; k += 8) {
    const __m256 p = _mm256_load_ps(power_.data() + k);
    _mm256_store_ps(least_.data() + k, _mm256_min_ps(p, _mm256_load_ps(least_.data() + k)));
    _mm256_store_ps(most_.data() + k, _mm256_max_ps(p, _mm256_load_ps(most_.data() + k)));
  }
  return cost;
}

void StrokeReach::finish() {
  const auto db = [](float power) { return 10.0f * std::log10(std::clamp(power, 1e-18f, 1e18f)); };
  low_.resize(kPlaces);
  high_.resize(kPlaces);
  float widest = 0.0f;
  for (uint32_t k = 0; k < kPlaces; ++k) {
    low_[k] = db(least_.data()[k]);
    high_[k] = db(most_.data()[k]);
    widest = std::max(widest, high_[k] - low_[k]);
  }
  if (moving_.empty() || widest < static_cast<float>(kSame)) low_.clear(), high_.clear();
  ++version_;
  busy_ = false;
}

// power[k] *= |H|² of the band with these values at place k: designed as the EQ designs it (eq_shape.cpp has the same for the Visualizer's rows).
uint32_t StrokeReach::times(const doc::PaintBand& b, const Values& v, float* power) noexcept {
  const dsp::SvfParams p = dsp::svfParamsFromInputs(static_cast<float>(v.hz), static_cast<float>(v.q), static_cast<float>(std::pow(10.0, v.db / 20.0)),
                                                    static_cast<float>(b.type), static_cast<float>(b.stages), 0.0f, turnsRate_);
  if (dsp::svfOpen(p.mode, p.cutoffHz)) return 1;
  std::array<dsp::SvfSection, dsp::kSvfMaxStages> sections;
  const uint32_t n = dsp::svfDesign(p, sections.data());
  const float* t = turns_.data();
  for (uint32_t s = 0; s < n; ++s) {
    const dsp::SvfSectionPoly q = dsp::svfSectionPoly(dsp::svfKernelCoefs(sections[s]));
    const bool constant = q.e1 == 0.0 && q.e0 == 0.0;  // (H = n2)
    const __m256 n2 = _mm256_set1_ps(static_cast<float>(q.n2)), n1 = _mm256_set1_ps(static_cast<float>(q.n1)), n0 = _mm256_set1_ps(static_cast<float>(q.n0));
    const __m256 e1 = _mm256_set1_ps(static_cast<float>(q.e1)), e0 = _mm256_set1_ps(static_cast<float>(q.e0)), square = _mm256_mul_ps(n2, n2);
    for (uint32_t k = 0; k < kPlaces; k += 8) {
      const __m256 was = _mm256_load_ps(power + k);
      if (constant) {
        _mm256_store_ps(power + k, _mm256_mul_ps(was, square));
        continue;
      }
      const __m256 ur = _mm256_load_ps(t + k), ui = _mm256_load_ps(t + kPlaces + k), vr = _mm256_load_ps(t + 2 * kPlaces + k), vi = _mm256_load_ps(t + 3 * kPlaces + k);
      const __m256 a = _mm256_fmadd_ps(n2, vr, _mm256_fmadd_ps(n1, ur, n0)), c = _mm256_fmadd_ps(n2, vi, _mm256_mul_ps(n1, ui));
      const __m256 d = _mm256_add_ps(vr, _mm256_fmadd_ps(e1, ur, e0)), e = _mm256_fmadd_ps(e1, ui, vi);
      _mm256_store_ps(power + k, _mm256_mul_ps(was, _mm256_div_ps(_mm256_fmadd_ps(a, a, _mm256_mul_ps(c, c)), _mm256_fmadd_ps(d, d, _mm256_mul_ps(e, e)))));
    }
  }
  return n;
}

}  // namespace pq::views::panel
