// One source's analysis (pq/dsp/source_analyzer.h).

#include "pq/dsp/source_analyzer.h"

#include <immintrin.h>

#include <cassert>
#include <cmath>
#include <cstring>

#include "kaiser.h"
#include "pq/core/fast_math.h"
#include "pq/dsp/fft.h"
#include "pq/dsp/stereo.h"

namespace pq::dsp {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kRows = SourceColumn::kRows;
constexpr float kOctaves = 9.965784284662087f;  // log2(kFMax / kFMin) = log2(1000)
constexpr float kRowsPerOct = static_cast<float>(kRows) / kOctaves;
constexpr double kStopDb = 90.0;       // the decimators' aliases
constexpr float kAgree = 0.5f;         // bins: two neighbours pointing this close are one partial (dsp::Spectrogram's)
constexpr float kFloorPower = 1e-12f;  // a column below it in all is silence
constexpr float kBinFloor = 1e-14f, kBinRange = 1e-12f;  // what a bin must hold, alone and of its window's sum
constexpr float kOneSided = 1e-4f;     // width: a channel this far (−40 dB) under the other has no phase to compare

int64_t ceilDiv(int64_t a, int64_t b) noexcept { return a > 0 ? (a + b - 1) / b : -(-a / b); }
int64_t floorTo(int64_t a, int64_t b) noexcept { return (a >= 0 ? a / b : -((b - 1 - a) / b)) * b; }

// A linear-phase low-pass of 2·half + 1 taps (Kaiser, kStopDb) between pass and stop (cycles per sample), unit gain at
// DC, each tap twice for interleaved stereo, padded with zeros to a multiple of 8 floats.
AlignedBuffer<float> lowpass(double pass, double stop, uint32_t& half, uint32_t& floats) {
  half = static_cast<uint32_t>(std::ceil((kStopDb - 8.0) / (2.285 * 2.0 * kPi * (stop - pass)) / 2.0));
  const uint32_t n = 2 * half + 1;
  floats = (2 * n + 7) / 8 * 8;
  AlignedBuffer<float> t(floats);
  const double beta = 0.1102 * (kStopDb - 8.7), fc = 0.5 * (pass + stop), den = detail::besselI0(beta);
  std::vector<double> h(n);
  double sum = 0.0;
  for (uint32_t i = 0; i < n; ++i) {
    const double x = static_cast<double>(i) - static_cast<double>(half), u = x / (static_cast<double>(half) + 1.0);
    const double sinc = x == 0.0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * x) / (kPi * x);
    h[i] = sinc * detail::besselI0(beta * std::sqrt(1.0 - u * u)) / den;
    sum += h[i];
  }
  for (uint32_t i = 0; i < n; ++i) t[2 * i] = t[2 * i + 1] = static_cast<float>(h[i] / sum);
  return t;
}

bool audible(const float* x, uint32_t n, __m256 limit) noexcept {
  const __m256 sign = _mm256_set1_ps(-0.0f);
  __m256 m = _mm256_setzero_ps();
  uint32_t i = 0;
  for (; i + 8 <= n; i += 8) m = _mm256_max_ps(_mm256_andnot_ps(sign, _mm256_loadu_ps(x + i)), m);
  float rest = 0.0f;
  for (; i < n; ++i) rest = std::max(rest, std::fabs(x[i]));
  m = _mm256_max_ps(m, _mm256_set1_ps(rest));
  return _mm256_movemask_ps(_mm256_cmp_ps(m, limit, _CMP_GT_OQ)) != 0;
}

// L, R → pairs. What is not a sample (NaN, infinite, over 80 dBFS) becomes 0: it would stay in the width's averages.
void interleave(const float* l, const float* r, uint32_t n, float* out) noexcept {
  constexpr float kSane = 1e4f;
  const __m256 sane = _mm256_set1_ps(kSane), sign = _mm256_set1_ps(-0.0f);
  auto load = [&](const float* x) noexcept {
    const __m256 v = _mm256_loadu_ps(x);
    return _mm256_and_ps(v, _mm256_cmp_ps(_mm256_andnot_ps(sign, v), sane, _CMP_LT_OQ));
  };
  uint32_t i = 0;
  for (; i + 8 <= n; i += 8) {
    const __m256 a = load(l + i), b = load(r + i);
    const __m256 lo = _mm256_unpacklo_ps(a, b), hi = _mm256_unpackhi_ps(a, b);
    _mm256_storeu_ps(out + 2 * i, _mm256_permute2f128_ps(lo, hi, 0x20));
    _mm256_storeu_ps(out + 2 * i + 8, _mm256_permute2f128_ps(lo, hi, 0x31));
  }
  for (; i < n; ++i) {
    out[2 * i] = std::fabs(l[i]) < kSane ? l[i] : 0.0f;
    out[2 * i + 1] = std::fabs(r[i]) < kSane ? r[i] : 0.0f;
  }
}

}  // namespace

float sourceRowOf(float hz) noexcept { return kRowsPerOct * std::log2(hz / SourceColumn::kFMin); }
float sourceRowHz(float row) noexcept { return SourceColumn::kFMin * std::exp2(row / kRowsPerOct); }

// ---- The kernel -------------------------------------------------------------------------------------------------------

SourceKernel::SourceKernel(double sampleRate) : sampleRate_(sampleRate > 0.0 ? sampleRate : 48000.0) {
  while (sampleRate_ >= 88200.0 * factor_ && factor_ < 4) factor_ *= 2;
  baseRate_ = sampleRate_ / factor_;
  if (factor_ > 1) {
    const double pass = SourceColumn::kFMax / sampleRate_;  // what folds onto it starts at the base rate − 20 kHz
    inTaps_ = lowpass(pass, baseRate_ / sampleRate_ - pass, inHalf_, inTapFloats_);
  }
  const double lowRate = baseRate_ / kLowFactor, top = (kSeamHiHz + 4.0 * lowRate / kLowFft) / baseRate_;
  lowTaps_ = lowpass(top, 1.0 / kLowFactor - top, lowHalf_, lowTapFloats_);
  reach_ = std::max(kFft / 2, kLowFft / 2 * kLowFactor + lowHalf_ + 1);

  buildChain(main_, kFft, baseRate_, kSeamLoHz, SourceColumn::kFMax);
  buildChain(low_, kLowFft, lowRate, SourceColumn::kFMin, kSeamHiHz);
  widthCoef_ = static_cast<float>(1.0 - std::exp(-static_cast<double>(kHop) / (baseRate_ * kWidthSeconds)));
  for (uint32_t w = 0; w < kAroundCells; ++w) {
    const float x = sourceRowHz(static_cast<float>(SourceColumn::kWidthRows) * (static_cast<float>(w) + 0.5f)) * static_cast<float>(kFft / baseRate_);
    const auto first = static_cast<uint32_t>(std::max(0.0f, std::floor(x) - 2.0f));
    assert(first + 8 <= kAroundBins);
    aroundBin_[w] = static_cast<uint8_t>(first);
    for (uint32_t i = 0; i < 8; ++i) aroundTaps_[8 * w + i] = std::max(0.0f, 1.0f - std::fabs(static_cast<float>(first + i) - x) / 3.0f);
  }

  weightMain_ = AlignedBuffer<float>(kRows + 8);
  weightLow_ = AlignedBuffer<float>(kRows + 8);
  const float a = sourceRowOf(kSeamLoHz), b = sourceRowOf(kSeamHiHz);
  for (uint32_t r = 0; r < kRows; ++r) {
    const float u = std::clamp((static_cast<float>(r) + 0.5f - a) / (b - a), 0.0f, 1.0f);
    weightMain_[r] = u * u * (3.0f - 2.0f * u);
    weightLow_[r] = 1.0f - weightMain_[r];
  }
  const uint32_t bins = kFft / 2 + 4 * kPad;
  spec_ = AlignedBuffer<float>(2 * kFft);
  for (AlignedBuffer<float>* v : {&pr_, &pi_, &qr_, &qi_, &pos_, &when_, &frac_, &late_}) *v = AlignedBuffer<float>(bins);
  for (AlignedBuffer<int32_t>* v : {&row_, &col_, &tonal_}) *v = AlignedBuffer<int32_t>(bins);
  cell_ = AlignedBuffer<float>(static_cast<size_t>(4) * bins);
}

SourceKernel::~SourceKernel() = default;

SourceSpectra& SpectraQueue::push() {
  if (count_ == ring_.size()) {
    std::rotate(ring_.begin(), ring_.begin() + static_cast<ptrdiff_t>(first_), ring_.end());
    first_ = 0;
    ring_.push_back(std::make_unique<SourceSpectra>());
  }
  return *ring_[(first_ + count_++) % ring_.size()];
}

void SourceKernel::buildChain(Chain& c, uint32_t n, double rate, float hzLo, float hzHi) {
  c.fft = std::make_unique<ComplexFft>(n);
  const double binHz = rate / n;
  // Four bins beyond the band: the lobe of a tone at its edge.
  c.k0 = static_cast<uint32_t>(std::max(1.0, std::floor(hzLo / binHz) - 4.0));
  c.k1 = static_cast<uint32_t>(std::min(static_cast<double>(n / 2 - 2), std::ceil(hzHi / binHz) + 5.0));
  c.rowBase = kRowsPerOct * std::log2(static_cast<float>(binHz) / SourceColumn::kFMin) - 0.5f;
  // |4 · Hann-windowed bin|² (the three-point sum below) → the bin's share of the mean square (Parseval over the
  // window's own power Σw² = 3n/8, one side counted twice): 16 / (3 n²) / 16.
  c.scale = static_cast<float>(1.0 / (3.0 * static_cast<double>(n) * n));
  auto rowAt = [&](double bin) { return static_cast<double>(sourceRowOf(static_cast<float>(std::max(0.5, bin) * binHz))); };
  c.boxes = 1;
  while (c.boxes < kMaxBoxes && rowAt(c.boxes + 0.5) - rowAt(c.boxes - 0.5) >= 1.0) ++c.boxes;
  // A wide bin as a tent from the middle of the bin below to that of the bin above.
  c.tents.clear();
  for (uint32_t k = 0; k < c.boxes; ++k) {
    const double lo = rowAt(k - 1.0), mid = rowAt(k), hi = rowAt(k + 1.0);
    auto under = [&](double y) {  // its area below y
      if (y <= lo) return 0.0;
      if (y >= hi) return 1.0;
      return y < mid ? (y - lo) * (y - lo) / ((mid - lo) * (hi - lo)) : 1.0 - (hi - y) * (hi - y) / ((hi - mid) * (hi - lo));
    };
    const auto r0 = static_cast<int32_t>(std::floor(std::max(lo, 0.0))), r1 = static_cast<int32_t>(std::ceil(std::min(hi, static_cast<double>(kRows))));
    c.tentRow[k] = static_cast<uint16_t>(r0);
    c.tentAt[k] = static_cast<uint16_t>(c.tents.size());
    for (int32_t r = r0; r < r1; ++r) c.tents.push_back(static_cast<float>(under(r + 1.0) - under(r)));
  }
  c.tentAt[c.boxes] = static_cast<uint16_t>(c.tents.size());
  // The Hann window times the time from its centre in columns (× 4: the spectra it is compared with are, see run()) is
  // odd and smooth: its spectrum is imaginary and falls with the cube of the distance. Its first kTimeTerms lines are
  // the window to −50 dB.
  const double hop = kHop * rate / baseRate_;
  c.reach = static_cast<float>(0.5 * n / hop);
  for (uint32_t m = 1; m <= kTimeTerms; ++m) {
    double sum = 0.0;
    for (uint32_t i = 0; i < n; ++i) {
      const double h = 0.5 - 0.5 * std::cos(2.0 * kPi * i / n), t = (static_cast<double>(i) - 0.5 * n) / hop;
      sum -= 4.0 * h * t * std::sin(2.0 * kPi * m * i / n);
    }
    c.time[m - 1] = static_cast<float>(sum / n);
  }
}

void SourceKernel::fir(const float* z, const float* taps, uint32_t n, float* out) noexcept {
  __m256 a = _mm256_setzero_ps(), b = a;
  uint32_t i = 0;
  for (; i + 16 <= n; i += 16) {
    a = _mm256_fmadd_ps(_mm256_loadu_ps(z + i), _mm256_load_ps(taps + i), a);
    b = _mm256_fmadd_ps(_mm256_loadu_ps(z + i + 8), _mm256_load_ps(taps + i + 8), b);
  }
  if (i < n) a = _mm256_fmadd_ps(_mm256_loadu_ps(z + i), _mm256_load_ps(taps + i), a);
  a = _mm256_add_ps(a, b);
  __m128 s = _mm_add_ps(_mm256_castps256_ps128(a), _mm256_extractf128_ps(a, 1));
  s = _mm_add_ps(s, _mm_movehl_ps(s, s));
  _mm_storel_pi(reinterpret_cast<__m64*>(out), s);
}

void SourceKernel::run(Chain& c, const float* z, const float* weight, float* open, int64_t at) noexcept {
  transform(c, z);
  place(c, weight, open, at);
}

void SourceKernel::transform(Chain& c, const float* z) noexcept {
  c.fft->forward(z, spec_.data());
  // Z = L + iR: P[k] = Z[k] and Q[k] = conj Z[−k] are the spectra of L + iR and L − iR. Bin k is stored at k + kPad − 1;
  // kTimeTerms + 1 bins either side of [k0, k1) are needed (k0 ≥ 1: they start at −kTimeTerms).
  constexpr int32_t kAt = static_cast<int32_t>(kPad) - 1;
  const auto k0 = static_cast<int32_t>(c.k0), k1 = static_cast<int32_t>(c.k1), T = static_cast<int32_t>(kTimeTerms);
  float *pr = pr_.data() + kAt, *pi = pi_.data() + kAt, *qr = qr_.data() + kAt, *qi = qi_.data() + kAt;
  const __m256 sign = _mm256_set1_ps(-0.0f);
  int32_t k = k0 - T - 1;
  const float* s = spec_.data();
  const auto N = static_cast<int32_t>(c.fft->size());
  for (; k < 1; ++k) {
    const int32_t a = (k + N) % N, b = (N - k) % N;
    pr[k] = s[2 * a];
    pi[k] = s[2 * a + 1];
    qr[k] = s[2 * b];
    qi[k] = -s[2 * b + 1];
  }
  const __m256i order = _mm256_setr_epi32(0, 1, 4, 5, 2, 3, 6, 7), back = _mm256_setr_epi32(7, 6, 3, 2, 5, 4, 1, 0);
  for (; k < k1 + T + 1; k += 8) {
    const __m256 a = _mm256_loadu_ps(s + 2 * k), b = _mm256_loadu_ps(s + 2 * k + 8);
    _mm256_storeu_ps(pr + k, _mm256_permutevar8x32_ps(_mm256_shuffle_ps(a, b, 0x88), order));
    _mm256_storeu_ps(pi + k, _mm256_permutevar8x32_ps(_mm256_shuffle_ps(a, b, 0xDD), order));
    // Z[N − k − 7 … N − k], turned round.
    const __m256 e = _mm256_loadu_ps(s + 2 * (N - k - 7)), f = _mm256_loadu_ps(s + 2 * (N - k - 3));
    const __m256 re = _mm256_shuffle_ps(e, f, 0x88), im = _mm256_shuffle_ps(e, f, 0xDD);  // e0 e1 f0 f1 | e2 e3 f2 f3
    _mm256_storeu_ps(qr + k, _mm256_permutevar8x32_ps(re, back));
    _mm256_storeu_ps(qi + k, _mm256_xor_ps(_mm256_permutevar8x32_ps(im, back), sign));
  }
}

void SourceKernel::saveLanes(const Chain& c, AlignedBuffer<float>& out) const {
  const uint32_t n = laneFloats(c);
  if (out.size() != size_t{4} * n) out = AlignedBuffer<float>(size_t{4} * n);
  const ptrdiff_t from = static_cast<ptrdiff_t>(kPad) - 1 + firstBin(c);
  uint32_t lane = 0;
  for (const AlignedBuffer<float>* v : {&pr_, &pi_, &qr_, &qi_}) std::memcpy(out.data() + size_t{n} * lane++, v->data() + from, sizeof(float) * n);
}

void SourceKernel::loadLanes(const Chain& c, const AlignedBuffer<float>& in) noexcept {
  const uint32_t n = laneFloats(c);
  const ptrdiff_t from = static_cast<ptrdiff_t>(kPad) - 1 + firstBin(c);
  uint32_t lane = 0;
  for (AlignedBuffer<float>* v : {&pr_, &pi_, &qr_, &qi_}) std::memcpy(v->data() + from, in.data() + size_t{n} * lane++, sizeof(float) * n);
}

void SourceKernel::place(Chain& c, const float* weight, float* open, int64_t at) noexcept {
  constexpr int32_t kAt = static_cast<int32_t>(kPad) - 1;
  const auto k0 = static_cast<int32_t>(c.k0), k1 = static_cast<int32_t>(c.k1), T = static_cast<int32_t>(kTimeTerms);
  const float *pr = pr_.data() + kAt, *pi = pi_.data() + kAt, *qr = qr_.data() + kAt, *qi = qi_.data() + kAt;
  const __m256 sign = _mm256_set1_ps(-0.0f);
  int32_t k = 0;

  // The Hann window as a sum over neighbours (× 4), its derivative as their difference: per bin the power of both
  // channels, R − L, the real cross term, the frequency its phase advances at (in bins) and the time its power lies at
  // (in columns), one for both channels (each weighted by its power).
  float *cell = cell_.data() + 4 * kAt, *pos = pos_.data() + kAt, *when = when_.data() + kAt;
  const __m256 two = _mm256_set1_ps(2.0f), scale = _mm256_set1_ps(0.5f * c.scale), tiny = _mm256_set1_ps(1e-30f);
  const __m256 iota = _mm256_setr_ps(0, 1, 2, 3, 4, 5, 6, 7), zero = _mm256_setzero_ps();
  __m256 all = zero;
  for (k = k0 - 1; k < k1 + 1; k += 8) {
    const __m256 prA = _mm256_loadu_ps(pr + k - 1), prB = _mm256_loadu_ps(pr + k + 1);
    const __m256 piA = _mm256_loadu_ps(pi + k - 1), piB = _mm256_loadu_ps(pi + k + 1);
    const __m256 qrA = _mm256_loadu_ps(qr + k - 1), qrB = _mm256_loadu_ps(qr + k + 1);
    const __m256 qiA = _mm256_loadu_ps(qi + k - 1), qiB = _mm256_loadu_ps(qi + k + 1);
    const __m256 ar = _mm256_fmsub_ps(two, _mm256_loadu_ps(pr + k), _mm256_add_ps(prA, prB));
    const __m256 ai = _mm256_fmsub_ps(two, _mm256_loadu_ps(pi + k), _mm256_add_ps(piA, piB));
    const __m256 br = _mm256_fmsub_ps(two, _mm256_loadu_ps(qr + k), _mm256_add_ps(qrA, qrB));
    const __m256 bi = _mm256_fmsub_ps(two, _mm256_loadu_ps(qi + k), _mm256_add_ps(qiA, qiB));
    __m256 p = _mm256_mul_ps(ar, ar);
    p = _mm256_fmadd_ps(ai, ai, p);
    p = _mm256_fmadd_ps(br, br, p);
    p = _mm256_fmadd_ps(bi, bi, p);
    __m256 d = _mm256_mul_ps(_mm256_sub_ps(prA, prB), ar);
    d = _mm256_fmadd_ps(_mm256_sub_ps(piA, piB), ai, d);
    d = _mm256_fmadd_ps(_mm256_sub_ps(qrA, qrB), br, d);
    d = _mm256_fmadd_ps(_mm256_sub_ps(qiA, qiB), bi, d);
    // The time-weighted window: i Σ time[m] (Z[k − m] − Z[k + m]).
    __m256 trP = zero, tiP = zero, trQ = zero, tiQ = zero;
    for (int32_t m = 1; m <= T; ++m) {
      const __m256 b = _mm256_set1_ps(c.time[static_cast<size_t>(m) - 1]);
      tiP = _mm256_fmadd_ps(b, _mm256_sub_ps(_mm256_loadu_ps(pr + k - m), _mm256_loadu_ps(pr + k + m)), tiP);
      trP = _mm256_fmadd_ps(b, _mm256_sub_ps(_mm256_loadu_ps(pi + k + m), _mm256_loadu_ps(pi + k - m)), trP);
      tiQ = _mm256_fmadd_ps(b, _mm256_sub_ps(_mm256_loadu_ps(qr + k - m), _mm256_loadu_ps(qr + k + m)), tiQ);
      trQ = _mm256_fmadd_ps(b, _mm256_sub_ps(_mm256_loadu_ps(qi + k + m), _mm256_loadu_ps(qi + k - m)), trQ);
    }
    __m256 t = _mm256_mul_ps(trP, ar);
    t = _mm256_fmadd_ps(tiP, ai, t);
    t = _mm256_fmadd_ps(trQ, br, t);
    t = _mm256_fmadd_ps(tiQ, bi, t);
    all = _mm256_add_ps(all, p);
    const __m256 per = _mm256_div_ps(_mm256_set1_ps(1.0f), _mm256_max_ps(p, tiny));
    _mm256_storeu_ps(pos + k, _mm256_fmadd_ps(d, per, _mm256_add_ps(_mm256_set1_ps(static_cast<float>(k)), iota)));
    _mm256_storeu_ps(when + k, _mm256_mul_ps(t, per));
    // |L|² − |R|² = Re(A conj B), 2 Re(L conj R) = Im(A conj B).
    const __m256 S = _mm256_mul_ps(p, scale);
    const __m256 D = _mm256_mul_ps(_mm256_fnmsub_ps(ar, br, _mm256_mul_ps(ai, bi)), _mm256_add_ps(scale, scale));
    const __m256 X = _mm256_mul_ps(_mm256_fmsub_ps(ai, br, _mm256_mul_ps(ar, bi)), scale);
    const __m256 sdL = _mm256_unpacklo_ps(S, D), sdH = _mm256_unpackhi_ps(S, D);
    const __m256 xL = _mm256_unpacklo_ps(X, zero), xH = _mm256_unpackhi_ps(X, zero);
    const __m256 c0 = _mm256_shuffle_ps(sdL, xL, 0x44), c1 = _mm256_shuffle_ps(sdL, xL, 0xEE);
    const __m256 c2 = _mm256_shuffle_ps(sdH, xH, 0x44), c3 = _mm256_shuffle_ps(sdH, xH, 0xEE);
    float* o = cell + 4 * k;
    _mm256_storeu_ps(o, _mm256_permute2f128_ps(c0, c1, 0x20));
    _mm256_storeu_ps(o + 8, _mm256_permute2f128_ps(c2, c3, 0x20));
    _mm256_storeu_ps(o + 16, _mm256_permute2f128_ps(c0, c1, 0x31));
    _mm256_storeu_ps(o + 24, _mm256_permute2f128_ps(c2, c3, 0x31));
  }

  // Where each bin's power goes: a frequency and a time two neighbours agree on, else its own. A point within a quarter
  // of a cell of the middle is in that cell alone; between two it moves over smoothly.
  auto *row = row_.data() + kAt, *col = col_.data() + kAt, *tonal = tonal_.data() + kAt;
  float *frac = frac_.data() + kAt, *late = late_.data() + kAt;
  const __m256 agree = _mm256_set1_ps(kAgree), perOct = _mm256_set1_ps(kRowsPerOct), base = _mm256_set1_ps(c.rowBase);
  const __m256 last = _mm256_set1_ps(static_cast<float>(kRows) - 1.0f), one = _mm256_set1_ps(1.0f), half = _mm256_set1_ps(0.5f);
  const __m256 reach = _mm256_set1_ps(c.reach);
  const __m256i outside = _mm256_set1_epi32(static_cast<int32_t>(kOutside));
  uint8_t any[kFft / 16 + 2];  // per eight bins: 0 nothing to add, 1 all in the early column, 2 some between two
  auto agrees = [&](const float* x) noexcept {
    const __m256 v = _mm256_loadu_ps(x);
    const __m256 below = _mm256_andnot_ps(sign, _mm256_sub_ps(v, _mm256_loadu_ps(x - 1)));
    const __m256 above = _mm256_andnot_ps(sign, _mm256_sub_ps(_mm256_loadu_ps(x + 1), v));
    return _mm256_cmp_ps(_mm256_min_ps(below, above), agree, _CMP_LT_OQ);
  };
  auto share = [&](__m256 v, __m256 whole) noexcept {
    return _mm256_min_ps(_mm256_max_ps(_mm256_fmsub_ps(two, _mm256_sub_ps(v, whole), half), zero), one);
  };
  // Eight bins 120 dB under the window's sum have no picture (float32's own noise is there); skipped, they cost nothing.
  alignas(32) float each[8];
  _mm256_store_ps(each, all);
  float sum = 0.0f;
  for (const float v : each) sum += v;
  const __m256 floor = _mm256_set1_ps(std::max(kBinFloor, kBinRange * sum * 0.5f * c.scale));
  for (k = k0; k < k1; k += 8) {
    // {S, side, X, 0} × 8: the S.
    const __m256 S = _mm256_shuffle_ps(_mm256_shuffle_ps(_mm256_loadu_ps(cell + 4 * k), _mm256_loadu_ps(cell + 4 * k + 8), 0x00),
                                       _mm256_shuffle_ps(_mm256_loadu_ps(cell + 4 * k + 16), _mm256_loadu_ps(cell + 4 * k + 24), 0x00), 0x88);
    any[(k - k0) >> 3] = static_cast<uint8_t>(_mm256_movemask_ps(_mm256_cmp_ps(S, floor, _CMP_GT_OQ)) != 0);
    if (any[(k - k0) >> 3] == 0) continue;
    const __m256 t = agrees(pos + k);
    const __m256 own = _mm256_add_ps(_mm256_set1_ps(static_cast<float>(k)), iota);
    const __m256 f = _mm256_max_ps(_mm256_blendv_ps(own, _mm256_loadu_ps(pos + k), t), _mm256_set1_ps(1e-3f));
    const __m256 y = _mm256_fmadd_ps(fastLog2(f), perOct, base);  // 0 = the middle of row 0
    const __m256 in = _mm256_and_ps(_mm256_cmp_ps(y, _mm256_set1_ps(-0.5f), _CMP_GE_OQ),
                                    _mm256_cmp_ps(y, _mm256_set1_ps(static_cast<float>(kRows) - 0.5f), _CMP_LT_OQ));
    const __m256 yc = _mm256_min_ps(_mm256_max_ps(y, zero), last), yf = _mm256_floor_ps(yc);
    _mm256_storeu_ps(frac + k, share(yc, yf));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(row + k),
                        _mm256_blendv_epi8(outside, _mm256_cvttps_epi32(yf), _mm256_castps_si256(in)));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(tonal + k), _mm256_castps_si256(t));
    const __m256 w = _mm256_and_ps(_mm256_loadu_ps(when + k), agrees(when + k));
    const __m256 wc = _mm256_min_ps(_mm256_max_ps(w, _mm256_sub_ps(zero, reach)), reach), wf = _mm256_floor_ps(wc);
    const __m256 after = share(wc, wf);
    _mm256_storeu_ps(late + k, after);
    if (_mm256_movemask_ps(_mm256_cmp_ps(after, zero, _CMP_NEQ_OQ)) != 0) any[(k - k0) >> 3] = 2;
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(col + k), _mm256_cvttps_epi32(wf));
  }

  // Bins do not come in the order of memory: one at a time, {S, side, X} together.
  float* column[2 * kReachCols + 2];
  for (uint32_t i = 0; i < 2 * kReachCols + 2; ++i)
    column[i] = open + static_cast<size_t>((at + i - kReachCols) & (kOpen - 1)) * kStride;
  auto add = [](float* q, __m128 v) noexcept { _mm_store_ps(q, _mm_add_ps(_mm_load_ps(q), v)); };
  for (k = k0; k < k1; ++k) {
    const uint8_t group = any[(k - k0) >> 3];
    if (group == 0) {
      k += 7;
      continue;
    }
    const __m128 v = _mm_loadu_ps(cell + 4 * k), vl = _mm_mul_ps(v, _mm_set1_ps(late[k])), ve = _mm_sub_ps(v, vl);
    float* const early = column[col[k] + static_cast<int32_t>(kReachCols)];
    float* const after = column[col[k] + static_cast<int32_t>(kReachCols) + 1];
    if (k < static_cast<int32_t>(c.boxes) && tonal[k] == 0) {
      // Its power as a tent over the rows its width covers, each row's part weighted by that row.
      const uint32_t t0 = c.tentAt[static_cast<size_t>(k)], t1 = c.tentAt[static_cast<size_t>(k) + 1];
      uint32_t r = c.tentRow[static_cast<size_t>(k)];
      for (uint32_t i = t0; i < t1; ++i, ++r) {
        const __m128 w = _mm_set1_ps(c.tents[i] * weight[r]);
        add(early + 4 * r, _mm_mul_ps(ve, w));
        add(after + 4 * r, _mm_mul_ps(vl, w));
      }
      continue;
    }
    const size_t r = static_cast<size_t>(row[k]);
    const __m128 w = _mm_set1_ps(weight[r]), up = _mm_mul_ps(w, _mm_set1_ps(frac[k])), down = _mm_sub_ps(w, up);
    add(early + 4 * r, _mm_mul_ps(ve, down));
    add(early + 4 * r + 4, _mm_mul_ps(ve, up));
    if (group == 1) continue;
    add(after + 4 * r, _mm_mul_ps(vl, down));
    add(after + 4 * r + 4, _mm_mul_ps(vl, up));
  }
}

void SourceKernel::around(float* out) const noexcept {
  // The Hann-windowed bins (× 4, as in run()) of both signs: the power of both channels.
  const float* s = spec_.data();
  const auto N = static_cast<int32_t>(kFft);
  alignas(32) float power[kAroundBins];
  for (int32_t k = 0; k < static_cast<int32_t>(kAroundBins); ++k) {
    float p = 0.0f;
    for (const int32_t at : {k, N - k}) {
      const float *const z = s + 2 * (at & (N - 1)), *const a = s + 2 * ((at - 1) & (N - 1)), *const b = s + 2 * ((at + 1) & (N - 1));
      const float re = 2.0f * z[0] - a[0] - b[0], im = 2.0f * z[1] - a[1] - b[1];
      p += re * re + im * im;
    }
    power[k] = p * main_.scale;
  }
  for (uint32_t w = 0; w < kAroundCells; ++w) {
    const __m256 v = _mm256_mul_ps(_mm256_loadu_ps(power + aroundBin_[w]), _mm256_load_ps(aroundTaps_.data() + 8 * w));
    __m128 h = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
    h = _mm_add_ps(h, _mm_movehl_ps(h, h));
    out[w] = _mm_cvtss_f32(_mm_add_ss(h, _mm_movehdup_ps(h)));
  }
}

// ---- One source -------------------------------------------------------------------------------------------------------

SourceAnalyzer::SourceAnalyzer(SourceKernel& kernel, double frame) : k_(&kernel) {
  base_ = AlignedBuffer<float>(static_cast<size_t>(2) * kBase);
  low_ = AlignedBuffer<float>(static_cast<size_t>(2) * kLow);
  if (kernel.factor_ > 1) in_ = AlignedBuffer<float>(static_cast<size_t>(2) * (2 * kernel.inHalf_ + 2 * kChunk));
  cells_ = AlignedBuffer<float>(static_cast<size_t>(SourceKernel::kOpen) * SourceKernel::kStride);
  col_.silent = false;
  empty_.frames = col_.frames = static_cast<double>(kernel.hopFrames());
  restart(frame);
}

void SourceAnalyzer::restart(double frame) noexcept {
  origin_ = frame;
  pushed_ = 0;
  written_ = frame_ = 0;
  at_.fill(-1);
  opened_ = -1;
  loud_ = INT64_MIN / 2;
  idle_ = true;
  forget();
}

void SourceAnalyzer::wake() noexcept {
  idle_ = false;
  const auto lh = static_cast<int64_t>(k_->lowHalf_);
  baseAt_ = floorTo(std::min<int64_t>(next() - SourceKernel::kFft / 2, written_ - 2 * lh - 16), 8);
  std::memset(base_.data(), 0, sizeof(float) * 2 * static_cast<size_t>(written_ - baseAt_));
  lowWritten_ = ceilDiv(written_ - lh, SourceKernel::kLowFactor);
  lowAt_ = next() / SourceKernel::kLowFactor - SourceKernel::kLowFft / 2;
  std::memset(low_.data(), 0, sizeof(float) * 2 * static_cast<size_t>(std::max<int64_t>(0, lowWritten_ - lowAt_)));
  if (k_->factor_ > 1) {
    inAt_ = written_ * k_->factor_ - static_cast<int64_t>(k_->inHalf_);
    std::memset(in_.data(), 0, sizeof(float) * 2 * static_cast<size_t>(static_cast<int64_t>(pushed_) - inAt_));
  }
}

float* SourceAnalyzer::room(uint32_t n) noexcept {
  if (written_ - baseAt_ + n > kBase) {
    const int64_t keep = floorTo(
        std::min<int64_t>(next() - SourceKernel::kFft / 2, written_ - 2 * static_cast<int64_t>(k_->lowHalf_) - 16), 8);
    std::memmove(base_.data(), base_.data() + 2 * (keep - baseAt_), sizeof(float) * 2 * static_cast<size_t>(written_ - keep));
    baseAt_ = keep;
  }
  assert(written_ - baseAt_ + n <= kBase);
  return base_.data() + 2 * (written_ - baseAt_);
}

void SourceAnalyzer::append(uint32_t n) noexcept {
  written_ += n;
  const auto lh = static_cast<int64_t>(k_->lowHalf_);
  const int64_t end = ceilDiv(written_ - lh, SourceKernel::kLowFactor);
  if (end - lowAt_ > kLow) {
    const int64_t keep = next() / SourceKernel::kLowFactor - SourceKernel::kLowFft / 2;
    std::memmove(low_.data(), low_.data() + 2 * (keep - lowAt_), sizeof(float) * 2 * static_cast<size_t>(lowWritten_ - keep));
    lowAt_ = keep;
  }
  assert(end - lowAt_ <= kLow);
  for (; lowWritten_ < end; ++lowWritten_)
    SourceKernel::fir(base_.data() + 2 * (lowWritten_ * SourceKernel::kLowFactor - lh - baseAt_), k_->lowTaps_.data(),
                      k_->lowTapFloats_, low_.data() + 2 * (lowWritten_ - lowAt_));
}

void SourceAnalyzer::feed(const float* l, const float* r, uint32_t n) noexcept {
  const __m256 limit = _mm256_set1_ps(kSilence);
  const bool loud = audible(l, n, limit) || audible(r, n, limit);
  if (!loud && idle_) {
    feedSilence(n);
    return;
  }
  if (idle_) wake();
  if (k_->factor_ == 1) {
    interleave(l, r, n, room(n));
    pushed_ += n;
    append(n);
  } else {
    const auto f = static_cast<int64_t>(k_->factor_), half = static_cast<int64_t>(k_->inHalf_);
    interleave(l, r, n, in_.data() + 2 * (static_cast<int64_t>(pushed_) - inAt_));
    pushed_ += n;
    const int64_t end = std::max<int64_t>(0, ceilDiv(static_cast<int64_t>(pushed_) - half, f));
    const auto made = static_cast<uint32_t>(end - written_);
    float* out = room(made);
    for (uint32_t i = 0; i < made; ++i)
      SourceKernel::fir(in_.data() + 2 * ((written_ + i) * f - half - inAt_), k_->inTaps_.data(), k_->inTapFloats_, out + 2 * i);
    append(made);
    const int64_t keep = written_ * f - half;
    std::memmove(in_.data(), in_.data() + 2 * (keep - inAt_), sizeof(float) * 2 * static_cast<size_t>(static_cast<int64_t>(pushed_) - keep));
    inAt_ = keep;
  }
  if (loud) loud_ = written_ + static_cast<int64_t>(k_->inHalf_) + 1;
  // The reach back of the next column's long window holds nothing audible: stop keeping histories.
  else if (loud_ <= next() - static_cast<int64_t>(k_->reach_)) rest();
}

void SourceAnalyzer::forget() noexcept {
  for (auto* v : {&wl_, &wr_, &wx_, &heard_, &before_, &mean_}) v->fill(0.0f);
}

void SourceAnalyzer::rest() noexcept {
  idle_ = true;
  forget();
}

void SourceAnalyzer::feedSilence(uint32_t n) noexcept {
  if (!idle_) {
    alignas(32) static constexpr float kZeros[kChunk] = {};
    feed(kZeros, kZeros, n);
    return;
  }
  pushed_ += n;
  written_ = k_->factor_ == 1 ? static_cast<int64_t>(pushed_)
                              : std::max<int64_t>(0, ceilDiv(static_cast<int64_t>(pushed_) - static_cast<int64_t>(k_->inHalf_),
                                                             static_cast<int64_t>(k_->factor_)));
}

void SourceAnalyzer::analyse() noexcept {
  SourceKernel& K = *k_;
  const int64_t c = next();
  const bool mainLoud = !idle_ && loud_ > c - SourceKernel::kFft / 2;
  const bool lowLoud = !idle_ && loud_ > c - static_cast<int64_t>(K.reach_);
  before_ = heard_;
  heard_.fill(0.0f);
  SourceSpectra* const kept = queue_ != nullptr ? &queue_->push() : nullptr;
  if (kept != nullptr) kept->centre = origin_ + static_cast<double>(c) * K.factor_, kept->main = mainLoud && lowLoud, kept->low = lowLoud;
  if (lowLoud) {
    openColumns();
    if (mainLoud) {
      K.run(K.main_, base_.data() + 2 * (c - SourceKernel::kFft / 2 - baseAt_), K.weightMain_.data(), cells_.data(), frame_);
      K.around(heard_.data());
      if (kept != nullptr) K.saveLanes(K.main_, kept->mainLanes);
      ++ffts_;
    }
    K.run(K.low_, low_.data() + 2 * (c / SourceKernel::kLowFactor - SourceKernel::kLowFft / 2 - lowAt_), K.weightLow_.data(),
          cells_.data(), frame_);
    if (kept != nullptr) K.saveLanes(K.low_, kept->lowLanes);
    ++ffts_;
  }
  widths(mainLoud);
}

void SourceAnalyzer::given(const SourceSpectra& s) noexcept {
  SourceKernel& K = *k_;
  if (frame_ == 0) origin_ = s.centre;
  before_ = heard_;
  heard_.fill(0.0f);
  if (s.main || s.low) {
    idle_ = false;
    openColumns();
    if (s.main) {
      K.loadLanes(K.main_, s.mainLanes);
      K.place(K.main_, K.weightMain_.data(), cells_.data(), frame_);
      // (Under the seam the short window's bins are only in the transform: what the cells hold has to do, there.)
    }
    if (s.low) {
      K.loadLanes(K.low_, s.lowLanes);
      K.place(K.low_, K.weightLow_.data(), cells_.data(), frame_);
    }
  } else {
    if (opened_ < frame_ - kReach) idle_ = true;
  }
  if (s.main && open(frame_)) {
    const float* a = cells_.data() + static_cast<size_t>(frame_ & (SourceKernel::kOpen - 1)) * SourceKernel::kStride;
    for (uint32_t r = 0; r < SourceKernel::kAroundCells * SourceColumn::kWidthRows; ++r) heard_[r / SourceColumn::kWidthRows] += a[4 * r];
  }
  widths(s.main);
}

void SourceAnalyzer::openColumns() noexcept {
  // (One more than they reach: the share of the column after the last.)
  for (int64_t j = std::max(opened_ + 1, frame_ - kReach); j <= frame_ + kReach + 1; ++j) {
    const auto slot = static_cast<size_t>(j & (SourceKernel::kOpen - 1));
    std::memset(cells_.data() + slot * SourceKernel::kStride, 0, sizeof(float) * SourceKernel::kStride);
    width_[slot].fill(0.0f);
    at_[slot] = j;
    opened_ = j;
  }
}

void SourceAnalyzer::widths(bool mainLoud) noexcept {
  SourceKernel& K = *k_;
  if (!open(frame_)) return;
  // The width: averages over 4 rows and time, taken while the column is the newest (what is still to come changes its
  // power, not how alike its channels are).
  constexpr uint32_t W = SourceColumn::kWidthCells;
  const auto slot = static_cast<size_t>(frame_ & (SourceKernel::kOpen - 1));
  const float* a = cells_.data() + slot * SourceKernel::kStride;
  alignas(16) float now[W][4];  // {S, side, X, 0}
  for (uint32_t w = 0; w < W; ++w, a += 16)
    _mm_store_ps(now[w], _mm_add_ps(_mm_add_ps(_mm_load_ps(a), _mm_load_ps(a + 4)), _mm_add_ps(_mm_load_ps(a + 8), _mm_load_ps(a + 12))));
  if (mainLoud)  // above the seam the cells are the short window's
    for (uint32_t w = SourceKernel::kAroundCells; w < W; ++w) heard_[w] = now[w][0] + 0.5f * (now[w - 1][0] + (w + 1 < W ? now[w + 1][0] : 0.0f));
  alignas(32) float keep[W];
  fadePast(heard_.data(), before_.data(), mean_.data(), keep, W, K.widthCoef_);
  const __m128 half = _mm_setr_ps(0.5f, 0.5f, 0.5f, 0.5f);
  for (uint32_t w = 0; w < W; ++w) {
    alignas(16) float v[4];
    _mm_store_ps(v, _mm_mul_ps(_mm_load_ps(now[w]), half));
    wl_[w] = keep[w] * wl_[w] + v[0] - v[1];
    wr_[w] = keep[w] * wr_[w] + v[0] + v[1];
    wx_[w] = keep[w] * wx_[w] + 2.0f * v[2];
  }
  // 1 − correlation; a channel far under the other has no phase worth comparing (a hard-panned source is mono).
  const __m256 one = _mm256_set1_ps(1.0f), two = _mm256_set1_ps(2.0f), zero = _mm256_setzero_ps();
  for (uint32_t w = 0; w < SourceColumn::kWidthCells; w += 8) {
    const __m256 l = _mm256_max_ps(_mm256_load_ps(wl_.data() + w), zero), r = _mm256_max_ps(_mm256_load_ps(wr_.data() + w), zero);
    const __m256 heard = _mm256_cmp_ps(_mm256_min_ps(l, r), _mm256_mul_ps(_mm256_max_ps(l, r), _mm256_set1_ps(kOneSided)), _CMP_GT_OQ);
    const __m256 corr = _mm256_div_ps(_mm256_load_ps(wx_.data() + w),
                                      _mm256_max_ps(_mm256_sqrt_ps(_mm256_mul_ps(l, r)), _mm256_set1_ps(1e-30f)));
    const __m256 v = _mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(one, corr), zero), two);
    _mm256_store_ps(width_[slot].data() + w, _mm256_and_ps(v, heard));
  }
}

bool SourceAnalyzer::fill(int64_t c, SourceColumn& out) const noexcept {
  const auto slot = static_cast<size_t>(c & (SourceKernel::kOpen - 1));
  const float* a = cells_.data() + slot * SourceKernel::kStride;
  __m128 sum = _mm_setzero_ps();
  for (uint32_t r = 0; r < kRows; r += 4, a += 16) {
    __m128 r0 = _mm_load_ps(a), r1 = _mm_load_ps(a + 4), r2 = _mm_load_ps(a + 8), r3 = _mm_load_ps(a + 12);
    _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
    _mm_store_ps(out.power.data() + r, r0);
    _mm_store_ps(out.side.data() + r, r1);
    sum = _mm_add_ps(sum, r0);
  }
  out.width = width_[slot];
  alignas(16) float t[4];
  _mm_store_ps(t, sum);
  return t[0] + t[1] + t[2] + t[3] > kFloorPower;
}

const SourceColumn& SourceAnalyzer::finished(int64_t c) noexcept {
  SourceColumn& out = open(c) && fill(c, col_) ? col_ : empty_;
  out.centre = origin_ + static_cast<double>(c * SourceKernel::kHop) * k_->factor_;
  return out;
}

void SourceAnalyzer::newest(SourceColumn& out) const noexcept {
  const int64_t c = frame_ - 1;
  if (!open(c) || !fill(c, out)) {
    out.power.fill(0.0f);
    out.side.fill(0.0f);
    out.width.fill(0.0f);
    out.heard.fill(0.0f);
    out.silent = true;
  } else {
    out.heard = heard_;
    out.silent = false;
  }
  out.centre = origin_ + static_cast<double>(c * SourceKernel::kHop) * k_->factor_;
  out.frames = static_cast<double>(k_->hopFrames());
}

}  // namespace pq::dsp
