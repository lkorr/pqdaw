// The Stereo Imager's L / R EQ design (SI.1): pq/dsp/imager.h.
#include "pq/dsp/imager.h"

#include "pq/dsp/atom_state.h"  // SI.7: kSideBandLoOffHz, kSideBandHiOffHz, kSideBandMeetOctaves

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace pq::dsp {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kFloorGain = 0.003981071705534973;  // 10^(kImagerFloorDb / 20)
static_assert(kImagerFloorDb == -48.0);

// In-place radix-2 complex FFT in double (n a power of two; inverse: unscaled conjugate transform). Design only.
void fft(std::vector<double>& re, std::vector<double>& im, bool inverse) {
  const size_t n = re.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      std::swap(re[i], re[j]);
      std::swap(im[i], im[j]);
    }
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const double ang = (inverse ? 2.0 : -2.0) * kPi / static_cast<double>(len);
    const size_t half = len / 2;
    for (size_t k = 0; k < half; ++k) {
      const double wr = std::cos(ang * static_cast<double>(k)), wi = std::sin(ang * static_cast<double>(k));
      for (size_t i = k; i < n; i += len) {
        const size_t j = i + half;
        const double tr = re[j] * wr - im[j] * wi, ti = re[j] * wi + im[j] * wr;
        re[j] = re[i] - tr;
        im[j] = im[i] - ti;
        re[i] += tr;
        im[i] += ti;
      }
    }
  }
}

// The symmetric taps (length 2h + 1) of the zero-phase response `gain` (M / 2 + 1 bins), Hann-windowed.
std::vector<double> linearTaps(const std::vector<double>& gain, uint32_t h) {
  const size_t M = (gain.size() - 1) * 2;
  std::vector<double> re(M), im(M, 0.0);
  for (size_t k = 0; k <= M / 2; ++k) re[k] = gain[k];
  for (size_t k = 1; k < M / 2; ++k) re[M - k] = gain[k];
  fft(re, im, true);
  std::vector<double> taps(2 * static_cast<size_t>(h) + 1);
  const double inv = 1.0 / static_cast<double>(M);
  for (int64_t n = -static_cast<int64_t>(h); n <= static_cast<int64_t>(h); ++n) {
    const double w = 0.5 * (1.0 + std::cos(kPi * static_cast<double>(n) / static_cast<double>(h + 1)));
    taps[static_cast<size_t>(n + h)] = re[static_cast<size_t>((n + static_cast<int64_t>(M)) % static_cast<int64_t>(M))] * inv * w;
  }
  return taps;
}

// The minimum-phase taps (the first `taps.size()`) with the magnitudes of `taps`, on a grid of M bins.
std::vector<double> minimumTaps(const std::vector<double>& taps, size_t M) {
  std::vector<double> re(M, 0.0), im(M, 0.0);
  std::copy(taps.begin(), taps.end(), re.begin());
  fft(re, im, false);
  for (size_t k = 0; k < M; ++k) {
    re[k] = std::log(std::max(std::hypot(re[k], im[k]), 1e-9));
    im[k] = 0.0;
  }
  fft(re, im, true);  // the real cepstrum · M
  const double inv = 1.0 / static_cast<double>(M);
  for (size_t n = 0; n < M; ++n) {
    const double fold = n == 0 || n == M / 2 ? 1.0 : n < M / 2 ? 2.0 : 0.0;
    re[n] *= inv * fold;
    im[n] = 0.0;
  }
  fft(re, im, false);  // log of the minimum-phase response
  for (size_t k = 0; k < M; ++k) {
    const double m = std::exp(re[k]);
    re[k] = m * std::cos(im[k]);
    im[k] = m * std::sin(im[k]);
  }
  fft(re, im, true);
  std::vector<double> out(taps.size());
  const size_t N = out.size(), fade = std::max<size_t>(N / 8, 1);
  for (size_t n = 0; n < N; ++n) {
    const double w = n + fade < N ? 1.0 : 0.5 * (1.0 + std::cos(kPi * static_cast<double>(n - (N - fade)) / static_cast<double>(fade)));
    out[n] = re[n] * inv * w;
  }
  return out;
}

}  // namespace

void sanitiseImagerNodes(std::vector<ImagerNode>& nodes) {
  std::erase_if(nodes, [](const ImagerNode& n) { return !std::isfinite(n.freq) || !std::isfinite(n.pan); });
  for (ImagerNode& n : nodes) {
    n.freq = std::clamp(n.freq, kImagerMinHz, kImagerMaxHz);
    n.pan = std::clamp(n.pan, -1.0, 1.0);
  }
  std::stable_sort(nodes.begin(), nodes.end(), [](const ImagerNode& a, const ImagerNode& b) { return a.freq < b.freq; });
  std::vector<ImagerNode> out;
  for (const ImagerNode& n : nodes) {
    if (!out.empty() && n.freq <= out.back().freq * 1.0001) out.back().pan = n.pan;  // (the last of a cluster)
    else out.push_back(n);
  }
  if (out.size() > kImagerMaxNodes) out.resize(kImagerMaxNodes);
  nodes = std::move(out);
}

double imagerPan(std::span<const ImagerNode> nodes, double hz) noexcept {  // RT-safe
  const size_t n = nodes.size();
  if (n == 0) return 0.0;
  if (n == 1 || !(hz > nodes.front().freq)) return nodes.front().pan;
  if (hz >= nodes.back().freq) return nodes.back().pan;
  size_t i = 0;
  while (i + 2 < n && hz >= nodes[i + 1].freq) ++i;  // the segment [i, i + 1]
  // Fritsch–Carlson tangents over x = ln f: the harmonic mean of the neighbouring slopes where they agree in sign,
  // else 0; the end tangents the one-sided three-point estimate, limited (no overshoot).
  auto x = [&](size_t k) { return std::log(nodes[k].freq); };
  auto slope = [&](size_t k) { return (nodes[k + 1].pan - nodes[k].pan) / (x(k + 1) - x(k)); };
  auto tangent = [&](size_t k) {
    if (n == 2) return slope(0);
    if (k == 0 || k == n - 1) {
      const size_t a = k == 0 ? 0 : n - 2, b = k == 0 ? 1 : n - 3;  // the end segment, the one next to it
      const double h0 = x(a + 1) - x(a), h1 = x(b + 1) - x(b), d0 = slope(a), d1 = slope(b);
      double m = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
      if (m * d0 <= 0.0) m = 0.0;
      else if (d0 * d1 <= 0.0 && std::fabs(m) > 3.0 * std::fabs(d0)) m = 3.0 * d0;
      return m;
    }
    const double d0 = slope(k - 1), d1 = slope(k);
    if (d0 * d1 <= 0.0) return 0.0;
    const double h0 = x(k) - x(k - 1), h1 = x(k + 1) - x(k);
    const double w0 = 2.0 * h1 + h0, w1 = h1 + 2.0 * h0;
    return (w0 + w1) / (w0 / d0 + w1 / d1);
  };
  const double x0 = x(i), hx = x(i + 1) - x0, t = (std::log(hz) - x0) / hx;
  const double m0 = tangent(i), m1 = tangent(i + 1), y0 = nodes[i].pan, y1 = nodes[i + 1].pan;
  const double t2 = t * t, t3 = t2 * t;
  const double y = (2.0 * t3 - 3.0 * t2 + 1.0) * y0 + (t3 - 2.0 * t2 + t) * hx * m0 + (-2.0 * t3 + 3.0 * t2) * y1 + (t3 - t2) * hx * m1;
  return std::clamp(y, std::min(y0, y1), std::max(y0, y1));
}

double imagerPanEff(const ImagerCurve& c, double scale, double hz) noexcept {  // RT-safe
  return std::clamp(scale * imagerPan(c.nodes, hz), -1.0, 1.0);
}

double sideBandGain(double hz, double lo, double hi) noexcept {
  const bool low = lo > static_cast<double>(kSideBandLoOffHz), high = hi < static_cast<double>(kSideBandHiOffHz);
  if (!low && !high) return 1.0;
  auto passed = [](double k) { return 1.0 / (1.0 + 1.0 / std::max(k * k * k * k, 1e-30)); };
  const double apart = std::log2((high ? std::max(hi, 20.0) : 20000.0) / (low ? std::min(lo, 20000.0) : 20.0));
  return (low ? passed(hz / lo) : 1.0) * (high ? passed(std::max(hi, 20.0) / hz) : 1.0) * std::clamp(apart / kSideBandMeetOctaves, 0.0, 1.0);
}

ImagerGains imagerGains(double pEff, bool boost) noexcept {  // RT-safe
  const double p = std::clamp(pEff, -1.0, 1.0);
  if (p == 0.0) return {1.0, 1.0};
  const double th = (p + 1.0) * (kPi / 4.0);
  ImagerGains g{std::numbers::sqrt2 * std::cos(th), std::numbers::sqrt2 * std::sin(th)};
  if (!boost) {
    const double top = std::max(g.l, g.r);
    g.l /= top;
    g.r /= top;
    (g.l > g.r ? g.l : g.r) = 1.0;
  }
  g.l = std::max(g.l, kFloorGain);
  g.r = std::max(g.r, kFloorGain);
  return g;
}

bool imagerFlat(const ImagerCurve& c) noexcept {
  return std::all_of(c.nodes.begin(), c.nodes.end(), [](const ImagerNode& n) { return n.pan == 0.0; });
}

uint32_t imagerLatencyFrames(double rate) noexcept {
  return static_cast<uint32_t>(std::max(8.0, std::round(kImagerLatencySeconds * rate)));
}

uint32_t imagerTaps(double rate) noexcept { return 2 * imagerLatencyFrames(rate) + 1; }

ImagerDesign designImager(const ImagerCurve& curve, double scale, ImagerMode mode, double rate) {
  ImagerDesign d;
  const uint32_t h = imagerLatencyFrames(rate);
  d.latency = mode == ImagerMode::Linear ? h : 0u;
  d.flat = imagerFlat(curve) || scale == 0.0 || !std::isfinite(scale);
  d.ir.channels = 2;
  d.ir.rate = rate;
  if (d.flat) {  // exact: the identity, or a pure delay
    for (auto& ch : d.ir.ch) {
      ch.assign(d.latency + 1, 0.0f);
      ch.back() = 1.0f;
    }
    return d;
  }
  const size_t N = 2 * static_cast<size_t>(h) + 1, M = std::bit_ceil(8 * N);
  std::vector<double> gain[2];
  gain[0].resize(M / 2 + 1);
  gain[1].resize(M / 2 + 1);
  for (size_t k = 0; k <= M / 2; ++k) {
    const ImagerGains g = imagerGains(imagerPanEff(curve, scale, static_cast<double>(k) * rate / static_cast<double>(M)), curve.boost);
    gain[0][k] = g.l;
    gain[1][k] = g.r;
  }
  for (uint32_t c = 0; c < 2; ++c) {
    std::vector<double> taps = linearTaps(gain[c], h);
    if (mode == ImagerMode::Minimum) taps = minimumTaps(taps, M);
    d.ir.ch[c].resize(N);
    for (size_t i = 0; i < N; ++i) d.ir.ch[c][i] = static_cast<float>(taps[i]);
  }
  return d;
}

ImagerFamily designImagerFamily(const ImagerCurve& curve, ImagerMode mode, double rate) {
  ImagerFamily f;
  f.latency = mode == ImagerMode::Linear ? imagerLatencyFrames(rate) : 0u;
  auto fam = std::make_shared<ConvFamily>();
  if (imagerFlat(curve)) {  // one unit impulse: the copy / pure delay, whatever the scale
    f.flat = true;
    fam->kernels.push_back(ConvKernel::build(designImager(curve, 0.0, mode, rate).ir));
    fam->entries.push_back({0, false});
    f.family = std::move(fam);
    return f;
  }
  // Kernel j: scale j · step (j = 0 … half); kernel 0 the identity, padded to N taps (no unit-impulse path: one layout).
  const double step = imagerFamilyStep(mode);
  const uint32_t entries = imagerFamilyEntries(mode), half = (entries - 1) / 2;
  const size_t N = imagerTaps(rate);
  for (uint32_t j = 0; j <= half; ++j) {
    ImagerDesign d = designImager(curve, step * j, mode, rate);
    for (auto& ch : d.ir.ch) ch.resize(N, 0.0f);
    fam->kernels.push_back(ConvKernel::build(d.ir));
  }
  // Entry e: scale −2 + e · step: from the middle up kernel e − half as designed, below it kernel half − e mirrored.
  for (uint32_t e = 0; e < entries; ++e)
    fam->entries.push_back(e >= half ? ConvFamily::Entry{static_cast<uint16_t>(e - half), false}
                                     : ConvFamily::Entry{static_cast<uint16_t>(half - e), true});
  f.family = std::move(fam);
  return f;
}

}  // namespace pq::dsp
