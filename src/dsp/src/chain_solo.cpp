#include "pq/dsp/chain_solo.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <utility>

#include "pq/dsp/chain_fit.h"

namespace pq::dsp {

namespace {
constexpr double kEase = 0.02, kHold = 0.1;  // the gain of a hop leans on 0 dB and on its last value, as chain_fit.cpp has it
constexpr double kNoWord = 0.5, kFullWord = 0.9;  // how alike a band is that has no say in the gain of a hop, and one that has all of it
constexpr double kPhaseSeconds = 3.0, kLeastAlike = 0.9, kAlike = 0.98;  // whose phase is followed, and over how long (ChainSolo::turn)
constexpr float kUsual = 0.05f;              // how fast the usual level of a band moves
constexpr float kNothing = 1e-8f;            // Σ |x|² of a band that is no sound (under -130 dB of a full tone)
constexpr double kFullSay = 50.0, kNoSay = 70.0;  // dB under the loudest band: down to there a band has its full say in the gain, from there on none
constexpr double kLeastBins = 3.0, kMostBins = 32.0;  // from the middle of a band to the next one's

float add8(__m256 v) noexcept {
  __m128 h = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  h = _mm_add_ps(h, _mm_movehl_ps(h, h));
  return _mm_cvtss_f32(_mm_add_ss(h, _mm_movehdup_ps(h)));
}
__m256 turned(const float* p) noexcept { return _mm256_permutevar8x32_ps(_mm256_loadu_ps(p), _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0)); }
// The first n lanes (1 … 8).
__m256i firstLanes(uint32_t n) noexcept { return _mm256_cmpgt_epi32(_mm256_set1_epi32(static_cast<int>(n)), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7)); }
}  // namespace

ChainSolo::ChainSolo(double sampleRate) {
  const auto over = [&](double seconds) { return 1.0 - std::exp(-static_cast<double>(kHop) / (std::max(sampleRate, 1.0) * seconds)); };
  coef_ = over(ChainFit::kSeconds), slow_ = over(kPhaseSeconds);
  for (uint32_t i = 0; i < kFrame; ++i)
    window_.data()[2 * i] = window_.data()[2 * i + 1] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / kFrame));
  const double binHz = sampleRate / kFrame, wide = std::exp2(1.0 / 3.0), top = std::min(20000.0 / binHz, kBins - 1.0);
  edge_.push_back(1);
  for (double x = std::max(1.0, 30.0 / binHz); x < top && edge_.size() <= kMostBands; x = std::max(std::min(x * wide, x + kMostBins), x + kLeastBins))
    if (const auto k = static_cast<uint32_t>(std::lround(x)); k > edge_.back() || edge_.size() == 1) edge_.push_back(k);
  bands_ = static_cast<uint32_t>(edge_.size()) - 1;
  for (uint32_t b = 0; b < bands_; ++b) {  // (the middle of band b is edge_[b + 1])
    const double at = edge_[b + 1], below = b > 0 ? edge_[b] : at / wide, above = b + 1 < bands_ ? edge_[b + 2] : at * at / below;
    octaves_[b] = 0.5 * std::log2(above / below);
  }
  edge_.push_back(kBins);
  for (uint32_t i = 0; i < edge_.size() - 1; ++i)  // run i: below band i, above band i - 1
    for (uint32_t k = edge_[i]; k < edge_[i + 1]; ++k)
      up_.data()[k] = i == 0 ? 1.0f : i == bands_ ? 0.0f : static_cast<float>(k - edge_[i]) / static_cast<float>(edge_[i + 1] - edge_[i]);
}

void ChainSolo::restart() noexcept {
  for (AlignedBuffer<float>* b : {&before_, &after_, &sum_}) std::fill(b->data(), b->data() + b->size(), 0.0f);
  band_.fill({});
  heard_ = 0.0;
  now_ = 1.0f;
  g_ = {1.0f, 1.0f};
  missing_ = kFrame / kHop - 1;
}

// The new frames behind the last ones.
void ChainSolo::take(AlignedBuffer<float>& last, const float* const in[2]) noexcept {
  float* const b = last.data();
  std::memmove(b, b + 2 * kHop, sizeof(float) * 2 * (kFrame - kHop));
  float* const fresh = b + 2 * (kFrame - kHop);
  for (uint32_t i = 0; i < kHop; ++i) fresh[2 * i] = in[0][i], fresh[2 * i + 1] = in[1][i];
}

// Windowed, transformed as L + iR and taken apart: X(k) + conj X(n - k) = 2 L(k), and X(k) - conj X(n - k) = 2i R(k).
void ChainSolo::spectrum(const AlignedBuffer<float>& last, Lanes& out) noexcept {
  const float* const b = last.data();
  for (uint32_t i = 0; i < 2 * kFrame; i += 8) _mm256_store_ps(z_.data() + i, _mm256_mul_ps(_mm256_load_ps(b + i), _mm256_load_ps(window_.data() + i)));
  fft_.forward(z_.data(), re_.data(), im_.data());
  const float *re = re_.data(), *im = im_.data();
  const __m256 half = _mm256_set1_ps(0.5f);
  const auto eight = [&](uint32_t k) noexcept {
    const __m256 pr = _mm256_loadu_ps(re + k), pi = _mm256_loadu_ps(im + k), mr = turned(re + kFrame - k - 7), mi = turned(im + kFrame - k - 7);
    _mm256_storeu_ps(out.at(0) + k, _mm256_mul_ps(half, _mm256_add_ps(pr, mr)));
    _mm256_storeu_ps(out.at(1) + k, _mm256_mul_ps(half, _mm256_sub_ps(pi, mi)));
    _mm256_storeu_ps(out.at(2) + k, _mm256_mul_ps(half, _mm256_add_ps(pi, mi)));
    _mm256_storeu_ps(out.at(3) + k, _mm256_mul_ps(half, _mm256_sub_ps(mr, pr)));
  };
  for (uint32_t k = 1; k + 8 <= kBins; k += 8) eight(k);
  eight(kBins - 8);
  out.at(0)[0] = re[0], out.at(1)[0] = 0.0f, out.at(2)[0] = im[0], out.at(3)[0] = 0.0f;
  out.top[0] = re[kBins], out.top[1] = im[kBins];
}

// Σ |x|², Σ |y|² and Σ y · conj x of every band: a bin counts for the two bands it lies between, by how near it is to each.
void ChainSolo::cross() noexcept {
  for (uint32_t b = 0; b < bands_; ++b) band_[b].xx = band_[b].yy = band_[b].re = band_[b].im = {};
  for (uint32_t i = 0; i <= bands_; ++i) {
    __m256 all[8], upper[8];
    for (int j = 0; j < 8; ++j) all[j] = upper[j] = _mm256_setzero_ps();
    for (uint32_t k = edge_[i], end = edge_[i + 1]; k < end; k += 8) {
      const __m256i some = firstLanes(std::min(end - k, 8u));
      const __m256 up = _mm256_maskload_ps(up_.data() + k, some);
      for (uint32_t c = 0; c < 2; ++c) {
        const __m256 xr = _mm256_maskload_ps(x_.at(2 * c) + k, some), xi = _mm256_maskload_ps(x_.at(2 * c + 1) + k, some);
        const __m256 yr = _mm256_maskload_ps(y_.at(2 * c) + k, some), yi = _mm256_maskload_ps(y_.at(2 * c + 1) + k, some);
        const __m256 v[4] = {_mm256_fmadd_ps(xr, xr, _mm256_mul_ps(xi, xi)), _mm256_fmadd_ps(yr, xr, _mm256_mul_ps(yi, xi)), _mm256_fmsub_ps(yi, xr, _mm256_mul_ps(yr, xi)),
                             _mm256_fmadd_ps(yr, yr, _mm256_mul_ps(yi, yi))};
        for (uint32_t j = 0; j < 4; ++j) {
          all[2 * j + c] = _mm256_add_ps(all[2 * j + c], v[j]);
          upper[2 * j + c] = _mm256_fmadd_ps(v[j], up, upper[2 * j + c]);
        }
      }
    }
    for (uint32_t c = 0; c < 2; ++c) {
      const float u[4] = {add8(upper[c]), add8(upper[2 + c]), add8(upper[4 + c]), add8(upper[6 + c])}, a[4] = {add8(all[c]), add8(all[2 + c]), add8(all[4 + c]), add8(all[6 + c])};
      if (i < bands_) band_[i].xx[c] += u[0], band_[i].re[c] += u[1], band_[i].im[c] += u[2], band_[i].yy[c] += u[3];
      if (i > 0) band_[i - 1].xx[c] += a[0] - u[0], band_[i - 1].re[c] += a[1] - u[1], band_[i - 1].im[c] += a[2] - u[2], band_[i - 1].yy[c] += a[3] - u[3];
    }
  }
}

// The gain of this hop against what the bands usually go through (least squares, every band weighed by how loud it usually is, if it is
// alike: what a band has that did not go in says nothing about the gain, and beside a tone that the chain adds, the bands that only
// have the foot of the member's own pulled this gain down and the slow one up, until they no longer met), then the averages without it.
// False: something is no number.
bool ChainSolo::learn() noexcept {
  double all = 0.0;
  float most = 0.0f;
  for (uint32_t b = 0; b < bands_; ++b) {
    const Band& v = band_[b];
    for (uint32_t c = 0; c < 2; ++c) all += double{v.xx[c]} + v.yy[c] + std::fabs(v.re[c]) + std::fabs(v.im[c]);
    most = std::max(most, v.usual);
  }
  if (!(all < 1e30)) return false;
  const double last = now_;
  now_ = 1.0f;
  if (heard_ > 0.0) {
    double num = 0.0, den = 0.0;
    for (uint32_t b = 0; b < bands_; ++b) {
      const Band& v = band_[b];
      const double one = 1.0 / (double{v.usual} + 1e-3 * most + v.xx[0] + v.xx[1] + kNothing);
      for (uint32_t c = 0; c < 2; ++c) {
        const double w = one * std::clamp((v.alike[c] - kNoWord) / (kFullWord - kNoWord), 0.0, 1.0);
        num += w * (v.hr[c] * v.re[c] + v.hi[c] * v.im[c]);
        den += w * (v.hr[c] * v.hr[c] + v.hi[c] * v.hi[c]) * v.xx[c];
      }
    }
    now_ = static_cast<float>(std::pow(std::clamp((num + kHold * last) / (den + kHold), 1e-4, 16.0), 1.0 - kEase));
  }
  const double a = coef_, keep = 1.0 - a, g = now_;
  heard_ = heard_ * keep + a;
  for (uint32_t b = 0; b < bands_; ++b) {
    Band& v = band_[b];
    for (uint32_t c = 0; c < 2; ++c) {
      v.sxx[c] = keep * v.sxx[c] + a * g * g * v.xx[c];
      v.sre[c] = keep * v.sre[c] + a * g * v.re[c];
      v.sim[c] = keep * v.sim[c] + a * g * v.im[c];
      if (v.sxx[c] <= kNothing * heard_) continue;  // (what it was)
      v.hr[c] = v.sre[c] / v.sxx[c], v.hi[c] = v.sim[c] / v.sxx[c];
    }
    v.usual += kUsual * (v.xx[0] + v.xx[1] - v.usual);
  }
  turn();
  return true;
}

// The phase of the bands. Of an all-pass (an oversampled device, a part of a frame of latency) y is x, turned: all of it is alike, and
// that phase is taken out. What a reverb or an echo adds is alike only in part, and taking that part for a phase would take it out of
// what is added: there the phase stays as it is. Averaged for long: a quiet reverb changes the sum little, but as much as it is itself.
void ChainSolo::turn() noexcept {
  const double a = slow_, keep = 1.0 - a, g = now_;
  for (uint32_t c = 0; c < 2; ++c) {
    double way = 0.0;
    for (uint32_t b = 0; b < bands_; ++b) {
      Band& v = band_[b];
      v.pxx[c] = keep * v.pxx[c] + a * g * g * v.xx[c], v.pyy[c] = keep * v.pyy[c] + a * v.yy[c];
      v.pre[c] = keep * v.pre[c] + a * g * v.re[c], v.pim[c] = keep * v.pim[c] + a * g * v.im[c];
      way += v.pre[c];
    }
    const double sign = way < 0.0 ? -1.0 : 1.0;  // (a turned polarity)
    for (uint32_t b = 0; b < bands_; ++b) {
      Band& v = band_[b];
      const double p = v.pre[c] * v.pre[c] + v.pim[c] * v.pim[c], all = v.pxx[c] * v.pyy[c];
      if (!(p > 1e-30) || !(all > 0.0)) {  // (the phase: what it was)
        v.alike[c] = 0.0;
        continue;
      }
      v.alike[c] = std::min(p / all, 1.0);
      const double s = std::clamp((v.alike[c] - kLeastAlike) / (kAlike - kLeastAlike), 0.0, 1.0), w = s * s * (3.0 - 2.0 * s), h = 1.0 / std::sqrt(p);
      const double r = sign * (1.0 - w) + w * h * v.pre[c], i = w * h * v.pim[c], one = std::sqrt(r * r + i * i);
      if (one > 1e-3) v.ur[c] = static_cast<float>(r / one), v.ui[c] = static_cast<float>(i / one);
    }
  }
}

// The weighted median of a channel's bands, going evenly from one to the next (no step when their weights move). Not by how loud they
// are: in most music the bass is, and a shelf that lifts it would be taken for the volume, so the rest would be heard turned down.
// A band that a drive filled with harmonics, or that is only noise, has a gain that means nothing: it is not alike, or far below the
// loudest, so it has no say.
void ChainSolo::middle(uint32_t c) noexcept {
  std::array<std::pair<double, double>, kMostBands> v;  // gain, weight
  uint32_t n = 0;
  double all = 0.0, loudest = 0.0;
  for (uint32_t b = 0; b < bands_; ++b) loudest = std::max(loudest, band_[b].sxx[c]);
  for (uint32_t b = 0; b < bands_; ++b) {
    const Band& x = band_[b];
    if (x.sxx[c] <= kNothing * heard_) continue;
    const double w = octaves_[b] * x.alike[c] * std::clamp((10.0 * std::log10(x.sxx[c] / loudest) + kNoSay) / (kNoSay - kFullSay), 0.0, 1.0);
    std::pair<double, double> now{std::sqrt(x.hr[c] * x.hr[c] + x.hi[c] * x.hi[c]), w};
    uint32_t i = n++;
    for (; i > 0 && v[i - 1].first > now.first; --i) v[i] = v[i - 1];
    v[i] = now;
    all += w;
  }
  if (n == 0) return;
  double at = 0.0, before = 0.0, value = v[0].first;
  for (uint32_t i = 0; i < n; ++i) {
    const double mid = at + 0.5 * v[i].second;
    if (mid >= 0.5 * all) {
      value = i == 0 ? v[0].first : v[i - 1].first + (v[i].first - v[i - 1].first) * (0.5 * all - before) / (mid - before);
      break;
    }
    before = mid, at += v[i].second, value = v[i].first;
  }
  g_[c] = static_cast<float>(value);
}

// y - g · (x turned by the chain's phase), a straight line from one band's to the next.
void ChainSolo::subtract() noexcept {
  for (uint32_t c = 0; c < 2; ++c) {
    const float g = gain(c);
    const float *xr = x_.at(2 * c), *xi = x_.at(2 * c + 1);
    float *yr = y_.at(2 * c), *yi = y_.at(2 * c + 1);
    yr[0] -= g * band_[0].ur[c] * xr[0];
    y_.top[c] -= g * band_[bands_ - 1].ur[c] * x_.top[c];
    const __m256 gain8 = _mm256_set1_ps(g), least = _mm256_set1_ps(1e-6f);
    for (uint32_t i = 0; i <= bands_; ++i) {
      const Band &lo = band_[i > 0 ? i - 1 : 0], &hi = band_[std::min(i, bands_ - 1)];
      const __m256 lr = _mm256_set1_ps(lo.ur[c]), li = _mm256_set1_ps(lo.ui[c]), dr = _mm256_set1_ps(hi.ur[c] - lo.ur[c]), di = _mm256_set1_ps(hi.ui[c] - lo.ui[c]);
      for (uint32_t k = edge_[i], end = edge_[i + 1]; k < end; k += 8) {
        const __m256i some = firstLanes(std::min(end - k, 8u));
        const __m256 up = _mm256_maskload_ps(up_.data() + k, some);
        const __m256 ur = _mm256_fmadd_ps(dr, up, lr), ui = _mm256_fmadd_ps(di, up, li);
        const __m256 one = _mm256_div_ps(gain8, _mm256_sqrt_ps(_mm256_max_ps(_mm256_fmadd_ps(ur, ur, _mm256_mul_ps(ui, ui)), least)));
        const __m256 gr = _mm256_mul_ps(ur, one), gi = _mm256_mul_ps(ui, one), ar = _mm256_maskload_ps(xr + k, some), ai = _mm256_maskload_ps(xi + k, some);
        const __m256 r = _mm256_maskload_ps(yr + k, some), m = _mm256_maskload_ps(yi + k, some);
        _mm256_maskstore_ps(yr + k, some, _mm256_fmadd_ps(gi, ai, _mm256_fnmadd_ps(gr, ar, r)));
        _mm256_maskstore_ps(yi + k, some, _mm256_fnmadd_ps(gi, ar, _mm256_fnmadd_ps(gr, ai, m)));
      }
    }
  }
}

// Back into a sound: of the conjugate of L + iR the transform forward is the conjugate of the one backward.
void ChainSolo::sound(float* const added[2]) noexcept {
  float* const z = z_.data();
  const float *lr = y_.at(0), *li = y_.at(1), *rr = y_.at(2), *ri = y_.at(3);
  z[0] = lr[0], z[1] = -rr[0];
  z[2 * kBins] = y_.top[0], z[2 * kBins + 1] = -y_.top[1];
  for (uint32_t k = 1; k < kBins; ++k) {
    float *const a = z + 2 * k, *const b = z + 2 * (kFrame - k);
    a[0] = lr[k] - ri[k], a[1] = -(li[k] + rr[k]);
    b[0] = lr[k] + ri[k], b[1] = li[k] - rr[k];
  }
  fft_.forward(z, re_.data(), im_.data());
  float* const s = sum_.data();  // left, then right
  const __m256 scale = _mm256_set1_ps(0.5f / static_cast<float>(kFrame)), minus = _mm256_set1_ps(-0.5f / static_cast<float>(kFrame));  // (four Hann windows are 2)
  for (uint32_t i = 0; i < kFrame; i += 8) {
    _mm256_store_ps(s + i, _mm256_fmadd_ps(_mm256_load_ps(re_.data() + i), scale, _mm256_load_ps(s + i)));
    _mm256_store_ps(s + kFrame + i, _mm256_fmadd_ps(_mm256_load_ps(im_.data() + i), minus, _mm256_load_ps(s + kFrame + i)));
  }
  for (uint32_t c = 0; c < 2; ++c) {
    float* const at = s + size_t{c} * kFrame;
    std::memcpy(added[c], at, sizeof(float) * kHop);
    std::memmove(at, at + kHop, sizeof(float) * (kFrame - kHop));
    std::memset(at + kFrame - kHop, 0, sizeof(float) * kHop);
  }
}

void ChainSolo::hop(const float* const before[2], const float* const after[2], float* const added[2]) noexcept {  // RT-safe
  take(before_, before), take(after_, after);
  const auto nothing = [&]() noexcept {
    for (uint32_t c = 0; c < 2; ++c) std::memset(added[c], 0, sizeof(float) * kHop);
  };
  if (missing_ > 0) {
    --missing_;
    return nothing();
  }
  spectrum(before_, x_), spectrum(after_, y_);
  cross();
  if (!learn()) [[unlikely]] {
    restart();
    return nothing();
  }
  middle(0), middle(1);
  subtract();
  sound(added);
}

}  // namespace pq::dsp
