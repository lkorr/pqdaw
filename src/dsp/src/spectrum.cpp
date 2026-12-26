// Spectrum analyser (pq/dsp/spectrum.h). Ported from PQ Meter's spectrum module and dsp/spectrum_grid.h (SPEC §11.1).

#include "pq/dsp/spectrum.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <span>

#include "pq/core/fast_math.h"
#include "pq/dsp/fft.h"

namespace pq::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr float kCrossLoHz = 353.55339f;   // 500 / √2
constexpr float kCrossHiHz = 707.10678f;   // 500 · √2
constexpr float kQuietLog = -46.506993f;   // log2(1e-14): a point at or under this power reads the floor
constexpr uint32_t kLanes = 8;             // points (OPT F1) read and eased at a time
constexpr float kSoundPower = 1e-10f;      // a bin above this (−100 dBFS amplitude): the hop counts for the average
}  // namespace

// One FFT size. Powers are scaled so that amplitude = √power is |X|·2/Σw.
struct SpectrumAnalyzer::Window {
  explicit Window(uint32_t n, double sr, float noiseBins) : n(n), fft(n), binHz(static_cast<float>(sr / n)), noiseBins(noiseBins) {
    w.resize(n);
    double sum = 0.0;
    std::complex<double> w0 = 0.0, w1 = 0.0;
    for (uint32_t i = 0; i < n; ++i) {
      const double v = 0.5 * (1.0 - std::cos(2.0 * kPi * i / n));  // periodic Hann
      w[i] = static_cast<float>(v);
      sum += v;
      w0 += v;
      w1 += v * std::polar(1.0, -2.0 * kPi * i / n);
    }
    scale = static_cast<float>(4.0 / (sum * sum));
    peak3 = static_cast<float>((std::norm(w0) + 2.0 * std::norm(w1)) / std::norm(w0));  // 1.5 for Hann
    bins = n / 2 + 1;
    frame.resize(n);
    top = bins;
    p.resize(bins + 2);
    prefix.resize(bins + 1);
    crest.resize(bins);
    logs.resize(bins);
    slopes.resize(bins);
    half = static_cast<int32_t>(std::ceil(std::max(6.0f, 1.5f * noiseBins)));
  }

  // Window, transform, power, prefix sums (of the bins below `top`). Clears the crest cache.
  void run(const float* x) noexcept {
    for (uint32_t i = 0; i < n; ++i) frame[i] = x[i] * w[i];
    fft.power(frame.data(), p.data(), top);
    double acc = 0.0;
    float mx = 0.0f;
    prefix[0] = 0.0;
    for (uint32_t k = 0; k < top; ++k) {
      p[k] *= scale;
      acc += p[k];
      mx = std::max(mx, p[k]);
      prefix[k + 1] = acc;
    }
    maxPower = mx;
    std::fill_n(crest.begin(), top, -1.0f);
  }

  float P(int32_t k) const noexcept { return k < 0 || k >= static_cast<int32_t>(bins) ? 0.0f : p[static_cast<size_t>(k)]; }

  // Mean power over [a, b] in bin units, bins as unit cells [k − ½, k + ½].
  float meanPower(float a, float b) const noexcept {
    a = std::max(a, -0.5f);
    b = std::min(b, static_cast<float>(bins) - 0.5f);
    if (b <= a) return P(static_cast<int32_t>(std::lround(a)));
    auto integral = [&](float x) {  // ∫ from −½ to x
      const float c = x + 0.5f;
      const int32_t k = std::clamp(static_cast<int32_t>(std::floor(c)), 0, static_cast<int32_t>(bins) - 1);
      return prefix[static_cast<size_t>(k)] + static_cast<double>(c - static_cast<float>(k)) * p[static_cast<size_t>(k)];
    };
    return static_cast<float>((integral(b) - integral(a)) / static_cast<double>(b - a));
  }

  float sum3(int32_t k) const noexcept { return P(k - 1) + P(k) + P(k + 1); }

  // The expected maximum of K noise bins + 7 (the crest test's threshold), for the usual window sizes.
  float threshold(int32_t K) const noexcept {
    if (K < static_cast<int32_t>(thresholds.size())) return thresholds[static_cast<size_t>(K)];
    const float k = static_cast<float>(K);
    return std::log(k) + 0.5772157f + 0.5f / k + 7.0f;
  }

  // Tone weight from the crest test over bins [a, b].
  float crestWeight(int32_t a, int32_t b) const noexcept {
    a = std::max(a, 0);
    b = std::min(b, static_cast<int32_t>(bins) - 1);
    if (b - a < 4) return 0.0f;
    float floorSum = 0.0f;
    int32_t strongest = a;
    const float* q = p.data();
    for (int32_t i = a; i <= b - 2; ++i) floorSum += std::min(q[i], q[i + 2]);
    for (int32_t i = a + 1; i <= b; ++i)
      if (q[i] > q[strongest]) strongest = i;
    const float F = 2.0f * floorSum / static_cast<float>(b - a - 1);
    if (F <= 1e-30f) return sum3(strongest) > 1e-30f ? 1.0f : 0.0f;
    const float r = sum3(strongest) / F;
    return std::clamp((r - threshold(b - a + 1)) * 0.2f, 0.0f, 1.0f);
  }

  // Per point, the span in this window's bins (constant: computed once).
  struct Geo {
    float blo, bhi, bc;
  };
  std::vector<Geo> geo;
  // Neighbouring points read the same way: between bin centres (points denser than bins), over their span, or as the
  // mean over the smoothing's band.
  enum class How : uint8_t { Dense, Span, Mean };
  struct Run {
    uint32_t begin, end;
    How how;
  };
  std::vector<Run> runs;
  // A dense point's cubic: the bin below it and the Hermite weights of (value, slope) there and (value, slope) at the next.
  std::vector<int32_t> cell;
  std::vector<float> h0, m0, h1, m1;
  std::vector<float> read;  // log2 power per point (readPoints)

  // The points of lo / centre / hi (Hz, ascending). smoothHalf: half the smoothing's width in octaves (0: none). `room`: the
  // length of the per-point arrays (8 at a time may run over the last point).
  void prepare(std::span<const float> lo, std::span<const float> centre, std::span<const float> hi, float smoothHalf, size_t room) {
    thresholds.assign(64, 0.0f);
    for (int32_t K = 1; K < 64; ++K) {
      const double k = K;
      thresholds[static_cast<size_t>(K)] = static_cast<float>(std::log(k) + 0.5772157 + 0.5 / k + 7.0);
    }
    geo.resize(lo.size());
    cell.assign(room, 0);
    for (std::vector<float>* v : {&h0, &m0, &h1, &m1, &read}) v->assign(room, 0.0f);
    const float down = std::exp2(-smoothHalf), up = std::exp2(smoothHalf);
    const auto last = static_cast<int32_t>(bins) - 1;
    for (size_t i = 0; i < lo.size(); ++i) {
      Geo& g = geo[i];
      g = {lo[i] / binHz, hi[i] / binHz, centre[i] / binHz};
      How how = How::Span;
      const float slo = centre[i] * down, shi = centre[i] * up;
      if (smoothHalf > 0.0f && (shi - slo) / binHz >= noiseBins * peak3) {  // where the band is wider than the window's resolution
        how = How::Mean;
        g.blo = slo / binHz, g.bhi = shi / binHz;
      } else if (g.bhi - g.blo < 1.0f ||  // (or a span of a bin or more that the clamps at the grid's ends empty)
                 std::min(last, static_cast<int32_t>(std::floor(g.bhi))) < std::max(0, static_cast<int32_t>(std::ceil(g.blo)))) {
        how = How::Dense;
        cell[i] = std::clamp(static_cast<int32_t>(std::floor(g.bc)), 0, last - 1);
        const float t = std::clamp(g.bc - static_cast<float>(cell[i]), 0.0f, 1.0f), t2 = t * t, t3 = t2 * t;
        h0[i] = 2.0f * t3 - 3.0f * t2 + 1.0f;
        m0[i] = t3 - 2.0f * t2 + t;
        h1[i] = 3.0f * t2 - 2.0f * t3;
        m1[i] = t3 - t2;
      }
      const auto at = static_cast<uint32_t>(i);
      if (runs.empty() || runs.back().how != how) runs.push_back({at, at + 1, how});
      else runs.back().end = at + 1;
    }
  }

  // OPT F2: leaves out what no point reads: the bins past the highest point's own, its crest window and its 3-bin sums.
  void onlyRead() noexcept {
    float high = 0.0f;
    for (const Geo& g : geo) high = std::max({high, g.bhi, g.bc});
    top = std::min(bins, static_cast<uint32_t>(std::ceil(high)) + static_cast<uint32_t>(half) + 8u);
  }

  // The crest weight of the ≥ 13-bin window round bin kc, memoised for the hop.
  float crestAt(int32_t kc) noexcept {
    if (kc < 0 || kc >= static_cast<int32_t>(bins)) return 0.0f;
    float& c = crest[static_cast<size_t>(kc)];
    if (c < 0.0f) c = crestWeight(kc - half, kc + half);
    return c;
  }

  // The reading AT bin centre b as log2 power (PQ spectrum_grid.h nodeLn): the point reader's noise / tone blend, the
  // tone being the bin lifted by the 3-bin correction of the lobe it sits on.
  float nodeLog(int32_t b) noexcept {
    const float fb = static_cast<float>(b);
    const float noise = noiseBins <= 1.0f ? P(b) : noiseBins * meanPower(fb - 0.5f * noiseBins, fb + 0.5f * noiseBins);
    float r = noise;
    const float wt = crestAt(b);
    if (wt > 0.0f) {
      const int32_t last = static_cast<int32_t>(bins) - 1;
      int32_t pk = b;
      for (int k = 0; k < 3 && pk < last && P(pk + 1) > P(pk); ++k) ++pk;
      for (int k = 0; k < 3 && pk > 0 && P(pk - 1) > P(pk); ++k) --pk;
      const float pp = P(pk);
      const float corr = pp > 0.0f ? std::clamp(sum3(pk) / peak3 / pp, 1.0f, 2.0f) : 1.0f;
      const float tone = P(b) * corr;
      r = wt >= 1.0f ? tone : noise + wt * (tone - noise);
    }
    // 1e-30 (−300 dB): under any floor, and keeps the log finite through digital silence.
    return fastLog2(std::max(r, 1e-30f));
  }

  // The dense points [begin, end) (points denser than bins): a monotone cubic (Fritsch–Carlson PCHIP) through the node
  // readings in log power — C1, no overshoot, and every bin centre reads its node exactly (PQ denseRead). It replaces
  // the linear join of the two neighbouring bins (an elbow at every bin, a step where the nearest bin changed).
  // OPT F1: a node's reading and slope once per hop, whatever the number of points between two of them; writes up to 7
  // points past the end.
  void readDense(uint32_t begin, uint32_t end) noexcept {
    const int32_t last = static_cast<int32_t>(bins) - 1;
    const int32_t b0 = cell[begin], b1 = cell[end - 1] + 1;  // the points ascend
    for (int32_t b = std::max(b0 - 1, 0); b <= std::min(b1 + 1, last); ++b) logs[static_cast<size_t>(b)] = nodeLog(b);
    for (int32_t b = b0; b <= b1; ++b) {
      const float here = logs[static_cast<size_t>(b)];
      const float a = b > 0 ? here - logs[static_cast<size_t>(b) - 1] : 0.0f, c = b < last ? logs[static_cast<size_t>(b) + 1] - here : 0.0f;
      slopes[static_cast<size_t>(b)] = a * c <= 0.0f ? 0.0f : 2.0f * a * c / (a + c);
    }
    const float *const l = logs.data(), *const s = slopes.data();
    for (uint32_t i = begin; i < end; i += kLanes) {
      const __m256i at = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(cell.data() + i));
      __m256 v = _mm256_mul_ps(_mm256_loadu_ps(h0.data() + i), _mm256_i32gather_ps(l, at, 4));
      v = _mm256_fmadd_ps(_mm256_loadu_ps(m0.data() + i), _mm256_i32gather_ps(s, at, 4), v);
      v = _mm256_fmadd_ps(_mm256_loadu_ps(h1.data() + i), _mm256_i32gather_ps(l + 1, at, 4), v);
      v = _mm256_fmadd_ps(_mm256_loadu_ps(m1.data() + i), _mm256_i32gather_ps(s + 1, at, 4), v);
      _mm256_storeu_ps(read.data() + i, v);
    }
  }

  // The power reading of a point over its span of a bin or more (PQ SpectrumGrid::readPoint).
  float readSpan(uint32_t pt) noexcept {
    const float blo = geo[pt].blo, bhi = geo[pt].bhi, bc = geo[pt].bc;
    const float width = bhi - blo;
    // Noise: the mean per reference bin over the span, or over one reference bin round the point when narrower.
    const float noise = width >= noiseBins ? noiseBins * meanPower(blo, bhi)
                                           : noiseBins * meanPower(bc - 0.5f * noiseBins, bc + 0.5f * noiseBins);
    // Tone: the strongest bin inside the span, 3-bin corrected when it is a lobe peak.
    const int32_t k0 = std::max(0, static_cast<int32_t>(std::ceil(blo)));
    const int32_t k1 = std::min(static_cast<int32_t>(bins) - 1, static_cast<int32_t>(std::floor(bhi)));
    int32_t k = k0;
    for (int32_t i = k0 + 1; i <= k1; ++i)
      if (P(i) > P(k)) k = i;
    const float tone = P(k - 1) <= P(k) && P(k + 1) <= P(k) ? sum3(k) / peak3 : P(k);
    // Tone or noise?
    const float wgt = width > static_cast<float>(2 * half + 1)
                          ? crestWeight(static_cast<int32_t>(std::floor(blo)), static_cast<int32_t>(std::ceil(bhi)))
                          : crestAt(static_cast<int32_t>(std::lround(bc)));
    return noise + wgt * (tone - noise);
  }

  // `read` for the points from `from` on. The dense ones first: what they write past their end is then written over.
  void readPoints(uint32_t from) noexcept {
    for (const Run& r : runs)
      if (r.how == How::Dense && r.end > from) readDense(std::max(r.begin, from), r.end);
    for (const Run& r : runs) {
      if (r.how == How::Dense) continue;
      for (uint32_t i = std::max(r.begin, from); i < r.end; ++i)
        read[i] = fastLog2(std::max(r.how == How::Span ? readSpan(i) : noiseBins * meanPower(geo[i].blo, geo[i].bhi), 1e-30f));
    }
  }

  uint32_t n;
  RealFft fft;
  float binHz;
  float noiseBins;
  float scale = 1.0f, peak3 = 1.5f, maxPower = 0.0f;
  uint32_t bins = 0;
  uint32_t top = 0;  // the bins run() works out (from 0)
  int32_t half = 6;
  std::vector<float> w, frame, p, crest, logs, slopes, thresholds;
  std::vector<double> prefix;
};

SpectrumAnalyzer::SpectrumAnalyzer(const SpectrumConfig& config) : cfg_(config) {
  cfg_.points = std::max<uint32_t>(cfg_.points, 2);
  cfg_.hop = std::clamp<uint32_t>(cfg_.hop, 1, cfg_.fftSize);
  const double sr = cfg_.sampleRate;
  cfg_.fMax = std::min(cfg_.fMax, static_cast<float>(0.5 * sr));
  main_ = std::make_unique<Window>(cfg_.fftSize, sr, 1.0f);
  if (cfg_.sharpLows) {
    lowN_ = std::min<uint32_t>(4 * cfg_.fftSize, 16384);
    if (lowN_ <= cfg_.fftSize) lowN_ = 0;
  }
  if (lowN_) {
    low_ = std::make_unique<Window>(lowN_, sr, static_cast<float>(lowN_) / static_cast<float>(cfg_.fftSize));
    lowEveryOther_ = lowN_ >= 8 * cfg_.hop;
  }
  histN_ = lowN_ ? lowN_ : cfg_.fftSize;
  hist_.assign(2 * static_cast<size_t>(histN_), 0.0f);
  cfg_.fMin = std::clamp(cfg_.fMin, 0.0f, 0.5f * cfg_.fMax);
  axis_ = FreqAxis(cfg_.scale, cfg_.fMin, cfg_.fMax);
  const uint32_t P = cfg_.points;
  pointHz_.resize(P);
  spanLo_.resize(P);
  spanHi_.resize(P);
  const size_t room = static_cast<size_t>(P) + kLanes;  // (the arrays read 8 points at a time run past the last)
  tilt_.assign(room, 0.0f);
  lowWeight_.assign(room, 0.0f);
  const float nyq = static_cast<float>(0.5 * sr);
  for (uint32_t p = 0; p < P; ++p) {
    const float t = static_cast<float>(p) / static_cast<float>(P - 1);
    const float dt = 0.5f / static_cast<float>(P - 1);
    pointHz_[p] = axisHz(t);
    spanLo_[p] = std::clamp(axisHz(std::max(0.0f, t - dt)), 0.0f, nyq);
    spanHi_[p] = std::clamp(axisHz(std::min(1.0f, t + dt)), 0.0f, nyq);
    if (p == 0) spanLo_[p] = std::max(0.0f, pointHz_[p] - (spanHi_[p] - pointHz_[p]));
    if (p == P - 1) spanHi_[p] = std::min(nyq, pointHz_[p] + (pointHz_[p] - spanLo_[p]));
    tilt_[p] = cfg_.tiltDbPerOct * std::log2(std::max(pointHz_[p], 1.0f) / cfg_.tiltPivotHz);
    const float u = std::clamp(std::log2(std::max(pointHz_[p], 1e-3f) / kCrossLoHz), 0.0f, 1.0f);
    lowWeight_[p] = lowN_ ? 1.0f - u * u * (3.0f - 2.0f * u) : 0.0f;
  }
  main_->prepare(spanLo_, pointHz_, spanHi_, 0.5f * cfg_.smoothingOct, room);
  if (low_) {  // the points it has a share in: the first ones (the points ascend, the weight falls)
    size_t n = 0;
    while (n < P && lowWeight_[n] > 0.0f) ++n;
    low_->prepare(std::span<const float>(spanLo_).first(n), std::span<const float>(pointHz_).first(n),
                  std::span<const float>(spanHi_).first(n), 0.5f * cfg_.smoothingOct, room);
    low_->onlyRead();
    while (mainFrom_ < P && lowWeight_[mainFrom_] >= 1.0f) ++mainFrom_;
  }
  levels_.resize(room);
  peaks_.resize(room);
  peakAge_.resize(room);
  reading_.resize(room);
  avgPow_.resize(room);
  hopSec_ = static_cast<float>(cfg_.hop / sr);
  applyLive();
  reset();
}

void SpectrumAnalyzer::applyLive() noexcept {
  attackA_ = 1.0f - std::exp(-hopSec_ / std::max(1e-6f, cfg_.attackMs * 1e-3f));
  releaseA_ = 1.0f - std::exp(-hopSec_ / std::max(1e-6f, cfg_.releaseMs * 1e-3f));
  avgA_ = cfg_.averageSeconds > 1e-4f ? 1.0f - std::exp(-hopSec_ / cfg_.averageSeconds) : 1.0f;
}

void SpectrumAnalyzer::setLive(const SpectrumLive& l) noexcept {
  const bool avgStarts = l.average && !cfg_.average;
  if (l.peakHold && !cfg_.peakHold) {  // the hold starts from what is shown now
    std::copy(levels_.begin(), levels_.end(), peaks_.begin());
    std::fill(peakAge_.begin(), peakAge_.end(), 0.0f);
  }
  cfg_.attackMs = l.attackMs;
  cfg_.releaseMs = l.releaseMs;
  cfg_.peakHold = l.peakHold;
  cfg_.holdSeconds = l.holdSeconds;
  cfg_.fallDbPerSecond = l.fallDbPerSecond;
  cfg_.average = l.average;
  cfg_.averageSeconds = l.averageSeconds;
  applyLive();
  if (avgStarts) {
    std::fill(avgPow_.begin(), avgPow_.end(), 0.0f);
    avgWeight_ = 0.0f;
  }
}

void SpectrumAnalyzer::averageDb(float* out) const noexcept {
  const uint32_t P = cfg_.points;
  if (avgWeight_ <= 1e-6f) {
    std::fill_n(out, P, cfg_.floorDb);
    return;
  }
  const float inv = 1.0f / avgWeight_;
  for (uint32_t p = 0; p < P; ++p) {
    const float pw = avgPow_[p] * inv;
    out[p] = pw > 1e-14f ? std::max(3.0102999566f * fastLog2(pw), cfg_.floorDb) : cfg_.floorDb;
  }
}

SpectrumAnalyzer::~SpectrumAnalyzer() = default;

bool SpectrumAnalyzer::carryFrom(const SpectrumAnalyzer& old) noexcept {
  if (old.cfg_.points != cfg_.points || !(old.axis_ == axis_)) return false;
  const float was = old.cfg_.floorDb;
  for (uint32_t p = 0; p < cfg_.points; ++p) {
    const float d = tilt_[p] - old.tilt_[p];  // (silence stays at the floor: it carries no tilt)
    levels_[p] = old.levels_[p] > was ? std::max(old.levels_[p] + d, cfg_.floorDb) : cfg_.floorDb;
    peaks_[p] = old.peaks_[p] > was ? std::max(old.peaks_[p] + d, cfg_.floorDb) : cfg_.floorDb;
    peakAge_[p] = old.peakAge_[p];
  }
  return true;
}

void SpectrumAnalyzer::reset() noexcept {
  std::fill(hist_.begin(), hist_.end(), 0.0f);
  histPos_ = 0;
  total_ = 0;
  sinceHop_ = 0;
  lowValid_ = false;
  std::fill(levels_.begin(), levels_.end(), cfg_.floorDb);
  std::fill(peaks_.begin(), peaks_.end(), cfg_.floorDb);
  std::fill(peakAge_.begin(), peakAge_.end(), 0.0f);
  std::fill(reading_.begin(), reading_.end(), cfg_.floorDb);
  std::fill(avgPow_.begin(), avgPow_.end(), 0.0f);
  avgWeight_ = 0.0f;
  hops_ = 0;
}

bool SpectrumAnalyzer::allBelow(float db) const noexcept {
  for (const float v : levelsDb())
    if (v > db) return false;
  return true;
}

uint32_t SpectrumAnalyzer::push(const float* x, uint32_t n) noexcept {
  uint32_t ran = 0;
  for (uint32_t i = 0; i < n; ++i) {
    float v = x[i];
    if (!std::isfinite(v)) v = 0.0f;
    hist_[histPos_] = v;
    hist_[histPos_ + histN_] = v;
    if (++histPos_ == histN_) histPos_ = 0;
    ++total_;
    if (++sinceHop_ >= cfg_.hop && total_ >= cfg_.fftSize) {
      sinceHop_ = 0;
      analyse();
      ++ran;
    }
  }
  return ran;
}

void SpectrumAnalyzer::analyse() noexcept {
  // The window of the newest histN_ samples is hist_[histPos_ … histPos_ + histN_).
  const float* newest = hist_.data() + histPos_ + histN_;  // one past the newest sample
  const bool useLow = low_ && total_ >= lowN_;
  main_->run(newest - cfg_.fftSize);
  main_->readPoints(useLow ? mainFrom_ : 0);  // below the crossover the long window alone is read
  if (useLow && (!lowEveryOther_ || !lowValid_ || (hops_ & 1u) == 0)) {  // (its reading stands until it runs again)
    low_->run(newest - lowN_);
    low_->readPoints(0);
    lowValid_ = true;
  }
  // The average counts hops with something in them (a pause between songs must not sink it).
  const bool avgOn = cfg_.average && main_->maxPower > kSoundPower;
  if (avgOn) avgWeight_ += (1.0f - avgWeight_) * avgA_;
  // OPT F1: 8 points at a time.
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f), floorDb = _mm256_set1_ps(cfg_.floorDb);
  const __m256 attack = _mm256_set1_ps(attackA_), release = _mm256_set1_ps(releaseA_), avgA = _mm256_set1_ps(avgA_);
  const __m256 hop = _mm256_set1_ps(hopSec_), hold = _mm256_set1_ps(cfg_.holdSeconds),
               fall = _mm256_set1_ps(cfg_.fallDbPerSecond * hopSec_);
  for (uint32_t i = 0; i < cfg_.points; i += kLanes) {
    __m256 lg = _mm256_loadu_ps(main_->read.data() + i);  // log2 power
    const __m256 lw = useLow ? _mm256_loadu_ps(lowWeight_.data() + i) : zero;
    const __m256 low = _mm256_cmp_ps(lw, zero, _CMP_GT_OQ);
    if (const int some = _mm256_movemask_ps(low); some != 0) {
      const __m256 only = _mm256_cmp_ps(lw, one, _CMP_GE_OQ), ll = _mm256_loadu_ps(low_->read.data() + i);
      if (_mm256_movemask_ps(only) != some) {  // the crossover octave: mixed in power
        const __m256 mix = _mm256_add_ps(_mm256_mul_ps(lw, fastExp2(ll)), _mm256_mul_ps(_mm256_sub_ps(one, lw), fastExp2(lg)));
        lg = _mm256_blendv_ps(lg, fastLog2(mix), low);
      }
      lg = _mm256_blendv_ps(lg, ll, only);
    }
    // Tilt only on signal: silence stays at the floor at every frequency.
    // 10·log10 through the fast log2 (4.5e-6 absolute in log2: 1.4e-5 dB, far below what a display shows).
    __m256 db = _mm256_add_ps(_mm256_mul_ps(_mm256_set1_ps(3.0102999566f), lg), _mm256_loadu_ps(tilt_.data() + i));
    db = _mm256_blendv_ps(floorDb, _mm256_max_ps(db, floorDb), _mm256_cmp_ps(lg, _mm256_set1_ps(kQuietLog), _CMP_GT_OQ));
    _mm256_storeu_ps(reading_.data() + i, db);
    if (avgOn) {  // the average in power, not dB: a dB mean reads a band with sparse hits low. 10^(db / 10) = 2^(db · 0.3322)
      const __m256 was = _mm256_loadu_ps(avgPow_.data() + i);
      const __m256 pw = _mm256_and_ps(fastExp2(_mm256_mul_ps(db, _mm256_set1_ps(0.33219281f))), _mm256_cmp_ps(db, floorDb, _CMP_GT_OQ));
      _mm256_storeu_ps(avgPow_.data() + i, _mm256_add_ps(was, _mm256_mul_ps(_mm256_sub_ps(pw, was), avgA)));
    }
    __m256 cur = _mm256_loadu_ps(levels_.data() + i);
    const __m256 ease = _mm256_blendv_ps(release, attack, _mm256_cmp_ps(db, cur, _CMP_GT_OQ));
    cur = _mm256_add_ps(cur, _mm256_mul_ps(_mm256_sub_ps(db, cur), ease));
    _mm256_storeu_ps(levels_.data() + i, cur);
    if (cfg_.peakHold) {
      const __m256 pk = _mm256_loadu_ps(peaks_.data() + i), held = _mm256_cmp_ps(cur, pk, _CMP_LT_OQ);  // (not a new peak)
      const __m256 age = _mm256_and_ps(held, _mm256_add_ps(_mm256_loadu_ps(peakAge_.data() + i), hop));
      const __m256 falling = _mm256_and_ps(held, _mm256_cmp_ps(age, hold, _CMP_GT_OQ));
      const __m256 to = _mm256_blendv_ps(pk, _mm256_max_ps(cur, _mm256_sub_ps(pk, fall)), falling);
      _mm256_storeu_ps(peakAge_.data() + i, age);
      _mm256_storeu_ps(peaks_.data() + i, _mm256_blendv_ps(cur, to, held));
    }
  }
  ++hops_;
}

}  // namespace pq::dsp
