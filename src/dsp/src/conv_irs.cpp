// The Convolution Reverb's built-in IRs and IR summaries (CV.2): pq/dsp/conv_irs.h.

#include "pq/dsp/conv_irs.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pq::dsp {

namespace {

constexpr double kLn1000 = 6.907755278982137;  // ln(10^3): −60 dB in amplitude

uint32_t hash32(uint32_t x) noexcept {  // lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}
// A deterministic uniform in [−1, 1) for (seed, i).
double uniform(uint32_t seed, uint32_t i) noexcept {
  return static_cast<double>(hash32(i * 2654435761u ^ hash32(seed))) / 2147483648.0 - 1.0;
}

// A second-order Butterworth section (RBJ), run in double; two in series are a Linkwitz–Riley 24 dB / octave filter.
struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  static Biquad make(bool high, double hz, double rate) noexcept {
    const double w = 2.0 * std::numbers::pi * std::clamp(hz, 1.0, 0.49 * rate) / rate;
    const double c = std::cos(w), alpha = std::sin(w) / std::numbers::sqrt2;  // sin w / 2Q, Q = 1/√2
    const double a0 = 1.0 + alpha;
    Biquad q;
    q.b0 = (high ? (1.0 + c) : (1.0 - c)) / 2.0 / a0;
    q.b1 = (high ? -(1.0 + c) : (1.0 - c)) / a0;
    q.b2 = q.b0;
    q.a1 = -2.0 * c / a0;
    q.a2 = (1.0 - alpha) / a0;
    return q;
  }
  void run(std::vector<double>& x) const noexcept {
    double z1 = 0.0, z2 = 0.0;
    for (double& v : x) {  // transposed direct form II
      const double y = b0 * v + z1;
      z1 = b1 * v - a1 * y + z2;
      z2 = b2 * v - a2 * y;
      v = y;
    }
  }
};
// Linkwitz–Riley 4th order (two Butterworth sections) in place.
void lr4(std::vector<double>& x, bool high, double hz, double rate) {
  const Biquad q = Biquad::make(high, hz, rate);
  q.run(x);
  q.run(x);
}

struct Recipe {
  double rt60;                     // the mid band's (nominal)
  std::array<double, 4> bandMul;   // each band's RT60 / rt60: < 250 Hz, 250 Hz … 4 kHz, 4 … 10 kHz, > 10 kHz
  std::array<double, 4> bandGain;  // each band's level
  double onset;                    // the diffuse part starts here (seconds)
  double buildUp;                  // its build-up time constant (seconds)
  uint32_t reflections;            // early reflections per channel (0: none)
  double erFirst, erLast;          // their span (seconds)
  double erLevel;                  // their level against the diffuse part's start
};
constexpr double kCross[3] = {250.0, 4000.0, 10000.0};

constexpr ConvBuiltinInfo kInfo[kConvBuiltinCount] = {
    {"Room", 0.55}, {"Hall", 2.6}, {"Plate", 2.0}, {"Chamber", 1.25}, {"Spring", 2.1}};
constexpr Recipe kRecipes[kConvBuiltinCount] = {
    // Room: dense early reflections, a quick build-up, the highs absorbed.
    {0.55, {1.15, 1.0, 0.75, 0.5}, {1.0, 1.0, 0.8, 0.5}, 0.004, 0.004, 24, 0.002, 0.028, 2.5},
    // Hall: long and dark, a slow build-up after sparse reflections.
    {2.6, {1.35, 1.0, 0.62, 0.38}, {1.1, 1.0, 0.65, 0.35}, 0.012, 0.025, 10, 0.012, 0.070, 1.6},
    // Plate: dense at once, bright and even.
    {2.0, {1.0, 1.0, 0.95, 0.8}, {0.7, 1.0, 1.0, 0.9}, 0.0005, 0.0006, 0, 0.0, 0.0, 0.0},
    // Chamber: hard walls, mid-forward.
    {1.25, {1.2, 1.0, 0.8, 0.55}, {0.9, 1.0, 0.75, 0.45}, 0.006, 0.010, 16, 0.004, 0.045, 2.0},
    // Spring: (the chirp train; the diffuse part a quiet bed under it)
    {2.1, {1.0, 1.0, 0.8, 0.6}, {0.6, 1.0, 0.5, 0.0}, 0.002, 0.004, 0, 0.0, 0.0, 0.0},
};

// The diffuse, band-split decay of one channel (frames n), early reflections added.
std::vector<double> diffuse(const Recipe& r, double rate, uint32_t n, uint32_t seed) {
  std::vector<double> x(n), out(n, 0.0);
  for (uint32_t i = 0; i < n; ++i) x[i] = 0.5 * (uniform(seed, i) + uniform(seed ^ 0x9E3779B9u, i));  // ≈ Gaussian-ish
  // Linkwitz–Riley tree: band 0 = LP(c0) x, rest = HP(c0) x; band 1 = LP(c1) rest … band 3 = HP(c2) of the last rest.
  std::vector<double> rest = x, band;
  for (uint32_t b = 0; b < 4; ++b) {
    if (b < 3) {
      band = rest;
      lr4(band, false, kCross[b], rate);
      lr4(rest, true, kCross[b], rate);
    } else {
      band = std::move(rest);
    }
    const double k = -kLn1000 / (r.rt60 * r.bandMul[b] * rate);
    const auto on = static_cast<uint32_t>(r.onset * rate);
    const double tau = std::max(r.buildUp * rate, 1.0);
    // exp(k·t) and exp(−(t + 1) / tau) as running products (double: no audible drift over 20 s).
    const double decayStep = std::exp(k), buildStep = std::exp(-1.0 / tau);
    double decay = 1.0, build = buildStep;
    for (uint32_t i = on; i < n; ++i, decay *= decayStep, build *= buildStep)
      out[i] += r.bandGain[b] * band[i] * decay * (1.0 - build);
  }
  // Early reflections: single taps of either sign, later ones fainter (≈ 1 / distance) and decaying with the room.
  const double k = -kLn1000 / (r.rt60 * rate);
  for (uint32_t j = 0; j < r.reflections; ++j) {
    const double u = (static_cast<double>(j) + 0.5 + 0.45 * uniform(seed + 17u, j)) / static_cast<double>(r.reflections);
    const double t = r.erFirst + (r.erLast - r.erFirst) * std::pow(u, 1.4);
    const auto i = static_cast<uint32_t>(t * rate);
    if (i >= n) continue;
    const double sign = uniform(seed + 29u, j) < 0.0 ? -1.0 : 1.0;
    const double g = r.erLevel * std::sqrt(r.erFirst / t) * (0.6 + 0.4 * std::fabs(uniform(seed + 41u, j)));
    out[i] += sign * g * std::exp(k * i);
  }
  return out;
}

// The spring's chirp train on one channel (round trip `trip` seconds).
void springTrain(std::vector<double>& out, double rt60, double trip, double rate, uint32_t seed) {
  const auto n = static_cast<uint32_t>(out.size());
  const double f0 = 4500.0, f1 = 180.0, d0 = 0.006;
  const double perTrip = std::exp(-kLn1000 * trip / rt60);  // amplitude per round trip: −60 dB over rt60
  double amp = 1.0;
  for (uint32_t k = 0;; ++k, amp *= perTrip) {
    const double at = 0.001 + trip * static_cast<double>(k) * (1.0 + 0.004 * uniform(seed, k));
    const auto i0 = static_cast<uint32_t>(at * rate);
    if (i0 >= n || amp < 1e-5) break;
    // Dispersion: each trip's chirp is longer (the high frequencies run ahead of the low ones), its energy kept.
    const double d = d0 * std::pow(static_cast<double>(k) + 1.0, 0.75);
    const auto len = static_cast<uint32_t>(d * rate);
    const double g = amp / std::sqrt(d / d0);
    const double lr = std::log(f1 / f0);
    double phase = 0.0;
    for (uint32_t i = 0; i < len && i0 + i < n; ++i) {
      const double s = static_cast<double>(i) / static_cast<double>(len);  // 0 … 1 along the chirp
      const double hz = f0 * std::exp(lr * s);                             // falling exponentially
      phase += 2.0 * std::numbers::pi * hz / rate;
      const double w = std::sin(std::numbers::pi * s);                     // a sine window
      out[i0 + i] += g * w * w * std::sin(phase);
    }
  }
}

}  // namespace

const ConvBuiltinInfo& convBuiltinInfo(ConvBuiltin k) noexcept {
  const auto i = static_cast<uint32_t>(k);
  return kInfo[i >= 1 && i <= kConvBuiltinCount ? i - 1 : static_cast<uint32_t>(kConvDefaultBuiltin) - 1];
}

ConvBuiltin convBuiltinOf(double v) noexcept {
  if (!(v >= 1.0 && v <= static_cast<double>(kConvBuiltinCount))) return kConvDefaultBuiltin;
  return static_cast<ConvBuiltin>(static_cast<uint8_t>(std::lround(v)));
}

ConvIr builtinIr(ConvBuiltin which, double rate) {
  const auto idx = static_cast<uint32_t>(convBuiltinOf(static_cast<double>(which))) - 1;
  const Recipe& r = kRecipes[idx];
  const double longest = r.rt60 * *std::max_element(r.bandMul.begin(), r.bandMul.end());
  const auto n = static_cast<uint32_t>(std::ceil((r.onset + 1.2 * longest) * rate));  // to −72 dB
  ConvIr ir;
  ir.rate = rate;
  ir.channels = 2;
  for (uint32_t c = 0; c < 2; ++c) {
    const uint32_t seed = 0xC0A70000u + idx * 16u + c;
    std::vector<double> y = diffuse(r, rate, n, seed);
    if (static_cast<ConvBuiltin>(idx + 1) == ConvBuiltin::Spring) {
      for (double& v : y) v *= 0.12;  // the bed under the chirps
      springTrain(y, r.rt60, c == 0 ? 0.031 : 0.037, rate, seed);
      lr4(y, true, 120.0, rate);
      lr4(y, false, 5000.0, rate);
    }
    ir.ch[c].resize(n);
    for (uint32_t i = 0; i < n; ++i) ir.ch[c][i] = static_cast<float>(y[i]);
  }
  normaliseIr(ir);
  return ir;
}

double measureRt60(const ConvIr& ir) {
  const uint32_t n = ir.frames();
  if (n < 64 || ir.channels == 0 || !(ir.rate > 0.0)) return 0.0;
  // The 500 Hz … 2 kHz band, its energy per frame (channels summed).
  std::vector<double> e(n, 0.0), x(n);
  for (uint32_t c = 0; c < ir.channels; ++c) {
    for (uint32_t i = 0; i < n; ++i) x[i] = ir.ch[c][i];
    lr4(x, true, 500.0, ir.rate);
    lr4(x, false, 2000.0, ir.rate);
    for (uint32_t i = 0; i < n; ++i) e[i] += x[i] * x[i];
  }
  // Schroeder: the energy still to come from each frame on, in dB of the whole.
  for (uint32_t i = n - 1; i-- > 0;) e[i] += e[i + 1];
  if (!(e[0] > 0.0)) return 0.0;
  // Least-squares lines through the frames whose decay lies in [−35, −5] dB (T30) and [−25, −5] dB (T20), every frame
  // (exact), in one pass: the dB thresholds as energies, so a frame above −5 dB costs a compare and only a fitted frame
  // takes a log.
  struct Fit {
    double sx = 0, sy = 0, sxx = 0, sxy = 0, m = 0;
    bool reached = false;
    void add(double t, double db) noexcept { sx += t, sy += db, sxx += t * t, sxy += t * db, m += 1.0; }
    double rt() const noexcept {
      if (!reached || m < 8.0) return 0.0;
      const double slope = (m * sxy - sx * sy) / (m * sxx - sx * sx);  // dB per second
      return slope < 0.0 ? -60.0 / slope : 0.0;
    }
  } t30, t20;
  const double top = e[0] * std::pow(10.0, -0.5), mid = e[0] * std::pow(10.0, -2.5), low = e[0] * std::pow(10.0, -3.5);
  const double inv = 1.0 / e[0], invRate = 1.0 / ir.rate;
  for (uint32_t i = 0; i < n; ++i) {
    if (e[i] > top) continue;
    if (e[i] < low) {
      t30.reached = t20.reached = true;
      break;
    }
    const double t = static_cast<double>(i) * invRate;
    const double db = 10.0 * std::log10(std::max(e[i] * inv, 1e-30));
    t30.add(t, db);
    if (e[i] < mid) t20.reached = true;
    else t20.add(t, db);
  }
  const double r30 = t30.rt();
  return r30 > 0.0 ? r30 : t20.rt();
}

ConvIrEnvelope convIrEnvelope(const float* const* in, uint32_t channels, uint32_t frames, double rate) {
  ConvIrEnvelope env;
  const uint32_t ch = std::min(channels, 2u);
  if (in == nullptr || ch == 0 || frames == 0 || !(rate > 0.0)) return env;
  env.seconds = static_cast<double>(frames) / rate;
  // Bin b holds the frames i with ⌊i · bins / frames⌋ = b: [⌈b · frames / bins⌉, ⌈(b + 1) · frames / bins⌉).
  const uint64_t f = frames;
  for (uint32_t b = 0; b < kConvEnvelopeBins; ++b) {
    const auto i0 = static_cast<uint32_t>((b * f + kConvEnvelopeBins - 1) / kConvEnvelopeBins);
    const auto i1 = static_cast<uint32_t>(((b + 1) * f + kConvEnvelopeBins - 1) / kConvEnvelopeBins);
    float p = 0.0f;
    for (uint32_t c = 0; c < ch; ++c)
      for (uint32_t i = i0; i < i1; ++i) p = std::max(p, std::fabs(in[c][i]));
    env.peak[b] = p;
  }
  const float top = *std::max_element(env.peak.begin(), env.peak.end());
  if (top > 0.0f)
    for (float& v : env.peak) v /= top;
  return env;
}

ConvIrSummary summariseIr(const ConvIrEnvelope& source, const ConvIr& prepared, uint64_t key) {
  ConvIrSummary s;
  s.key = key;
  s.rt60 = measureRt60(prepared);
  s.preparedSeconds = prepared.rate > 0.0 ? static_cast<double>(prepared.frames()) / prepared.rate : 0.0;
  s.peak = source.peak;
  s.seconds = source.seconds;
  return s;
}

}  // namespace pq::dsp
