#include "pq/dsp/chain_fit.h"

#include <immintrin.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <utility>

namespace pq::dsp {

namespace {
constexpr double kEase = 0.02;       // stage 1 leans on 0 dB by this much: what lasts belongs to stage 2
constexpr double kHold = 0.1;        // … and on its last value as if that much of a band had said it: where hardly anything goes in, a reverb would decide
constexpr float kUsual = 0.05f;      // how fast the usual level of a band moves
constexpr double kLean = 0.02;
constexpr float kNothing = 1e-13f;   // mean square of a band that is no sound (−130 dB)

float add8(__m256 v) noexcept {
  __m128 h = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  h = _mm_add_ps(h, _mm_movehl_ps(h, h));
  return _mm_cvtss_f32(_mm_add_ss(h, _mm_movehdup_ps(h)));
}
}  // namespace

ChainFit::ChainFit(const SourceKernel& k) {
  const double hop = SourceKernel::kHop / k.baseRate_;
  coef_ = static_cast<float>(1.0 - std::exp(-hop / kSeconds));
  const double mainHz = k.baseRate_ / SourceKernel::kFft, lowHz = k.baseRate_ / SourceKernel::kLowFactor / SourceKernel::kLowFft;
  build(main_, k.main_, mainHz, SourceKernel::kSeamLoHz, SourceColumn::kFMax, 0.5f * SourceKernel::kFft / SourceKernel::kHop);
  build(low_, k.low_, lowHz, SourceColumn::kFMin, SourceKernel::kSeamHiHz, 0.5f * SourceKernel::kLowFft * SourceKernel::kLowFactor / SourceKernel::kHop);
  seam_.assign(k.weightMain_.data(), k.weightMain_.data() + SourceColumn::kRows);
  auto rows = [](const Part& p, double binHz, std::vector<RowOf>& out) {
    out.resize(SourceColumn::kRows);
    for (uint32_t r = 0; r < SourceColumn::kRows; ++r) {
      const double bin = sourceRowHz(static_cast<float>(r) + 0.5f) / binHz;
      const auto middle = [&](size_t b) { return static_cast<double>(p.runs[b + 1].bin); };
      size_t b = 0;
      while (b + 2 < p.bands && middle(b + 1) <= bin) ++b;
      out[r] = {static_cast<uint16_t>(b), static_cast<float>(std::clamp((bin - middle(b)) / (middle(b + 1) - middle(b)), 0.0, 1.0))};
    }
  };
  rows(main_, mainHz, mainRow_);
  rows(low_, lowHz, lowRow_);
  for (Part* p : {&main_, &low_}) std::fill(p->hr.begin(), p->hr.end(), std::array<float, 2>{1.0f, 1.0f});
  hops_.resize(kHops);
}

void ChainFit::build(Part& p, const SourceKernel::Chain& c, double binHz, float loHz, float hiHz, float independentHops) {
  p.first = SourceKernel::firstBin(c);
  p.lane = SourceKernel::laneFloats(c);
  p.bins = static_cast<int32_t>(c.k1);
  p.frames = independentHops;
  // The bands' middles, on whole bins.
  std::vector<int32_t> at;
  const double wide = std::exp2(1.0 / kBandsPerOct);
  double x = std::max(1.0, static_cast<double>(loHz) / binHz);
  const double top = std::min(static_cast<double>(p.bins - 1), hiHz / binHz);
  for (; x < top; x = std::max(x * wide, x + kLeastBins)) at.push_back(static_cast<int32_t>(std::lround(x)));
  assert(at.size() >= 2 && at.size() <= kMostBands);
  p.bands = static_cast<uint32_t>(at.size());
  // Runs: from the lanes' first bin to the first middle, between two middles, from the last one to the lanes' end.
  std::vector<int32_t> ends{p.first};
  ends.insert(ends.end(), at.begin(), at.end());
  ends.push_back(p.first + static_cast<int32_t>(p.lane));
  p.runs.clear();
  uint32_t eights = 0;
  for (size_t i = 0; i + 1 < ends.size(); ++i) {
    const auto n = static_cast<uint32_t>((ends[i + 1] - ends[i] + 7) / 8);
    p.runs.push_back({ends[i], 8 * eights, n});
    eights += n;
  }
  p.up = AlignedBuffer<float>(size_t{8} * eights);
  p.in = AlignedBuffer<float>(size_t{8} * eights);
  std::vector<double> sum(p.bands), square(p.bands);
  for (size_t i = 0; i < p.runs.size(); ++i) {
    const Run& r = p.runs[i];
    const int32_t end = ends[i + 1];
    for (uint32_t j = 0; j < 8 * r.n; ++j) {
      const int32_t k = r.bin + static_cast<int32_t>(j);
      const float up = i == 0 ? 1.0f : i + 1 == p.runs.size() ? 0.0f : std::min(1.0f, static_cast<float>(k - r.bin) / static_cast<float>(end - r.bin));
      p.up[r.at + j] = up;
      const bool in = k < end && k >= static_cast<int32_t>(c.k0) && k < p.bins;
      p.in[r.at + j] = in ? 1.0f : 0.0f;
      if (!in) continue;
      if (i < p.bands) sum[i] += up, square[i] += double{up} * up;
      if (i > 0) sum[i - 1] += 1.0 - up, square[i - 1] += (1.0 - up) * (1.0 - up);
    }
  }
  for (uint32_t b = 0; b < p.bands; ++b) p.sure.push_back(static_cast<float>(sum[b] * sum[b] / std::max(square[b], 1e-9) / 1.5));  // (a Hann window's neighbours are alike)
  p.up1.resize(p.bands), p.xx.resize(p.bands), p.xn.resize(p.bands), p.xr.resize(p.bands), p.xi.resize(p.bands), p.hr.resize(p.bands), p.hi.resize(p.bands), p.usual.resize(p.bands), p.now.resize(p.bands);
}

void ChainFit::restart() noexcept {
  for (Part* p : {&main_, &low_}) {
    for (auto* v : {&p->xx, &p->xn, &p->xr, &p->xi}) std::fill(v->begin(), v->end(), std::array<double, 2>{});
    std::fill(p->usual.begin(), p->usual.end(), 0.0f);
    p->heard = 0.0;
    p->g = 1.0f;
  }
  for (Hop& h : hops_) h.centre = -1e300;
}

// Of the Hann-windowed bins (× 4: only ratios matter), left and right: the normal equations of a G that is a straight line from
// each band's middle to the next: Σ |x|² tent², Σ |x|² tent · next tent, Σ y conj x · tent.
void ChainFit::cross(Part& p, const float* x, const float* y) noexcept {
  for (auto& v : p.now) v.fill(0.0f);
  const __m256 two = _mm256_set1_ps(2.0f);
  const size_t n = p.lane;
  const auto hann = [&](const float* v) noexcept { return _mm256_fmsub_ps(two, _mm256_loadu_ps(v), _mm256_add_ps(_mm256_loadu_ps(v - 1), _mm256_loadu_ps(v + 1))); };
  for (size_t i = 0; i < p.runs.size(); ++i) {
    const Run& r = p.runs[i];
    __m256 all[6], upper[6], square[2] = {_mm256_setzero_ps(), _mm256_setzero_ps()};
    for (int j = 0; j < 6; ++j) all[j] = upper[j] = _mm256_setzero_ps();
    for (uint32_t e = 0; e < 8 * r.n; e += 8) {
      const __m256 in = _mm256_load_ps(p.in.data() + r.at + e);
      if (_mm256_testz_ps(_mm256_cmp_ps(in, _mm256_setzero_ps(), _CMP_NEQ_OQ), _mm256_cmp_ps(in, _mm256_setzero_ps(), _CMP_NEQ_OQ))) continue;
      const auto at = static_cast<ptrdiff_t>(r.bin - p.first) + static_cast<ptrdiff_t>(e);
      // P = L + iR, Q = L − iR: 2 L = P + Q, 2 i R = P − Q (the factor is in x and in y alike).
      const float *a = x + at, *b = y + at;
      const __m256 xpr = hann(a), xpi = hann(a + n), xqr = hann(a + 2 * n), xqi = hann(a + 3 * n);
      const __m256 ypr = hann(b), ypi = hann(b + n), yqr = hann(b + 2 * n), yqi = hann(b + 3 * n);
      const __m256 xlr = _mm256_add_ps(xpr, xqr), xli = _mm256_add_ps(xpi, xqi), xrr = _mm256_sub_ps(xpr, xqr), xri = _mm256_sub_ps(xpi, xqi);
      const __m256 ylr = _mm256_add_ps(ypr, yqr), yli = _mm256_add_ps(ypi, yqi), yrr = _mm256_sub_ps(ypr, yqr), yri = _mm256_sub_ps(ypi, yqi);
      const __m256 v[6] = {_mm256_fmadd_ps(xlr, xlr, _mm256_mul_ps(xli, xli)), _mm256_fmadd_ps(xrr, xrr, _mm256_mul_ps(xri, xri)),
                           _mm256_fmadd_ps(ylr, xlr, _mm256_mul_ps(yli, xli)), _mm256_fmadd_ps(yrr, xrr, _mm256_mul_ps(yri, xri)),
                           _mm256_fmsub_ps(yli, xlr, _mm256_mul_ps(ylr, xli)), _mm256_fmsub_ps(yri, xrr, _mm256_mul_ps(yrr, xri))};
      const __m256 up = _mm256_load_ps(p.up.data() + r.at + e);
      for (int j = 0; j < 6; ++j) {
        const __m256 w = _mm256_mul_ps(v[j], in);
        all[j] = _mm256_add_ps(all[j], w);
        upper[j] = _mm256_fmadd_ps(w, up, upper[j]);
        if (j < 2) square[j] = _mm256_fmadd_ps(_mm256_mul_ps(w, up), up, square[j]);
      }
    }
    for (size_t j = 0; j < 6; ++j) {
      const float u = add8(upper[j]), a = add8(all[j]);
      if (j < 2) {
        const float uu = add8(square[j]);
        if (i < p.bands) p.now[i][j] += uu;
        if (i > 0) p.now[i - 1][j] += a - 2.0f * u + uu;
        if (i > 0 && i < p.bands) p.now[i - 1][6 + j] = u - uu;
        continue;
      }
      if (i < p.bands) p.now[i][j] += u;
      if (i > 0) p.now[i - 1][j] += a - u;
    }
  }
}

// The one gain of this hop: least squares of y against H x over all bands, each weighed by how loud it usually is.
void ChainFit::fast(Part& p) noexcept {
  const double last = p.g;
  p.g = 1.0f;
  if (p.heard == 0.0) return;  // H is not known yet: stage 2 takes all of it
  float most = 0.0f;
  for (const float u : p.usual) most = std::max(most, u);
  double num = 0.0, den = 0.0;
  for (uint32_t b = 0; b < p.bands; ++b) {
    const auto& v = p.now[b];
    const double w = 1.0 / (double{p.usual[b]} + 1e-3 * most + v[0] + v[1] + kNothing);
    for (size_t c = 0; c < 2; ++c) {
      const double re = p.hr[b][c], im = p.hi[b][c];
      num += w * (re * v[2 + c] + im * v[4 + c]);
      den += w * (re * re + im * im) * v[c];
      if (b + 1 < p.bands) den += w * (re * p.hr[b + 1][c] + im * p.hi[b + 1][c]) * v[6 + c];
      if (b > 0) den += w * (re * p.hr[b - 1][c] + im * p.hi[b - 1][c]) * p.now[b - 1][6 + c];
    }
  }
  p.g = static_cast<float>(std::pow(std::clamp((num + kHold * last) / (den + kHold), 1e-4, 16.0), 1.0 - kEase));
}

void ChainFit::slow(Part& p) noexcept {
  const double g = p.g, a = coef_, keep = 1.0 - a, gg = g * g;
  p.heard = p.heard * keep + a;
  const size_t n = p.bands;
  for (size_t b = 0; b < n; ++b) {
    const auto& v = p.now[b];
    for (size_t c = 0; c < 2; ++c) {
      p.xx[b][c] = keep * p.xx[b][c] + a * gg * v[c];
      p.xn[b][c] = keep * p.xn[b][c] + a * gg * v[6 + c];
      p.xr[b][c] = keep * p.xr[b][c] + a * g * v[2 + c];
      p.xi[b][c] = keep * p.xi[b][c] + a * g * v[4 + c];
    }
    p.usual[b] += kUsual * (v[0] + v[1] - p.usual[b]);
  }
  // Tridiagonal, one sweep up and one down. Each value leans a little on its last one: where one partial is all a band has, only
  // the line's height at that place is known, and where there is nothing it stays what it was.
  const double lean0 = 1e-6 + kLean * p.heard;
  for (size_t c = 0; c < 2; ++c) {
    double upper = 0.0, r = 0.0, i = 0.0;
    for (size_t b = 0; b < n; ++b) {
      const double lean = lean0 * p.xx[b][c] + kNothing, below = b > 0 ? p.xn[b - 1][c] : 0.0;
      const double per = 1.0 / (p.xx[b][c] + lean - below * upper);
      r = (p.xr[b][c] + lean * p.hr[b][c] - below * r) * per, i = (p.xi[b][c] + lean * p.hi[b][c] - below * i) * per;
      upper = b + 1 < n ? p.xn[b][c] * per : 0.0;
      p.up1[b] = upper, p.hr[b][c] = static_cast<float>(r), p.hi[b][c] = static_cast<float>(i);
    }
    for (size_t b = n - 1; b-- > 0;) {
      p.hr[b][c] -= static_cast<float>(p.up1[b] * p.hr[b + 1][c]);
      p.hi[b][c] -= static_cast<float>(p.up1[b] * p.hi[b + 1][c]);
    }
  }
}

// e = y − g H x, by bin, of the unwindowed lanes (H is smooth, so the window's three lines see one value of it).
void ChainFit::rest(const Part& p, const float* x, const float* y, float* e) const noexcept {
  const size_t n = p.lane;
  const float g = p.g;
  // Independent hops so far; put right for how much of the added sound the fit took with it.
  const float a = coef_, hops = static_cast<float>(p.heard / (2.0 - p.heard) * (2.0 - a) / a), windows = std::max(1.0f, hops / p.frames);
  const auto right = [&](uint32_t b) {
    const float m = p.sure[b] * windows, u = std::clamp((m - 0.5f * kSure) / (0.5f * kSure), 0.0f, 1.0f);
    return u * std::sqrt(m / std::max(m - 1.0f, 1.0f));
  };
  for (size_t i = 0; i < p.runs.size(); ++i) {
    const Run& r = p.runs[i];
    const auto lo = static_cast<uint32_t>(i > 0 ? i - 1 : 0), hi = std::min(static_cast<uint32_t>(i), p.bands - 1);
    // S = (G left + G right) / 2, D = (G left − G right) / 2: E_P = Y_P − S X_P − D X_Q, E_Q = Y_Q − D X_P − S X_Q.
    const auto of = [&](uint32_t b, float (&v)[5]) {
      v[0] = 0.5f * g * (p.hr[b][0] + p.hr[b][1]), v[1] = 0.5f * g * (p.hi[b][0] + p.hi[b][1]);
      v[2] = 0.5f * g * (p.hr[b][0] - p.hr[b][1]), v[3] = 0.5f * g * (p.hi[b][0] - p.hi[b][1]);
      v[4] = right(b);
    };
    float from[5], to[5];
    of(lo, from), of(hi, to);
    __m256 base[5], more[5];
    for (int j = 0; j < 5; ++j) base[j] = _mm256_set1_ps(from[j]), more[j] = _mm256_set1_ps(to[j] - from[j]);
    const auto at0 = static_cast<size_t>(r.bin - p.first);
    for (uint32_t k = 0; k < 8 * r.n; k += 8) {
      const size_t at = at0 + k;
      if (at + 8 > n) {  // (the last eight of the lanes: a run that does not end on one)
        for (size_t q = at; q < n; ++q) {
          const float up = p.up[r.at + k + (q - at)];
          float v[5];
          for (int j = 0; j < 5; ++j) v[j] = from[j] + up * (to[j] - from[j]);
          const float ar = x[q], ai = x[q + n], br = x[q + 2 * n], bi = x[q + 3 * n];
          e[q] = v[4] * (y[q] - (v[0] * ar - v[1] * ai + v[2] * br - v[3] * bi));
          e[q + n] = v[4] * (y[q + n] - (v[0] * ai + v[1] * ar + v[2] * bi + v[3] * br));
          e[q + 2 * n] = v[4] * (y[q + 2 * n] - (v[2] * ar - v[3] * ai + v[0] * br - v[1] * bi));
          e[q + 3 * n] = v[4] * (y[q + 3 * n] - (v[2] * ai + v[3] * ar + v[0] * bi + v[1] * br));
        }
        break;
      }
      const __m256 up = _mm256_load_ps(p.up.data() + r.at + k);
      __m256 v[5];
      for (int j = 0; j < 5; ++j) v[j] = _mm256_fmadd_ps(up, more[j], base[j]);
      const __m256 ar = _mm256_loadu_ps(x + at), ai = _mm256_loadu_ps(x + at + n), br = _mm256_loadu_ps(x + at + 2 * n), bi = _mm256_loadu_ps(x + at + 3 * n);
      const auto put = [&](size_t lane, __m256 s) noexcept { _mm256_storeu_ps(e + at + lane * n, _mm256_mul_ps(v[4], _mm256_sub_ps(_mm256_loadu_ps(y + at + lane * n), s))); };
      put(0, _mm256_fmadd_ps(v[0], ar, _mm256_fnmadd_ps(v[1], ai, _mm256_fmsub_ps(v[2], br, _mm256_mul_ps(v[3], bi)))));
      put(1, _mm256_fmadd_ps(v[0], ai, _mm256_fmadd_ps(v[1], ar, _mm256_fmadd_ps(v[2], bi, _mm256_mul_ps(v[3], br)))));
      put(2, _mm256_fmadd_ps(v[2], ar, _mm256_fnmadd_ps(v[3], ai, _mm256_fmsub_ps(v[0], br, _mm256_mul_ps(v[1], bi)))));
      put(3, _mm256_fmadd_ps(v[2], ai, _mm256_fmadd_ps(v[3], ar, _mm256_fmadd_ps(v[0], bi, _mm256_mul_ps(v[1], br)))));
    }
  }
}

void ChainFit::step(const SourceSpectra& before, const SourceSpectra& after, SourceSpectra& added, float* gain) {
  added.centre = after.centre;
  added.main = after.main, added.low = after.low;
  const bool main = before.main && after.main, low = before.low && after.low;
  if (main) cross(main_, before.mainLanes.data(), after.mainLanes.data()), fast(main_), slow(main_);
  if (low) cross(low_, before.lowLanes.data(), after.lowLanes.data()), fast(low_), slow(low_);
  // Something goes in and nothing at all comes out (muted, a fader at the bottom): that is a gain too, until something comes again.
  if (before.main && !after.main) main_.g = 0.0f;
  if (before.low && !after.low) low_.g = 0.0f;
  note(after.centre, main, low);
  const auto left = [&](const Part& p, bool both, bool any, const AlignedBuffer<float>& x, const AlignedBuffer<float>& y, AlignedBuffer<float>& e) {
    if (!any) return;
    if (e.size() != y.size()) e = AlignedBuffer<float>(y.size());
    if (both) rest(p, x.data(), y.data(), e.data());
    else std::memcpy(e.data(), y.data(), sizeof(float) * y.size());  // nothing went in: all of it was added
  };
  left(main_, main, after.main, before.mainLanes, after.mainLanes, added.mainLanes);
  left(low_, low, after.low, before.lowLanes, after.lowLanes, added.lowLanes);
  // |G|² by row: both channels by how loud they were, the two windows by their seam.
  std::array<std::array<float, 5>, kMostBands> of[2];
  for (const Part* p : {&main_, &low_})
    for (uint32_t b = 0; b < p->bands; ++b) {
      const double all = p->xx[b][0] + p->xx[b][1];
      of[p == &low_][b] = {p->g * p->hr[b][0], p->g * p->hi[b][0], p->g * p->hr[b][1], p->g * p->hi[b][1], all > kNothing ? static_cast<float>(p->xx[b][0] / all) : 0.5f};
    }
  const auto power = [](const std::array<std::array<float, 5>, kMostBands>& v, RowOf r) {
    float x[5];
    for (size_t j = 0; j < 5; ++j) x[j] = v[r.band][j] + r.up * (v[r.band + 1u][j] - v[r.band][j]);
    return x[4] * (x[0] * x[0] + x[1] * x[1]) + (1.0f - x[4]) * (x[2] * x[2] + x[3] * x[3]);
  };
  for (uint32_t r = 0; r < SourceColumn::kRows; ++r) {
    const float u = seam_[r] > 0.0f ? power(of[0], mainRow_[r]) : 0.0f, v = seam_[r] < 1.0f ? power(of[1], lowRow_[r]) : 0.0f;
    gain[r] = v + seam_[r] * (u - v);
  }
}

// How this hop's gain bends and what it was.
void ChainFit::note(double centre, bool main, bool low) noexcept {
  Hop& h = hops_[hop_];
  hop_ = (hop_ + 1) % kHops;
  h.centre = centre;
  for (size_t w = 0; w < 2; ++w) {
    const Part& p = w == 0 ? main_ : low_;
    h.g[w] = std::log(std::max(p.g, 1e-4f)), h.energy[w] = 0.0f;
    if (w == 0 ? main : low)
      for (uint32_t b = 0; b < p.bands; ++b) h.energy[w] += p.g * p.g * (p.now[b][0] + p.now[b][1]);
    const auto size = [&](size_t b) { return p.hr[b][0] * p.hr[b][0] + p.hi[b][0] * p.hi[b][0] + p.hr[b][1] * p.hr[b][1] + p.hi[b][1] * p.hi[b][1]; };
    for (size_t b = 1; b + 1 < p.bands; ++b) {
      float d = 0.0f;
      for (size_t c = 0; c < 2; ++c) {
        const float re = p.hr[b - 1][c] - 2.0f * p.hr[b][c] + p.hr[b + 1][c], im = p.hi[b - 1][c] - 2.0f * p.hi[b][c] + p.hi[b + 1][c];
        d += re * re + im * im;
      }
      h.bend[w][b] = d / std::max(std::max(size(b - 1), size(b)), std::max(size(b + 1), 1e-12f));
    }
    h.bend[w][0] = h.bend[w][1], h.bend[w][p.bands - 1] = h.bend[w][p.bands - 2];
  }
}

// The variance of ln g over the hops a window holds, each by its energy: the largest one of either window's, and of the short
// one's by the energy of the long one, which hears a kick that the short one's bands do not have.
float ChainFit::moved(double centre) const noexcept {
  constexpr double kReach = 4.5 * SourceKernel::kHop;
  float most = 0.0f;
  for (const auto [w, by] : {std::pair{0, 0}, std::pair{1, 1}, std::pair{0, 1}}) {
    float all = 1e-12f, mean = 0.0f, square = 0.0f;
    for (const Hop& h : hops_)
      if (std::fabs(h.centre - centre) < kReach) all += h.energy[by], mean += h.energy[by] * h.g[w];
    mean /= all;
    for (const Hop& h : hops_)
      if (std::fabs(h.centre - centre) < kReach) square += h.energy[by] * (h.g[w] - mean) * (h.g[w] - mean);
    most = std::max(most, square / all);
  }
  return most;
}

void ChainFit::settle(const float* after, SourceColumn& added) const noexcept {
  constexpr uint32_t n = SourceColumn::kRows, kAround = 6;
  const Hop* h = &hops_[0];
  for (const Hop& q : hops_)
    if (std::fabs(q.centre - added.centre) < std::fabs(h->centre - added.centre)) h = &q;
  // Sums over the third of an octave around each row.
  alignas(32) std::array<float, n + 2 * kAround + 8> y{}, e{};
  std::memcpy(y.data() + kAround, after, sizeof(float) * n);
  std::memcpy(e.data() + kAround, added.power.data(), sizeof(float) * n);
  alignas(32) std::array<float, n> ref, rest;
  for (uint32_t r = 0; r < n; r += 8) {
    __m256 a = _mm256_loadu_ps(y.data() + r), b = _mm256_loadu_ps(e.data() + r);
    for (uint32_t k = 1; k <= 2 * kAround; ++k) a = _mm256_add_ps(a, _mm256_loadu_ps(y.data() + r + k)), b = _mm256_add_ps(b, _mm256_loadu_ps(e.data() + r + k));
    _mm256_store_ps(rest.data() + r, b);
    _mm256_store_ps(ref.data() + r, _mm256_max_ps(_mm256_sub_ps(a, b), _mm256_setzero_ps()));  // what was predicted
  }
  // A gain that bends errs where the sound is, one that moves beside it too.
  alignas(32) std::array<float, n> near = ref;
  static const float kOct = std::log2(sourceRowHz(1.0f) / sourceRowHz(0.0f)), kFall = std::pow(10.0f, -0.1f * kSkirt * kOct), kSteep = std::pow(10.0f, -0.1f * kNearSkirt * kOct);  // lint-static-ok: only the Visualizer's own thread calls this
  for (uint32_t r = 1; r < n; ++r) ref[r] = std::max(ref[r], kFall * ref[r - 1]), near[r] = std::max(near[r], kSteep * near[r - 1]);
  for (uint32_t r = n - 1; r-- > 0;) ref[r] = std::max(ref[r], kFall * ref[r + 1]), near[r] = std::max(near[r], kSteep * near[r + 1]);
  static const float kLeast = std::pow(10.0f, 0.1f * kLeastError), kMost = std::pow(10.0f, 0.1f * kMostError), kOfBend = std::pow(10.0f, 0.1f * kBend), kOfMove = std::pow(10.0f, 0.1f * kMove);  // lint-static-ok: only the Visualizer's own thread calls this
  constexpr float kDbOfOct = 3.0103f;
  const float still = kLeast + kOfMove * moved(added.centre);
  const auto bend = [](const std::array<float, kMostBands>& v, RowOf r) { return v[r.band] + r.up * (v[r.band + 1u] - v[r.band]); };
  for (uint32_t r = 0; r < n; ++r) {
    const float u = bend(h->bend[0], mainRow_[r]), v = bend(h->bend[1], lowRow_[r]);
    const float error = std::min(ref[r] * still + near[r] * kOfBend * (v + seam_[r] * (u - v)), kMost * ref[r]) + 1e-13f;
    float part = 1.0f;
    if (rest[r] <= error) part = 0.0f;
    else if (const float over = rest[r] / error; over < 16.0f) {
      const float t = std::min(kDbOfOct / kOpen * std::log2(over), 1.0f);
      part = t * t * (3.0f - 2.0f * t);
    }
    added.power[r] *= part, added.side[r] *= part;
  }
}

}  // namespace pq::dsp
