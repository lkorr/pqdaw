// The frame-table builder (TMM.1): keyframes → dense frames → bake → mip levels. See frame_table_build.h.

#include "pq/dsp/frame_table_build.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <immintrin.h>
#include <numbers>
#include <string>
#include <type_traits>
#include <vector>

#include "fft_mixed.h"
#include "frame_table_ops.h"

namespace pq::dsp {

namespace {

using detail::Cd;
using detail::MixedFft;
constexpr uint32_t kH = kFrameTableMaxHarmonic;  // 1023
constexpr uint32_t kBins = kH + 1;               // c_0 … c_1023
constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr uint32_t kMaxBreakpoints = 2 * 17 + 2;

// A value with its first two derivatives (forward-mode, 2nd order), for the bake's jump analysis. The warp / fold /
// sync templates (wave_warp.h) are instantiated on it; floor and sin are found by argument-dependent lookup.
struct Jet {
  double v = 0, d1 = 0, d2 = 0;
  Jet() = default;
  Jet(double x) : v(x) {}  // NOLINT: constants in the formulas are T(c)
  Jet(double x, double a, double b) : v(x), d1(a), d2(b) {}
};
Jet operator+(Jet a, Jet b) { return {a.v + b.v, a.d1 + b.d1, a.d2 + b.d2}; }
Jet operator-(Jet a, Jet b) { return {a.v - b.v, a.d1 - b.d1, a.d2 - b.d2}; }
Jet operator*(Jet a, Jet b) { return {a.v * b.v, a.d1 * b.v + a.v * b.d1, a.d2 * b.v + 2.0 * a.d1 * b.d1 + a.v * b.d2}; }
Jet operator/(Jet a, Jet b) {
  const double q = a.v / b.v;
  const double q1 = (a.d1 - q * b.d1) / b.v;
  return {q, q1, (a.d2 - 2.0 * q1 * b.d1 - q * b.d2) / b.v};
}
bool operator<(Jet a, Jet b) { return a.v < b.v; }
Jet floor(Jet a) { return {std::floor(a.v), 0.0, 0.0}; }
Jet sin(Jet a) {
  const double s = std::sin(a.v), c = std::cos(a.v);
  return {s, c * a.d1, -s * a.d1 * a.d1 + c * a.d2};
}
Jet tanh(Jet a) {  // WT.3 (the drive): t′ = 1 − t², t″ = −2t·(1 − t²)
  const double t = std::tanh(a.v), d = 1.0 - t * t;
  return {t, d * a.d1, -2.0 * t * d * a.d1 * a.d1 + d * a.d2};
}

// The 6 weights of the interpolator at fraction x for y_{−2} … y_3 (frame_table_ops.h).
void interpWeights(double x, double* w) noexcept {
  const double z = x - 0.5;
  double e[3], o[3];
  for (int d = 0; d < 3; ++d) {
    const auto& c = detail::ft::kInterp[d];
    e[d] = c[0] + z * z * (c[2] + z * z * c[4]);
    o[d] = z * (c[1] + z * z * (c[3] + z * z * c[5]));
  }
  w[0] = e[2] + o[2];
  w[1] = e[1] + o[1];
  w[2] = e[0] + o[0];
  w[3] = e[0] - o[0];
  w[4] = e[1] - o[1];
  w[5] = e[2] - o[2];
}

// WT.5: a bake of the value stage alone (no warp, sync or phase distortion) reads every sample at its grid phase:
// bakeGroup's direct path.
bool bakeDirect(const FrameBake& b) noexcept { return b.warp == 0.0f && b.sync == 0.0f && b.pd == 0.0f; }

Error invalid(std::string msg) { return Error{ErrorCode::InvalidArgument, std::move(msg), {}}; }

// Where dense frame d of F sits (step 2): the gap's first keyframe a, the keyframe it copies when t = 0 (a, or a + 1
// when it sits on that one within kSnap), and t, its position in the gap (0: a copy).
struct DensePlace {
  uint32_t a = 0, copy = 0;
  double t = 0.0;
};
DensePlace densePlace(const FrameTableSpec& spec, uint32_t d) noexcept {
  const uint32_t keys = static_cast<uint32_t>(spec.keyframes.size());
  const uint32_t frames = spec.denseFrames;
  const double u = spec.sweep.active() ? static_cast<double>(spec.sweep.position)  // AQ.11: every frame the one cycle
                   : frames > 1        ? static_cast<double>(d) / (frames - 1)
                                       : 0.0;
  // The gap: the last keyframe at or before u whose successor is after u.
  DensePlace p;
  while (p.a + 1 < keys && static_cast<double>(spec.keyframes[p.a + 1].position) <= u) ++p.a;
  const double pa = spec.keyframes[p.a].position;
  if (p.a + 1 < keys && u > pa) p.t = (u - pa) / (static_cast<double>(spec.keyframes[p.a + 1].position) - pa);
  constexpr double kSnap = 1e-7;  // a dense frame on a keyframe (within float position rounding) is that keyframe
  p.copy = p.a;
  if (p.t > 1.0 - kSnap) p.copy = p.a + 1, p.t = 0.0;
  if (p.t <= kSnap) p.t = 0.0;
  return p;
}

// ---- WS.1: exact curves (step 7) ---------------------------------------------------------------------------------
double polyAt(const std::array<double, 4>& c, double x) noexcept { return c[0] + x * (c[1] + x * (c[2] + x * c[3])); }

// The polynomial c (in x = u - from) re-centred on x' = u - to.
std::array<double, 4> recentre(const std::array<double, 4>& c, double from, double to) noexcept {
  const double d = to - from;
  return {c[0] + d * (c[1] + d * (c[2] + d * c[3])), c[1] + d * (2.0 * c[2] + 3.0 * d * c[3]), c[2] + 3.0 * d * c[3],
          c[3]};
}

uint32_t pieceAt(const ExactCycle& e, double u) noexcept {
  uint32_t k = 0;
  while (k + 1 < e.pieces && e.start[k + 1] <= u) ++k;
  return k;
}

// (1 − t)·a + t·b; false when the merged breakpoints exceed kExactMaxPieces.
bool mergeExact(const ExactCycle& a, const ExactCycle& b, double t, ExactCycle& out) noexcept {
  ExactCycle m;
  uint32_t i = 1, j = 1, n = 0;
  m.start[0] = 0.0;
  while (true) {
    const double s = m.start[n];
    const uint32_t ka = pieceAt(a, s), kb = pieceAt(b, s);
    const std::array<double, 4> ca = recentre(a.c[ka], a.start[ka], s), cb = recentre(b.c[kb], b.start[kb], s);
    for (int q = 0; q < 4; ++q) m.c[n][q] = (1.0 - t) * ca[q] + t * cb[q];
    while (i < a.pieces && a.start[i] <= s) ++i;
    while (j < b.pieces && b.start[j] <= s) ++j;
    const double na = i < a.pieces ? a.start[i] : 1.0, nb = j < b.pieces ? b.start[j] : 1.0;
    const double next = std::min(na, nb);
    ++n;
    if (next >= 1.0) break;
    if (n >= kExactMaxPieces) return false;
    m.start[n] = next;
  }
  m.pieces = n;
  m.start[n] = 1.0;
  const std::complex<double> za = std::polar(a.sineAmp, kTwoPi * a.sineTheta);
  const std::complex<double> zb = std::polar(b.sineAmp, kTwoPi * b.sineTheta);
  const std::complex<double> z = (1.0 - t) * za + t * zb;
  m.sineAmp = std::abs(z);
  m.sineTheta = m.sineAmp > 0.0 ? std::arg(z) / kTwoPi : 0.0;
  out = m;
  return true;
}

// The integral over [0, 1] of the polynomial part (the sine's is 0).
double exactMean(const ExactCycle& e) noexcept {
  double m = 0.0;
  for (uint32_t k = 0; k < e.pieces; ++k) {
    const double w = e.start[k + 1] - e.start[k];
    const auto& c = e.c[k];
    m += w * (c[0] + w * (c[1] / 2.0 + w * (c[2] / 3.0 + w * c[3] / 4.0)));
  }
  return m;
}

// Whether e reproduces the cycle's samples (u = i / n) within 1e-6 of max(1, peak).
bool exactMatches(const ExactCycle& e, std::span<const float> cycle) noexcept {
  if (e.pieces < 1 || e.pieces > kExactMaxPieces) return false;
  float peak = 1.0f;
  for (const float v : cycle) peak = std::max(peak, std::fabs(v));
  const double tol = 1e-6 * peak;
  const double n = static_cast<double>(cycle.size());
  uint32_t k = 0;
  for (std::size_t i = 0; i < cycle.size(); ++i) {
    const double u = static_cast<double>(i) / n;
    while (k + 1 < e.pieces && e.start[k + 1] <= u) ++k;
    double v = polyAt(e.c[k], u - e.start[k]);
    if (e.sineAmp != 0.0) v += e.sineAmp * std::sin(kTwoPi * (u + e.sineTheta));
    if (!(std::fabs(v - static_cast<double>(cycle[i])) <= tol)) return false;
  }
  return true;
}

// Whether e is C1 inside (0, 1): at every interior breakpoint the value and the slope continue (within 1e-6 of their
// scale). A jump or a kink read exactly through first-order ADAA aliases far more at ×2 than the table's band-limited
// curve does (WS.1, tests/dsp/test_wave_live.cpp's alias suite: square −41 vs −90 dBFS, triangle −60 vs −107), so only
// smooth curves take the exact path.
bool exactSmooth(const ExactCycle& e) noexcept {
  for (uint32_t k = 1; k < e.pieces; ++k) {
    const double w = e.start[k] - e.start[k - 1];
    const auto& l = e.c[k - 1];
    const double v = polyAt(l, w), s = l[1] + w * (2.0 * l[2] + 3.0 * w * l[3]);
    const double vr = e.c[k][0], sr = e.c[k][1];
    if (!(std::fabs(v - vr) <= 1e-6 * std::max({1.0, std::fabs(v), std::fabs(vr)}))) return false;
    if (!(std::fabs(s - sr) <= 1e-6 * std::max({1.0, std::fabs(s), std::fabs(sr)}))) return false;
  }
  return true;
}

}  // namespace

double exactCycleValue(const ExactCycle& e, double u) noexcept {
  if (e.pieces == 0) return 0.0;
  const uint32_t k = pieceAt(e, u);
  double v = polyAt(e.c[k], u - e.start[k]);
  if (e.sineAmp != 0.0) v += e.sineAmp * std::sin(kTwoPi * (u + e.sineTheta));
  return v;
}

std::optional<ExactCycle> basicCycleExact(BasicCycle shape) noexcept {
  ExactCycle e;
  auto piece = [&](double start, double c0, double c1) {
    e.start[e.pieces] = start;
    e.c[e.pieces] = {c0, c1, 0.0, 0.0};
    ++e.pieces;
  };
  switch (shape) {
    case BasicCycle::Sine: piece(0.0, 0.0, 0.0), e.sineAmp = 1.0; break;
    case BasicCycle::Triangle: piece(0.0, 0.0, 4.0), piece(0.25, 1.0, -4.0), piece(0.75, -1.0, 4.0); break;
    case BasicCycle::Saw: piece(0.0, -1.0, 2.0); break;
    case BasicCycle::Square: piece(0.0, 1.0, 0.0), piece(0.5, -1.0, 0.0); break;
    case BasicCycle::Pulse25: piece(0.0, 1.0, 0.0), piece(0.25, -1.0, 0.0); break;
    case BasicCycle::Noise: return std::nullopt;
  }
  e.start[e.pieces] = 1.0;
  return e;
}

std::optional<ExactCycle> curveExact(const Curve& c) noexcept {
  if (!validCurve(c) || c.mode != CurveMode::Clip || c.step != 0.0 || c.output != CurveOutput::None ||
      c.segments < 1 || c.segments > kExactMaxPieces)
    return std::nullopt;
  ExactCycle e;
  e.pieces = c.segments;
  for (uint32_t i = 0; i < c.segments; ++i) {
    const SegmentCoeffs s = segmentCoeffs(c, i);
    e.start[i] = c.points[i].t;
    switch (s.shape) {
      case CurveShape::Linear: e.c[i] = {s.a, s.b, 0.0, 0.0}; break;
      case CurveShape::Power: {
        // a + b·(x/w)^q: a polynomial only for an integer q (2^bend: bend 0, 1 or log2 3).
        const double q = std::round(s.e);
        if (q < 1.0 || q > 3.0 || std::fabs(s.e - q) > 1e-12) return std::nullopt;
        e.c[i] = {s.a, 0.0, 0.0, 0.0};
        e.c[i][static_cast<size_t>(q)] = s.b * std::pow(s.c, q);
        break;
      }
      default: return std::nullopt;  // Exp, Log, SCurve, Joined: transcendental
    }
  }
  e.start[c.segments] = 1.0;
  return e;
}

struct FrameTableBuilder::Impl {
  // ---- sized arenas (allocated only when a spec needs more than the current size) ----
  double rate = 0;
  FrameTableLayout layout;
  MixedFft fftCycle;                     // 2048
  std::vector<MixedFft> fftLevel;        // per distinct level length
  std::vector<uint32_t> fftOfLevel;      // level → fftLevel index
  std::vector<std::vector<double>> preEmph;  // level → 1 / H(h / len), h ≤ H_j
  uint32_t capKeys = 0, capFrames = 0;
  std::vector<Cd> keySpec;               // capKeys × kBins
  std::vector<double> keyMag, keyArg;
  std::vector<Cd> dense;                 // capFrames × kBins
  uint32_t lastFrames = 0;
  // TMM.16: the dense frames this build computes, ascending (all of them for buildInto; a subset for buildFramesInto).
  std::vector<uint32_t> sel;             // capacity capFrames
  uint32_t selCount = 0;
  std::vector<Cd> bufIn, bufOut;         // max transform length
  std::vector<detail::Cd4> buf4In, buf4Out;  // the longest level

  // bake (step 3; WT.5: eight frames per transform, as levels())
  uint32_t bakeM = 0;
  std::vector<double> bakeEmph;          // 1 / H(h / M), h ≤ 1023
  std::vector<Cd> bakeTw;                // [b][h]: e^(−2πihb/M), b < M / 2048, h ≤ 1023
  // A Cd4 holds frames 0, 2, 4, 6 in its real lanes and 1, 3, 5, 7 in its imaginary ones. M + 2·guard: the eight
  // cycles (wrap guards each side); M: the remainders, decimated ([b][a] = sample a·R + b); kBins: spectra (bins h and
  // M − h).
  std::vector<detail::Cd4> bake4X, bakeY, bakeSpP, bakeSpN, bakeAccP, bakeAccN;
  std::vector<Cd> bakeHalf;              // e^(iπh/M), h ≤ 1023: the half-sample shift (the direct path)
  std::vector<double> tapPos[2];         // M: each sample's read position in samples of the M-point cycle (taps a, b)
  bool tapsValid = false;
  FrameBake tapsFor{};
  uint32_t tapsM = 0;
  double mixB = 0;
  uint32_t numBp = 0;
  double bp[kMaxBreakpoints]{};
  Jet bpOmega[kMaxBreakpoints][2][2]{};  // [breakpoint][left, right][tap a, b]: read phase jets at φ_b ∓ η
  double corr[kMaxBreakpoints][3]{};     // per frame: jumps of value, slope, curvature
  double corr8[8][kMaxBreakpoints][3]{};  // the eight frames of a bakeGroup
  double piece[kMaxBreakpoints][4]{};    // per frame: the correction cubic on each piece
  alignas(32) double piece8[kMaxBreakpoints][4][8]{};  // [piece][power][Cd4 slot]: the eight frames' cubics
  Cd bpPhasor[kMaxBreakpoints]{};

  Status ensure(const FrameTableSpec& spec);
  void keyframeSpectra(const FrameTableSpec& spec);
  void denseFrames(const FrameTableSpec& spec);
  void prepareTaps(const FrameBake& b);
  // Up to eight frames (null: none). `own`: each frame's bake, which differ in the value stage only (AQ.11: a sweep's).
  void bakeGroup(const FrameBake* own, Cd* const* fr);
  // BR24: a group of at most four frames, its transforms filled with more of the decimated sequences.
  template <uint32_t L, class Shape>
  void bakeNarrow(bool direct, bool two, const Shape& shape);
  bool wideOnly = false;      // tests: always eight frames a group
  uint64_t transforms = 0;    // 2048-point Cd4 transforms the bakes ran
  void jumps(const FrameBake& b, const Cd* c);
  void levels(FrameTable& out, bool antiderivative);
  void edges(FrameTable& out);
  void sines(FrameTable& out);
  void exacts(const FrameTableSpec& spec, FrameTable& out);
  // WS.1 (step 7): each keyframe's exact description (valid where keyHasExact), capKeys entries.
  std::vector<ExactCycle> keyExact;
  std::vector<uint8_t> keyHasExact;
  Status run(const FrameTableSpec& spec, FrameTable& out, bool all);  // TMM.16: the steps over `sel`
};

Status FrameTableBuilder::Impl::ensure(const FrameTableSpec& spec) {
  if (rate != spec.sampleRate) {
    auto l = frameTableLayout(spec.sampleRate);
    if (!l) return std::move(l).error();
    layout = std::move(l.value());
    rate = spec.sampleRate;
    fftLevel.clear();
    fftOfLevel.assign(layout.levels, 0);
    preEmph.assign(layout.levels, {});
    uint32_t maxLen = kKeyframeCycle;
    for (uint32_t j = 0; j < layout.levels; ++j) {
      const uint32_t len = layout.length[j];
      maxLen = std::max(maxLen, len);
      if (j == 0 || len != layout.length[j - 1]) {
        fftLevel.emplace_back();
        if (!fftLevel.back().init(len)) return Error{ErrorCode::Unknown, "frame table level length not 7-smooth", {}};
      }
      fftOfLevel[j] = static_cast<uint32_t>(fftLevel.size() - 1);
      auto& e = preEmph[j];
      e.resize(layout.top[j] + 1);
      for (uint32_t h = 0; h <= layout.top[j]; ++h) e[h] = 1.0 / frameInterpResponse(static_cast<double>(h) / len);
    }
    if (fftCycle.size() != kKeyframeCycle) fftCycle.init(kKeyframeCycle);
    if (buf4In.size() < maxLen) {
      buf4In.resize(maxLen);
      buf4Out.resize(maxLen);
    }
    if (bufIn.size() < maxLen) {
      bufIn.resize(maxLen);
      bufOut.resize(maxLen);
    }
  }
  const uint32_t keys = static_cast<uint32_t>(spec.keyframes.size());
  if (keys > capKeys) {
    capKeys = keys;
    keySpec.resize(static_cast<std::size_t>(capKeys) * kBins);
    keyMag.resize(keySpec.size());
    keyArg.resize(keySpec.size());
    keyExact.resize(capKeys);
    keyHasExact.resize(capKeys);
  }
  if (spec.denseFrames > capFrames) {
    capFrames = spec.denseFrames;
    dense.resize(static_cast<std::size_t>(capFrames) * kBins);
    sel.resize(capFrames);
  }
  if (spec.baked()) {
    const uint32_t r = frameBakeResolution(spec);
    const uint32_t m = kKeyframeCycle * r;
    if (!bakeDirect(spec.bake) && bake4X.size() < m + 2 * kFrameTableGuard) {  // (the direct path needs none)
      bake4X.resize(m + 2 * kFrameTableGuard);
      bakeY.resize(m);
      for (auto& v : tapPos) v.resize(m);
    }
    if (bakeSpP.size() < kBins) {
      for (auto* v : {&bakeSpP, &bakeSpN, &bakeAccP, &bakeAccN}) v->resize(kBins);
      bakeHalf.resize(kBins);
    }
    if (buf4In.size() < kKeyframeCycle) {  // the decimated transforms' buffers (2048 points)
      buf4In.resize(kKeyframeCycle);
      buf4Out.resize(kKeyframeCycle);
    }
    if (m != bakeM) {
      bakeM = m;
      bakeEmph.resize(kBins);
      for (uint32_t h = 0; h < kBins; ++h) bakeEmph[h] = 1.0 / frameInterpResponse(static_cast<double>(h) / m);
      for (uint32_t h = 0; h < kBins; ++h) bakeHalf[h] = std::polar(1.0, std::numbers::pi * h / m);
      bakeTw.resize(static_cast<std::size_t>(r) * kBins);
      for (uint32_t bb = 0; bb < r; ++bb)
        for (uint32_t h = 0; h < kBins; ++h)
          bakeTw[static_cast<std::size_t>(bb) * kBins + h] =
              std::polar(1.0, -kTwoPi * static_cast<double>(static_cast<uint64_t>(h) * bb % m) / m);
      tapsValid = false;
    }
  }
  return Ok{};
}

void FrameTableBuilder::Impl::keyframeSpectra(const FrameTableSpec& spec) {
  const uint32_t n = kKeyframeCycle;
  const uint32_t keys = static_cast<uint32_t>(spec.keyframes.size());
  auto gain = [&](uint32_t k) {
    if (!spec.normalise) return 1.0;
    float peak = 0;
    for (const float v : spec.keyframes[k].cycle) peak = std::max(peak, std::fabs(v));
    return peak > 0 ? 1.0 / peak : 1.0;
  };
  for (uint32_t k = 0; k < keys; k += 2) {
    const bool two = k + 1 < keys;
    const double ga = gain(k), gb = two ? gain(k + 1) : 0.0;
    const float* a = spec.keyframes[k].cycle.data();
    const float* b = two ? spec.keyframes[k + 1].cycle.data() : nullptr;
    for (uint32_t i = 0; i < n; ++i) bufIn[i] = Cd(a[i] * ga, b ? b[i] * gb : 0.0);
    fftCycle.forward(bufIn.data(), bufOut.data());
    for (uint32_t h = 0; h < kBins; ++h) {
      const Cd z = bufOut[h], zc = std::conj(bufOut[(n - h) % n]);
      const Cd ca = (z + zc) * (0.5 / n);
      const Cd cb = (z - zc) * Cd(0.0, -0.5 / n);  // (z − zc) / (2i)
      const std::size_t ia = static_cast<std::size_t>(k) * kBins + h;
      keySpec[ia] = h == 0 ? Cd(ca.real(), 0.0) : ca;
      if (two) keySpec[ia + kBins] = h == 0 ? Cd(cb.real(), 0.0) : cb;
    }
  }
  for (std::size_t i = 0; i < static_cast<std::size_t>(keys) * kBins; ++i) {
    keyMag[i] = std::abs(keySpec[i]);
    keyArg[i] = std::arg(keySpec[i]);
  }
}

void FrameTableBuilder::Impl::denseFrames(const FrameTableSpec& spec) {
  for (uint32_t si = 0; si < selCount; ++si) {
    const uint32_t d = sel[si];
    Cd* out = dense.data() + static_cast<std::size_t>(d) * kBins;
    if (spec.sweep.active() && si > 0) {  // AQ.11: one cycle for all of them (the bake below tells them apart)
      const Cd* one = dense.data() + static_cast<std::size_t>(sel[0]) * kBins;
      std::copy(one, one + kBins, out);
      continue;
    }
    const DensePlace place = densePlace(spec, d);
    const uint32_t a = place.a;
    const double t = place.t;
    const Cd* ka = keySpec.data() + static_cast<std::size_t>(place.copy) * kBins;
    if (t == 0.0) {
      std::copy(ka, ka + kBins, out);
      continue;
    }
    const Cd* kb = ka + kBins;
    const GapMode mode = spec.gaps.empty() ? GapMode::Spectral : spec.gaps[a];
    if (mode == GapMode::Crossfade) {
      for (uint32_t h = 0; h < kBins; ++h) out[h] = ka[h] + t * (kb[h] - ka[h]);
      continue;
    }
    const double* ma = keyMag.data() + static_cast<std::size_t>(a) * kBins;
    const double* aa = keyArg.data() + static_cast<std::size_t>(a) * kBins;
    out[0] = Cd(ka[0].real() + t * (kb[0].real() - ka[0].real()), 0.0);
    for (uint32_t h = 1; h < kBins; ++h) {
      const double m0 = ma[h], m1 = ma[h + kBins];
      double p0 = aa[h], p1 = aa[h + kBins];
      if (m0 == 0.0) p0 = p1;
      if (m1 == 0.0) p1 = p0;
      double dp = std::remainder(p1 - p0, kTwoPi);  // [−π, π]
      // Exactly opposite (within kOppositePhaseTol: the keyframes' float samples put rounding noise on every phase,
      // which must not pick the direction harmonic by harmonic) turns counter-clockwise (TMM.16: a saw → square
      // morph turned each odd harmonic whichever way its rounding said, an incoherent wave).
      if (std::fabs(dp) >= std::numbers::pi - kOppositePhaseTol) dp = std::numbers::pi;
      out[h] = std::polar(m0 + t * (m1 - m0), p0 + t * dp);
    }
  }
  if (spec.baked()) {
    for (uint32_t s0 = 0; s0 < selCount; s0 += 8) {  // eight frames per transform (WT.5)
      Cd* fr[8];
      FrameBake own[8];
      for (uint32_t f = 0; f < 8; ++f) {
        const bool here = s0 + f < selCount;
        fr[f] = here ? dense.data() + static_cast<std::size_t>(sel[s0 + f]) * kBins : nullptr;
        own[f] = here ? frameBakeAt(spec, sel[s0 + f]) : own[0];
      }
      bakeGroup(own, fr);
    }
  }
  if (spec.removeDc)
    for (uint32_t si = 0; si < selCount; ++si) dense[static_cast<std::size_t>(sel[si]) * kBins] = 0.0;
}

// Frame-independent part of a bake: the breakpoints, the read phases' jets beside them, and every sample's taps.
void FrameTableBuilder::Impl::prepareTaps(const FrameBake& b) {
  if (tapsValid && tapsM == bakeM && tapsFor.warpMode == b.warpMode && tapsFor.warp == b.warp &&
      tapsFor.sync == b.sync && tapsFor.pd == b.pd)
    return;
  const Shaping sh = b.shaping();
  const uint32_t m = bakeM;
  const bool two = b.warpMode == WarpMode::Mirror && b.warp != 0.0f;
  mixB = 0;
  for (uint32_t n = 0; n < (bakeDirect(b) ? 0u : m); ++n) {  // (the direct path reads no taps)
    const double phi = (n + 0.5) / m;  // half-sample grid: no sample sits on a breakpoint (φ = 0, k/s)
    const auto taps = shapedTaps(sh, phi);
    mixB = taps.mixB;
    tapPos[0][n] = taps.a * m;
    if (two) tapPos[1][n] = taps.b * m;
  }
  numBp = warpBreakpoints(b.warpMode, b.warp, b.sync, bp, kMaxBreakpoints);
  constexpr double kEta = 1e-9;
  for (uint32_t i = 0; i < numBp; ++i)
    for (int side = 0; side < 2; ++side) {
      double at = bp[i] + (side == 0 ? -kEta : kEta);
      if (at < 0.0) at += 1.0;
      const auto taps = shapedTaps(sh, Jet(at, 1.0, 0.0));
      bpOmega[i][side][0] = taps.a;
      bpOmega[i][side][1] = taps.b;
    }
  tapsFor = b;
  tapsM = m;
  tapsValid = true;
}

// The value / slope / curvature jumps of one frame's baked cycle at every breakpoint, and the piecewise cubic of
// their Bernoulli-polynomial sum (the correction subtracted before the FFT).
void FrameTableBuilder::Impl::jumps(const FrameBake& b, const Cd* c) {
  constexpr double kEta = 1e-9;
  const bool two = mixB != 0.0;
  auto xJet = [&](const Jet& w) {  // x(ω(φ)) with its φ-derivatives
    double x = c[0].real(), x1 = 0, x2 = 0;
    const Cd step = std::polar(1.0, kTwoPi * w.v);
    Cd e = step;
    for (uint32_t h = 1; h < kBins; ++h, e *= step) {
      const Cd ce = c[h] * e;
      const double hw = kTwoPi * h;
      x += 2.0 * ce.real();
      x1 += -2.0 * hw * ce.imag();     // 2 Re(i·hw·ce)
      x2 += -2.0 * hw * hw * ce.real();
    }
    return Jet(x, x1 * w.d1, x2 * w.d1 * w.d1 + x1 * w.d2);
  };
  for (uint32_t i = 0; i < numBp; ++i) {
    double lim[2][3];
    for (int side = 0; side < 2; ++side) {
      Jet v = xJet(bpOmega[i][side][0]);
      if (two) v = v * Jet(1.0 - mixB) + xJet(bpOmega[i][side][1]) * Jet(mixB);
      const Jet y = shapeValue(v, valueShape(b.fold, b.drive, b.bias));
      const double e = side == 0 ? kEta : -kEta;  // extrapolate from φ_b ∓ η to φ_b
      lim[side][0] = y.v + e * y.d1 + 0.5 * e * e * y.d2;
      lim[side][1] = y.d1 + e * y.d2;
      lim[side][2] = y.d2;
    }
    for (int k = 0; k < 3; ++k) corr[i][k] = lim[1][k] - lim[0][k];
  }
  // On piece i = [φ_i, φ_{i+1}), with u = φ − φ_i and f_b = frac(φ − φ_b) = u + δ_b:
  //   C(φ) = Σ_b D0·K1(f_b) + D1·K2(f_b) + D2·K3(f_b),  K1 = ½ − f, K2 = −(f² − f + 1/6)/2, K3 = −(f³ − 1.5f² + ½f)/6
  // (−B̃_n / n!: Fourier coefficients e^(−2πihφ_b) / (2πih)^n, unit jumps in the (n − 1)-th derivative).
  for (uint32_t i = 0; i < numBp; ++i) {
    double* p = piece[i];
    p[0] = p[1] = p[2] = p[3] = 0;
    for (uint32_t k = 0; k < numBp; ++k) {
      const double dl = bp[i] - bp[k] + (k > i ? 1.0 : 0.0);
      const double d0 = corr[k][0], d1 = corr[k][1], d2 = corr[k][2];
      p[0] += d0 * (0.5 - dl) - d1 * (dl * dl - dl + 1.0 / 6.0) / 2.0 -
              d2 * (dl * dl * dl - 1.5 * dl * dl + 0.5 * dl) / 6.0;
      p[1] += -d0 - d1 * (2.0 * dl - 1.0) / 2.0 - d2 * (3.0 * dl * dl - 3.0 * dl + 0.5) / 6.0;
      p[2] += -d1 / 2.0 - d2 * (6.0 * dl - 3.0) / 12.0;
      p[3] += -d2 / 6.0;
    }
  }
}

// WT.5: up to eight frames baked together (four Cd4 lanes × real and imaginary, as levels() packs them). The M-point
// transforms (M = 2048·R) are done as R transforms of 2048 points over the decimated sequences n = a·R + b (their
// buffers stay in L2; one M-point transform of eight frames was 80 % of the bake at R = 64): the cycles' samples
// x(a·R + b) are the inverse 2048-point transform of the spectrum twiddled by e^(2πihb/M), and the remainder's
// harmonics are Σ_b e^(−2πihb/M)·Y_b[h], Y_b the forward transform of its b-th decimated sequence (only h ≤ 1023 and
// M − h are formed). Each sample's taps and interpolation weights are computed once for the eight frames, the value
// stage runs on four frames per AVX2 register. (Before: two frames per scalar M-point transform pair.)
// BR24, NARROW: a group of one to four frames (a Wavetable of one keyframe: every step of a fold drag) leaves lanes
// empty. Those hold further decimated sequences of the same frames instead: L lanes of frames (1 or 2) times P = 4 / L
// sequences b … b + P − 1, so R / P transform pairs do the work of R. A lane's arithmetic is the same in either place
// and the sums over b keep their order: the same bits (bakeNarrow; tests/dsp/test_frame_table.cpp).
void FrameTableBuilder::Impl::bakeGroup(const FrameBake* own, Cd* const* fr) {
  using detail::Cd4;
  const FrameBake& b = own[0];  // (its warp, sync and phase distortion are every frame's)
  prepareTaps(b);
  const uint32_t m = bakeM, g = kFrameTableGuard, n0 = kKeyframeCycle, R = m / n0;
  const bool two = mixB != 0.0;
  uint32_t count = 0;
  while (count < 8 && fr[count] != nullptr) ++count;
  const uint32_t L = wideOnly || count > 4 ? 4u : count > 2 ? 2u : 1u;  // lanes of frames (R is a power of two ≥ 4)
  // No warp, sync or phase distortion (the value stage alone: fold, drive, bias): every read is at a grid phase, so
  // each decimated sequence is shaped and transformed straight from its inverse transform (at (n + ½)/M: no
  // interpolation, no M-point buffers).
  const bool direct = bakeDirect(b);
  auto slot = [](uint32_t f) { return (f / 2) + (f % 2 ? 4u : 0u); };  // frame f's double within a Cd4
  // z·t for a Cd4 z and a complex scalar t (each lane).
  auto cmul = [](const Cd4& z, Cd t) {
    const __m256d tr = _mm256_set1_pd(t.real()), ti = _mm256_set1_pd(t.imag());
    return Cd4{_mm256_fmsub_pd(z.re, tr, _mm256_mul_pd(z.im, ti)), _mm256_fmadd_pd(z.re, ti, _mm256_mul_pd(z.im, tr))};
  };
  const Cd4 zero{_mm256_setzero_pd(), _mm256_setzero_pd()};
  // 1. The eight spectra (pre-emphasised for the interpolator unless direct), packed: bin h holds A + iB, its mirror
  // conj(A) + i·conj(B).
  std::fill(bakeSpP.begin(), bakeSpP.end(), zero);
  std::fill(bakeSpN.begin(), bakeSpN.end(), zero);
  for (uint32_t lane = 0; lane < 4; ++lane) {
    const Cd* ca = fr[2 * (lane % L)];  // (narrow: the same frames in every lane)
    const Cd* cb = fr[2 * (lane % L) + 1];
    if (!ca) continue;
    double* z0 = reinterpret_cast<double*>(&bakeSpP[0]);
    z0[lane] = ca[0].real();
    z0[4 + lane] = cb ? cb[0].real() : 0.0;
    for (uint32_t h = 1; h < kBins; ++h) {
      const double e = direct ? 1.0 : bakeEmph[h];
      const Cd A = ca[h] * e, B = cb ? cb[h] * e : Cd(0.0);
      double* zp = reinterpret_cast<double*>(&bakeSpP[h]);
      double* zn = reinterpret_cast<double*>(&bakeSpN[h]);
      zp[lane] = A.real() - B.imag();
      zp[4 + lane] = A.imag() + B.real();
      zn[lane] = A.real() + B.imag();
      zn[4 + lane] = B.real() - A.imag();
    }
  }
  // 2. Each frame's jumps and correction cubics (in the frames' Cd4 slots; an absent frame's are 0).
  std::memset(piece8, 0, sizeof(piece8));
  for (uint32_t f = 0; f < 8; ++f) {
    if (!fr[f]) continue;
    jumps(own[f], fr[f]);
    std::memcpy(corr8[f], corr, sizeof(corr));
    for (uint32_t k = f; k < 8; k += 2 * L)
      for (uint32_t i = 0; i < numBp; ++i)
        for (int q = 0; q < 4; ++q) piece8[i][q][slot(k)] = piece[i][q];
  }
  // 3. y = shape(read(x)) − C at (n + ½)/M in order of n, four frames per register, stored decimated: y(a·R + b) at
  // bakeY[b·2048 + a].
  // The value stage's constants, each frame's own in its slot (AQ.11), and which frames fold and drive at all.
  struct ValueLanes {
    __m256d bias, biasNorm, offset, centre, rest, theta, norm, gain, gainNorm, folds, drives;
  };
  ValueLanes lanes[2];
  bool identity = true, biasOn = false;
  uint32_t folding = 0, driving = 0;
  {
    alignas(32) double c[11][8];
    for (uint32_t f = 0; f < 8; ++f) {
      const FrameBake& o = own[f % (2 * L)];
      const ValueShape vs = valueShape(o.fold, o.drive, o.bias);
      const double on = std::bit_cast<double>(~uint64_t{0});
      const double v[11] = {vs.bias,      vs.biasNorm, vs.offset, vs.centre,   vs.rest,
                            vs.fold.theta, vs.fold.norm, vs.gain, vs.gainNorm, vs.fold.theta != 0.0 ? on : 0.0,
                            vs.gain != 0.0 ? on : 0.0};
      for (int k = 0; k < 11; ++k) c[k][slot(f)] = v[k];
      identity = identity && vs.identity();
      biasOn = biasOn || vs.bias != 0.0;
      folding += vs.fold.theta != 0.0 ? 1u : 0u;
      driving += vs.gain != 0.0 ? 1u : 0u;
    }
    for (int o = 0; o < 2; ++o) {
      const auto at = [&](int k) { return _mm256_load_pd(c[k] + 4 * o); };
      lanes[o] = {at(0), at(1), at(2), at(3), at(4), at(5), at(6), at(7), at(8), at(9), at(10)};
    }
  }
  const __m256d half = _mm256_set1_pd(0.5);
  auto shape = [&](__m256d v, int o) {  // wave_warp.h shapeValue; o: the frames in the real (0) or imaginary (1) lanes
    if (identity) return v;
    const ValueLanes& k = lanes[o];
    __m256d u = v;
    if (biasOn) u = _mm256_mul_pd(_mm256_fmadd_pd(k.bias, _mm256_fmsub_pd(v, v, half), v), k.biasNorm);  // WT.6
    if (folding > 0) {
      const __m256d s = _mm256_mul_pd(_mm256_sin_pd(_mm256_mul_pd(_mm256_add_pd(u, k.bias), k.theta)), k.norm);
      u = folding == 8 ? s : _mm256_blendv_pd(u, s, k.folds);
    }
    if (driving == 0) return _mm256_sub_pd(u, k.offset);
    const __m256d t =
        _mm256_fmadd_pd(_mm256_tanh_pd(_mm256_mul_pd(_mm256_sub_pd(u, k.centre), k.gain)), k.gainNorm, k.rest);
    return driving == 8 ? t : _mm256_blendv_pd(_mm256_sub_pd(u, k.offset), t, k.drives);
  };
  Cd4* x = bake4X.data();  // (empty on the direct path)
  // The interpolated read of the eight cycles at a position (in samples of the M-point cycle).
  auto read = [&](double pos, __m256d& lo, __m256d& hi) {
    const double fi = std::floor(pos);
    double w[6];
    interpWeights(pos - fi, w);
    const double* y = reinterpret_cast<const double*>(x + (static_cast<int64_t>(fi) + g - 2));
    lo = _mm256_mul_pd(_mm256_set1_pd(w[0]), _mm256_loadu_pd(y));
    hi = _mm256_mul_pd(_mm256_set1_pd(w[0]), _mm256_loadu_pd(y + 4));
    for (int k = 1; k < 6; ++k) {
      const __m256d wk = _mm256_set1_pd(w[k]);
      lo = _mm256_fmadd_pd(wk, _mm256_loadu_pd(y + 8 * k), lo);
      hi = _mm256_fmadd_pd(wk, _mm256_loadu_pd(y + 8 * k + 4), hi);
    }
  };
  Cd4* dIn = buf4In.data();
  Cd4* dOut = buf4Out.data();
  // Step 4's sums: Σ_b e^(∓2πihb/M)·Y_b[h], Y_b[2048 − h] (Y_b in dOut) for h ≤ 1023 and M − h.
  std::fill(bakeAccP.begin(), bakeAccP.end(), zero);
  std::fill(bakeAccN.begin(), bakeAccN.end(), zero);
  auto add = [](Cd4& a, const Cd4& v) {
    a.re = _mm256_add_pd(a.re, v.re);
    a.im = _mm256_add_pd(a.im, v.im);
  };
  auto accumulate = [&](const Cd* tw) {
    add(bakeAccP[0], dOut[0]);
    for (uint32_t h = 1; h < kBins; ++h) {
      add(bakeAccP[h], cmul(dOut[h], tw[h]));
      add(bakeAccN[h], cmul(dOut[n0 - h], std::conj(tw[h])));
    }
  };
  if (L < 4) {
    if (L == 1) bakeNarrow<1>(direct, two, shape);
    else bakeNarrow<2>(direct, two, shape);
  } else if (direct) {
    transforms += 2 * R;
    // Per b: x((a·R + b + ½)/M) from the spectrum twiddled by e^(2πih(b + ½)/M), shaped, transformed, accumulated.
    const double(*p)[8] = piece8[0];  // one piece (the breakpoint at 0)
    for (uint32_t bb = 0; bb < R; ++bb) {
      const Cd* tw = bakeTw.data() + static_cast<std::size_t>(bb) * kBins;
      dIn[0] = bakeSpP[0];
      dIn[n0 / 2] = zero;
      for (uint32_t h = 1; h < kBins; ++h) {
        const Cd t = std::conj(tw[h]) * bakeHalf[h];  // e^(2πih(b + ½)/M)
        dIn[h] = cmul(bakeSpP[h], t);
        dIn[n0 - h] = cmul(bakeSpN[h], std::conj(t));
      }
      fftCycle.inverse(dIn, dOut);
      for (uint32_t a = 0; a < n0; ++a) {
        const __m256d u = _mm256_set1_pd((static_cast<double>(a) * R + bb + 0.5) / m - bp[0]);
        auto cubic = [&](int o) {
          __m256d c = _mm256_load_pd(p[3] + o);
          c = _mm256_fmadd_pd(c, u, _mm256_load_pd(p[2] + o));
          c = _mm256_fmadd_pd(c, u, _mm256_load_pd(p[1] + o));
          return _mm256_fmadd_pd(c, u, _mm256_load_pd(p[0] + o));
        };
        dIn[a] = Cd4{_mm256_sub_pd(shape(dOut[a].re, 0), cubic(0)), _mm256_sub_pd(shape(dOut[a].im, 1), cubic(4))};
      }
      fftCycle.forward(dIn, dOut);
      accumulate(tw);
    }
  } else {
    transforms += 2 * R;
    // The cycles at M points: x(a·R + b) for each b from one inverse 2048-point transform.
    for (uint32_t bb = 0; bb < R; ++bb) {
      const Cd* tw = bakeTw.data() + static_cast<std::size_t>(bb) * kBins;  // e^(−2πih·bb/M)
      dIn[0] = bakeSpP[0];
      dIn[n0 / 2] = zero;
      for (uint32_t h = 1; h < kBins; ++h) {
        dIn[h] = cmul(bakeSpP[h], std::conj(tw[h]));
        dIn[n0 - h] = cmul(bakeSpN[h], tw[h]);
      }
      fftCycle.inverse(dIn, dOut);
      for (uint32_t a = 0; a < n0; ++a) x[g + a * R + bb] = dOut[a];
    }
    for (uint32_t k = 0; k < g; ++k) {
      x[k] = x[m + k];
      x[g + m + k] = x[g + k];
    }
    const __m256d mb = _mm256_set1_pd(mixB), ma = _mm256_set1_pd(1.0 - mixB);
    Cd4* ys = bakeY.data();
    uint32_t pc = 0;
    for (uint32_t n = 0; n < m; ++n) {
      const double phi = (n + 0.5) / m;
      while (pc + 1 < numBp && phi >= bp[pc + 1]) ++pc;
      __m256d lo, hi;
      read(tapPos[0][n], lo, hi);
      if (two) {
        __m256d lb, hb;
        read(tapPos[1][n], lb, hb);
        lo = _mm256_fmadd_pd(lb, mb, _mm256_mul_pd(lo, ma));
        hi = _mm256_fmadd_pd(hb, mb, _mm256_mul_pd(hi, ma));
      }
      const double(*p)[8] = piece8[pc];
      const __m256d u = _mm256_set1_pd(phi - bp[pc]);
      auto cubic = [&](int o) {
        __m256d c = _mm256_load_pd(p[3] + o);
        c = _mm256_fmadd_pd(c, u, _mm256_load_pd(p[2] + o));
        c = _mm256_fmadd_pd(c, u, _mm256_load_pd(p[1] + o));
        return _mm256_fmadd_pd(c, u, _mm256_load_pd(p[0] + o));
      };
      ys[static_cast<std::size_t>(n % R) * n0 + n / R] =
          Cd4{_mm256_sub_pd(shape(lo, 0), cubic(0)), _mm256_sub_pd(shape(hi, 1), cubic(4))};
    }
    // 4. The remainders' harmonics.
    for (uint32_t bb = 0; bb < R; ++bb) {
      fftCycle.forward(ys + static_cast<std::size_t>(bb) * n0, dOut);
      accumulate(bakeTw.data() + static_cast<std::size_t>(bb) * kBins);
    }
  }
  bakeAccN[0] = bakeAccP[0];
  // Separate each lane's two real spectra; undo the half-sample shift; add the corrections exactly (each breakpoint's
  // phasor once per harmonic, for all eight frames).
  for (uint32_t h = 0; h < kBins; ++h) {
    const Cd shift = std::polar(1.0 / m, -std::numbers::pi * h / m);
    const Cd i1(0.0, h > 0 ? -1.0 / (kTwoPi * h) : 0.0);  // 1 / (2πih)
    const Cd i2 = i1 * i1, i3 = i2 * i1;
    if (h > 0)
      for (uint32_t i = 0; i < numBp; ++i) bpPhasor[i] = std::polar(1.0, -kTwoPi * h * bp[i]);
    const double* zh = reinterpret_cast<const double*>(&bakeAccP[h]);
    const double* zm = reinterpret_cast<const double*>(&bakeAccN[h]);
    for (uint32_t f = 0; f < 8; ++f) {
      if (!fr[f]) continue;
      const uint32_t lane = f / 2;
      const Cd z(zh[lane], zh[4 + lane]), zc = std::conj(Cd(zm[lane], zm[4 + lane]));
      Cd y = f % 2 ? (z - zc) * Cd(0.0, -0.5) : (z + zc) * 0.5;
      y *= shift;
      if (h > 0) {
        const auto& jmp = corr8[f];
        for (uint32_t i = 0; i < numBp; ++i) y += bpPhasor[i] * (jmp[i][0] * i1 + jmp[i][1] * i2 + jmp[i][2] * i3);
      } else {
        y = Cd(y.real(), 0.0);
      }
      fr[f][h] = y;
    }
  }
}

// The transforms of a group in L lanes of frames (bakeGroup "NARROW"; its steps 3 and 4): lane l of a Cd4 is frame lane
// l % L of the decimated sequence b0 + l / L. bakeSpP / bakeSpN and piece8 hold the frames repeated over the lanes; the
// sums go to lanes 0 … L − 1 of bakeAccP / bakeAccN. shape: bakeGroup's value stage.
template <uint32_t L, class Shape>
void FrameTableBuilder::Impl::bakeNarrow(bool direct, bool two, const Shape& shape) {
  using detail::Cd4;
  constexpr uint32_t P = 4 / L, S = 2 * L;  // sequences per transform; doubles per stored sample (L real, L imaginary)
  const uint32_t m = bakeM, g = kFrameTableGuard, n0 = kKeyframeCycle, R = m / n0;
  const Cd4 zero{_mm256_setzero_pd(), _mm256_setzero_pd()};
  const __m256d sign = _mm256_set1_pd(-0.0);
  Cd4* dIn = buf4In.data();
  Cd4* dOut = buf4Out.data();
  transforms += 2 * (R / P);
  // (bakeGroup's cmul with a twiddle per lane; conj: std::conj's.)
  const auto cmul = [](const Cd4& z, const Cd4& t) {
    return Cd4{_mm256_fmsub_pd(z.re, t.re, _mm256_mul_pd(z.im, t.im)), _mm256_fmadd_pd(z.re, t.im, _mm256_mul_pd(z.im, t.re))};
  };
  const auto conj = [&](const Cd4& z) { return Cd4{z.re, _mm256_xor_pd(z.im, sign)}; };
  // The twiddles e^(−2πihb/M) of the four lanes' sequences, at h.
  const Cd* row[4]{};
  const auto rows = [&](uint32_t b0) {
    for (uint32_t l = 0; l < 4; ++l) row[l] = bakeTw.data() + static_cast<std::size_t>(b0 + l / L) * kBins;
  };
  const auto tw = [&](uint32_t h) {
    const auto at = [&](uint32_t l) { return _mm_loadu_pd(reinterpret_cast<const double*>(row[l] + h)); };
    const __m256d a = _mm256_set_m128d(at(2), at(0)), b = _mm256_set_m128d(at(3), at(1));
    return Cd4{_mm256_unpacklo_pd(a, b), _mm256_unpackhi_pd(a, b)};
  };
  // a += each sequence's part of v, in the order of b.
  const auto addLanes = [](__m256d& a, __m256d v) {
    __m128d s = _mm256_castpd256_pd128(a);
    const __m128d lo = _mm256_castpd256_pd128(v), hi = _mm256_extractf128_pd(v, 1);
    if constexpr (L == 2) {
      s = _mm_add_pd(_mm_add_pd(s, lo), hi);
    } else {
      s = _mm_add_sd(_mm_add_sd(s, lo), _mm_unpackhi_pd(lo, lo));
      s = _mm_add_sd(_mm_add_sd(s, hi), _mm_unpackhi_pd(hi, hi));
    }
    a = _mm256_zextpd128_pd256(s);
  };
  const auto add = [&](Cd4& a, const Cd4& v) {
    addLanes(a.re, v.re);
    addLanes(a.im, v.im);
  };
  const auto accumulate = [&] {
    add(bakeAccP[0], dOut[0]);
    for (uint32_t h = 1; h < kBins; ++h) {
      const Cd4 t = tw(h);
      add(bakeAccP[h], cmul(dOut[h], t));
      add(bakeAccN[h], cmul(dOut[n0 - h], conj(t)));
    }
  };
  const auto cubicOf = [](const __m256d* c, __m256d u) {
    return _mm256_fmadd_pd(_mm256_fmadd_pd(_mm256_fmadd_pd(c[3], u, c[2]), u, c[1]), u, c[0]);
  };
  if (direct) {
    __m256d c[2][4];  // one piece (the breakpoint at 0)
    for (int o = 0; o < 2; ++o)
      for (int q = 0; q < 4; ++q) c[o][q] = _mm256_load_pd(piece8[0][q] + 4 * o);
    const __m256d half = _mm256_set1_pd(0.5), md = _mm256_set1_pd(m), at0 = _mm256_set1_pd(bp[0]);
    for (uint32_t b0 = 0; b0 < R; b0 += P) {
      rows(b0);
      dIn[0] = bakeSpP[0];
      dIn[n0 / 2] = zero;
      for (uint32_t h = 1; h < kBins; ++h) {
        // conj(tw)·e^(iπh/M), as std::complex multiplies (no fused operation).
        const Cd4 w = conj(tw(h));
        const __m256d hr = _mm256_set1_pd(bakeHalf[h].real()), hi = _mm256_set1_pd(bakeHalf[h].imag());
        const Cd4 t{_mm256_sub_pd(_mm256_mul_pd(w.re, hr), _mm256_mul_pd(w.im, hi)),
                    _mm256_add_pd(_mm256_mul_pd(w.re, hi), _mm256_mul_pd(w.im, hr))};
        dIn[h] = cmul(bakeSpP[h], t);
        dIn[n0 - h] = cmul(bakeSpN[h], conj(t));
      }
      fftCycle.inverse(dIn, dOut);
      const __m256d b = _mm256_set_pd(b0 + 3 / L, b0 + 2 / L, b0 + 1 / L, b0);
      for (uint32_t a = 0; a < n0; ++a) {
        const __m256d n = _mm256_add_pd(_mm256_set1_pd(static_cast<double>(a) * R), b);
        const __m256d u = _mm256_sub_pd(_mm256_div_pd(_mm256_add_pd(n, half), md), at0);
        dIn[a] = Cd4{_mm256_sub_pd(shape(dOut[a].re, 0), cubicOf(c[0], u)),
                     _mm256_sub_pd(shape(dOut[a].im, 1), cubicOf(c[1], u))};
      }
      fftCycle.forward(dIn, dOut);
      accumulate();
    }
    return;
  }
  // The cycles at M points, S doubles a sample, and the wrap guards.
  double* x = reinterpret_cast<double*>(bake4X.data());
  for (uint32_t b0 = 0; b0 < R; b0 += P) {
    rows(b0);
    dIn[0] = bakeSpP[0];
    dIn[n0 / 2] = zero;
    for (uint32_t h = 1; h < kBins; ++h) {
      const Cd4 t = tw(h);
      dIn[h] = cmul(bakeSpP[h], conj(t));
      dIn[n0 - h] = cmul(bakeSpN[h], t);
    }
    fftCycle.inverse(dIn, dOut);
    for (uint32_t a = 0; a < n0; ++a) {
      __m256d p = dOut[a].re, q = dOut[a].im;
      if constexpr (L == 1) {
        const __m256d lo = _mm256_unpacklo_pd(p, q), hi = _mm256_unpackhi_pd(p, q);
        p = lo, q = hi;
      }
      double* to = x + static_cast<std::size_t>(g + a * R + b0) * S;
      _mm256_storeu_pd(to, _mm256_permute2f128_pd(p, q, 0x20));
      _mm256_storeu_pd(to + 4, _mm256_permute2f128_pd(p, q, 0x31));
    }
  }
  std::memcpy(x, x + static_cast<std::size_t>(m) * S, sizeof(double) * g * S);
  std::memcpy(x + static_cast<std::size_t>(g + m) * S, x + static_cast<std::size_t>(g) * S, sizeof(double) * g * S);
  // The interpolated read of one sample (its L real, L imaginary parts), P consecutive samples to a Cd4.
  using One = std::conditional_t<L == 1, __m128d, __m256d>;
  const auto read = [&](double pos) {
    const double fi = std::floor(pos);
    double w[6];
    interpWeights(pos - fi, w);
    const double* y = x + (static_cast<int64_t>(fi) + g - 2) * static_cast<int64_t>(S);
    if constexpr (L == 1) {
      __m128d v = _mm_mul_pd(_mm_set1_pd(w[0]), _mm_loadu_pd(y));
      for (int k = 1; k < 6; ++k) v = _mm_fmadd_pd(_mm_set1_pd(w[k]), _mm_loadu_pd(y + S * k), v);
      return v;
    } else {
      __m256d v = _mm256_mul_pd(_mm256_set1_pd(w[0]), _mm256_loadu_pd(y));
      for (int k = 1; k < 6; ++k) v = _mm256_fmadd_pd(_mm256_set1_pd(w[k]), _mm256_loadu_pd(y + S * k), v);
      return v;
    }
  };
  Cd4* ys = bakeY.data();
  uint32_t pc = 0;
  for (uint32_t n = 0; n < m; n += P) {
    One v[P];
    alignas(32) double u[4];
    uint32_t pcs[P];
    for (uint32_t k = 0; k < P; ++k) {
      const double phi = (n + k + 0.5) / m;
      while (pc + 1 < numBp && phi >= bp[pc + 1]) ++pc;
      pcs[k] = pc;
      for (uint32_t l = 0; l < L; ++l) u[k * L + l] = phi - bp[pc];
      v[k] = read(tapPos[0][n + k]);
      if (two) {
        const One vb = read(tapPos[1][n + k]);
        if constexpr (L == 1) v[k] = _mm_fmadd_pd(vb, _mm_set1_pd(mixB), _mm_mul_pd(v[k], _mm_set1_pd(1.0 - mixB)));
        else v[k] = _mm256_fmadd_pd(vb, _mm256_set1_pd(mixB), _mm256_mul_pd(v[k], _mm256_set1_pd(1.0 - mixB)));
      }
    }
    __m256d lo, hi;
    if constexpr (L == 1) {
      const __m256d a = _mm256_set_m128d(v[2], v[0]), b = _mm256_set_m128d(v[3], v[1]);
      lo = _mm256_unpacklo_pd(a, b), hi = _mm256_unpackhi_pd(a, b);
    } else {
      lo = _mm256_permute2f128_pd(v[0], v[1], 0x20), hi = _mm256_permute2f128_pd(v[0], v[1], 0x31);
    }
    __m256d c[2][4];
    if (pcs[0] == pc) {
      for (int o = 0; o < 2; ++o)
        for (int q = 0; q < 4; ++q) c[o][q] = _mm256_load_pd(piece8[pc][q] + 4 * o);
    } else {  // a breakpoint among them
      for (int o = 0; o < 2; ++o)
        for (int q = 0; q < 4; ++q) {
          const auto at = [&](uint32_t l) { return piece8[pcs[l / L]][q][4 * o + l]; };
          c[o][q] = _mm256_set_pd(at(3), at(2), at(1), at(0));
        }
    }
    const __m256d uu = _mm256_load_pd(u);
    ys[static_cast<std::size_t>(n % R / P) * n0 + n / R] =
        Cd4{_mm256_sub_pd(shape(lo, 0), cubicOf(c[0], uu)), _mm256_sub_pd(shape(hi, 1), cubicOf(c[1], uu))};
  }
  for (uint32_t b0 = 0; b0 < R; b0 += P) {
    rows(b0);
    fftCycle.forward(ys + static_cast<std::size_t>(b0 / P) * n0, dOut);
    accumulate();
  }
}

// Eight frames per transform: four lanes of Cd4, each a complex signal carrying two frames (real and imaginary).
void FrameTableBuilder::Impl::levels(FrameTable& out, bool antiderivative) {
  const uint32_t g = kFrameTableGuard;
  // Pass 0: the value rows; pass 1 (Shape mode): the antiderivative's periodic part, c_h / (2πih), DC 0.
  for (int pass = 0; pass < (antiderivative ? 2 : 1); ++pass)
  for (uint32_t s0 = 0; s0 < selCount; s0 += 8) {
    const Cd* c[8];
    for (uint32_t f = 0; f < 8; ++f)
      c[f] = s0 + f < selCount ? dense.data() + static_cast<std::size_t>(sel[s0 + f]) * kBins : nullptr;
    for (uint32_t j = 0; j < layout.levels; ++j) {
      if (j > 0 && layout.offset[j] == layout.offset[j - 1]) continue;
      const uint32_t len = layout.length[j], top = layout.top[j];
      const double* e = preEmph[j].data();
      std::memset(static_cast<void*>(buf4In.data()), 0, sizeof(detail::Cd4) * len);
      for (uint32_t lane = 0; lane < 4; ++lane) {
        const Cd* ca = c[2 * lane];
        const Cd* cb = c[2 * lane + 1];
        if (!ca) break;
        // Bin h of lane L: A + iB; bin len − h: conj(A) + i·conj(B) (A, B: the two frames' pre-emphasised c_h).
        double* z0 = reinterpret_cast<double*>(&buf4In[0]);
        z0[lane] = pass == 0 ? ca[0].real() : 0.0;
        z0[4 + lane] = cb && pass == 0 ? cb[0].real() : 0.0;
        for (uint32_t h = 1; h <= top; ++h) {
          // The antiderivative of c_h·e^(2πihφ) is c_h / (2πih)·e^(2πihφ).
          const Cd s = pass == 0 ? Cd(e[h]) : Cd(0.0, -e[h] / (kTwoPi * h));  // 1 / (i·a) = −i / a
          const Cd A = ca[h] * s, B = cb ? cb[h] * s : Cd(0.0);
          double* zp = reinterpret_cast<double*>(&buf4In[h]);
          double* zn = reinterpret_cast<double*>(&buf4In[len - h]);
          zp[lane] = A.real() - B.imag();
          zp[4 + lane] = A.imag() + B.real();
          zn[lane] = A.real() + B.imag();
          zn[4 + lane] = B.real() - A.imag();
        }
      }
      fftLevel[fftOfLevel[j]].inverse(buf4In.data(), buf4Out.data());
      for (uint32_t f = 0; f < 8 && c[f]; ++f) {
        const uint32_t d = sel[s0 + f];
        float* row = pass == 0 ? out.mutableRow(d, j) : out.mutableAdRow(d, j);
        const uint32_t k = (f / 2) + (f % 2 ? 4 : 0);  // lane, then real (even f) or imaginary (odd f)
        for (uint32_t n = 0; n < len; ++n) row[n] = static_cast<float>(reinterpret_cast<const double*>(&buf4Out[n])[k]);
        for (uint32_t q = 0; q < g; ++q) {
          row[-static_cast<int32_t>(g) + static_cast<int32_t>(q)] = row[len - g + q];
          row[len + q] = row[q];
        }
      }
    }
  }
}

// TMM.8 (Shape mode): each frame's DC and each level's value at phase 0, as the readers interpolate it (z = −½ at
// index 0; the polynomial is not interpolating, so this is not row[0]).
void FrameTableBuilder::Impl::edges(FrameTable& out) {
  float* dc = out.mutableFrameDc();
  float* edge = out.mutableLevelEdge();
  const uint32_t levels = out.view().levels;
  double w[6];
  interpWeights(0.0, w);
  for (uint32_t si = 0; si < selCount; ++si) {
    const uint32_t d = sel[si];
    dc[d] = static_cast<float>(dense[static_cast<std::size_t>(d) * kBins].real());
    for (uint32_t j = 0; j < levels; ++j) {
      const float* row = out.mutableRow(d, j);
      double v = 0.0;
      for (int q = 0; q < 6; ++q) v += w[q] * row[q - 2];
      edge[static_cast<std::size_t>(d) * levels + j] = static_cast<float>(v);
    }
  }
}

// TMM.12-fix1 (step 6): when every dense frame is DC + harmonic 1 (the RMS of harmonics 2 … 1023 at most
// kFrameSineTol of the frame's peak |c_0| + 2|c_1|, at least 1: a float-rounded sine keyframe holds ≈ 1e-8), its
// coefficients for the readers' sine path: x(φ) = c_0 + 2|c_1|·cos(2πφ + arg c_1) = dc + a·sin(2π(φ + θ)),
// θ = arg c_1 / 2π + ¼ wrapped to [−½, ½) (snapped to 0 within 2^−30: a sine keyframe's float noise).
void FrameTableBuilder::Impl::sines(FrameTable& out) {
  constexpr double kFrameSineTol = 1e-7;
  const uint32_t frames = out.frames();
  for (uint32_t d = 0; d < frames; ++d) {
    const Cd* c = dense.data() + static_cast<std::size_t>(d) * kBins;
    double rest = 0.0;
    for (uint32_t h = 2; h < kBins; ++h) rest += std::norm(c[h]);
    const double peak = std::max(1.0, std::abs(c[0].real()) + 2.0 * std::abs(c[1]));
    if (!(std::sqrt(2.0 * rest) <= kFrameSineTol * peak)) {
      out.setSine(false);
      return;
    }
  }
  float* q = out.mutableSine();
  for (uint32_t d = 0; d < frames; ++d) {
    const Cd* c = dense.data() + static_cast<std::size_t>(d) * kBins;
    const double a = 2.0 * std::abs(c[1]);
    double th = a > 0.0 ? std::arg(c[1]) / kTwoPi + 0.25 : 0.0;
    th -= std::floor(th + 0.5);  // [−½, ½)
    if (std::abs(th) < 0x1p-30) th = 0.0;
    q[4 * d + 0] = static_cast<float>(c[0].real());
    q[4 * d + 1] = static_cast<float>(a);
    q[4 * d + 2] = static_cast<float>(th);
    q[4 * d + 3] = 0.0f;
  }
  out.setSine(true);
}

// WS.1 (step 7): the exact descriptions (frame_table.h "Exact curves"), every frame or none.
void FrameTableBuilder::Impl::exacts(const FrameTableSpec& spec, FrameTable& out) {
  float* q = out.mutableExact();
  if (q == nullptr) return;
  const uint32_t frames = out.frames();
  const auto keys = static_cast<uint32_t>(spec.keyframes.size());
  const bool sine = out.isSine();
  if (!sine) {
    if (spec.bake.active()) {
      out.setExact(false);
      return;
    }
    static constexpr BasicCycle kBasics[] = {BasicCycle::Saw, BasicCycle::Square, BasicCycle::Triangle,
                                             BasicCycle::Sine, BasicCycle::Pulse25};
    for (uint32_t k = 0; k < keys; ++k) {
      const Keyframe& kf = spec.keyframes[k];
      bool has = kf.exact != nullptr && exactMatches(*kf.exact, kf.cycle);
      if (has) keyExact[k] = *kf.exact;
      for (const BasicCycle b : kBasics) {
        if (has) break;
        const std::optional<ExactCycle> e = basicCycleExact(b);
        if (e && exactMatches(*e, kf.cycle)) keyExact[k] = *e, has = true;
      }
      keyHasExact[k] = has ? 1 : 0;
      if (!has || !spec.normalise) continue;
      float peak = 0;  // the gain keyframeSpectra applies
      for (const float v : kf.cycle) peak = std::max(peak, std::fabs(v));
      const double g = peak > 0 ? 1.0 / peak : 1.0;
      ExactCycle& e = keyExact[k];
      for (uint32_t p = 0; p < e.pieces; ++p)
        for (double& c : e.c[p]) c *= g;
      e.sineAmp *= g;
    }
  }
  uint32_t breaks = 0;
  bool anySine = false;
  ExactCycle e;
  for (uint32_t d = 0; d < frames; ++d) {
    if (sine) {  // step 6's {dc, a, θ}: the dense spectra themselves (after bake and removeDc)
      const float* sc = out.view().sine + 4 * static_cast<std::size_t>(d);
      e = ExactCycle{};
      e.pieces = 1;
      e.start[1] = 1.0;
      e.c[0][0] = sc[0];
      e.sineAmp = sc[1];
      e.sineTheta = sc[2];
    } else {
      const DensePlace pl = densePlace(spec, d);
      const GapMode mode = spec.gaps.empty() ? GapMode::Spectral : spec.gaps[pl.a];
      bool ok = false;
      if (pl.t == 0.0) {
        ok = keyHasExact[pl.copy] != 0;
        if (ok) e = keyExact[pl.copy];
      } else if (keyHasExact[pl.a] != 0 && keyHasExact[pl.a + 1] != 0) {
        if (mode == GapMode::Crossfade) {
          ok = mergeExact(keyExact[pl.a], keyExact[pl.a + 1], pl.t, e);
        } else if (keyExact[pl.a] == keyExact[pl.a + 1]) {  // a spectral morph between equal shapes is that shape
          e = keyExact[pl.a];
          ok = true;
        }
      }
      if (!ok || !exactSmooth(e)) {
        out.setExact(false);
        return;
      }
      if (spec.removeDc) {
        const double m = exactMean(e);
        for (uint32_t p = 0; p < e.pieces; ++p) e.c[p][0] -= m;
      }
    }
    float* f = q + static_cast<std::size_t>(d) * kExactStride;
    std::fill(f, f + kExactStride, 0.0f);
    double cum = 0.0;
    for (uint32_t k = 0; k < e.pieces; ++k) {
      const double s0 = e.start[k], w = e.start[k + 1] - s0;
      const auto& c = e.c[k];
      f[kExStart + k] = static_cast<float>(s0);
      f[kExEnd + k] = static_cast<float>(e.start[k + 1]);
      f[kExC0 + k] = static_cast<float>(c[0]);
      f[kExC1 + k] = static_cast<float>(c[1]);
      f[kExC2 + k] = static_cast<float>(c[2]);
      f[kExC3 + k] = static_cast<float>(c[3]);
      f[kExCum + k] = static_cast<float>(cum);
      cum += w * (c[0] + w * (c[1] / 2.0 + w * (c[2] / 3.0 + w * c[3] / 4.0)));
      f[kExCumEnd + k] = static_cast<float>(cum);
    }
    // (Two loops: MSVC 17.14 /O2 miscompiled the one-loop form `j + 1 < pieces ? start[j + 1] : 2`, storing 0 in
    // the first entry.)
    for (uint32_t j = 0; j < kExactMaxPieces; ++j) f[kExBreak + j] = 2.0f;
    for (uint32_t k = 1; k < e.pieces; ++k) f[kExBreak + k - 1] = static_cast<float>(e.start[k]);
    const double sn = e.sineAmp * std::sin(kTwoPi * e.sineTheta);
    const uint32_t last = e.pieces - 1;
    f[kExEdge0] = static_cast<float>(e.c[0][0] + sn);
    f[kExEdge1] = static_cast<float>(polyAt(e.c[last], 1.0 - e.start[last]) + sn);
    const double th = e.sineTheta - std::floor(e.sineTheta + 0.5);  // [−½, ½)
    f[kExSineAmp] = static_cast<float>(e.sineAmp);
    f[kExSineTh2] = static_cast<float>(2.0 * th);
    breaks = std::max(breaks, last);
    anySine = anySine || e.sineAmp != 0.0;
  }
  out.setExact(true, breaks, anySine);
}

FrameBake frameBakeAt(const FrameTableSpec& spec, uint32_t d) noexcept {
  FrameBake b = spec.bake;
  const float t = spec.denseFrames > 1 ? static_cast<float>(static_cast<double>(d) / (spec.denseFrames - 1)) : 0.0f;
  switch (spec.sweep.control) {
    case SweepControl::None: break;
    case SweepControl::Fold: b.fold = t; break;
    case SweepControl::Drive: b.drive = t; break;
    case SweepControl::Bias: b.bias = 2.0f * t - 1.0f; break;
  }
  return b;
}

uint32_t frameBakeResolution(const FrameTableSpec& spec) noexcept {
  if (!spec.baked()) return spec.bakeResolution;
  const FrameBake b = frameBakeAt(spec, spec.denseFrames - 1);  // (a sweep's last frame needs the most)
  // Estimated bandwidth of the composed read, in harmonics: 1023 × the read phase's largest slope × the fold's
  // spread (θ, its FM-like index for a full-scale input). The bake needs M ≥ 2·B (the 16× default covers sync 16×,
  // pulse width 16× and fold up to θ = 16, ⅓ of its range; bug-wavetable: fold 1, θ = 12π ≈ 37.7, takes 64×).
  double slope = 1.0 + (kSyncMaxRatio - 1.0) * b.sync;
  if (b.warp != 0.0f) {
    if (b.warpMode == WarpMode::Bend) {
      const double c = bendCurve(b.warp);
      slope *= std::max(c, 1.0 / c);
    } else if (b.warpMode == WarpMode::PulseWidth) {
      const double w = pulseWidth(b.warp);
      slope *= 0.5 / std::min(w, 1.0 - w);
    }
  }
  slope *= 1.0 + std::fabs(static_cast<double>(b.pd));  // WT.3: phase distortion's slope ≤ 1 + |pd|
  // WT.3: the bias widens the folder's input range; the drive's tanh spreads about 1 + g. WT.6: the bias's own
  // quadratic doubles the band at most (1 + |bias|).
  const double ab = std::fabs(static_cast<double>(b.bias));
  const double spread = std::max(1.0, foldShape(b.fold).theta * (1.0 + ab)) *
                        (1.0 + kDriveMaxGain * static_cast<double>(b.drive)) * (1.0 + ab);
  const double need = 2.0 * kFrameTableMaxHarmonic * slope * spread / kKeyframeCycle;
  uint32_t r = spec.bakeResolution;
  while (r < kMaxAutoBakeResolution && r < need) r *= 2;
  return r;
}

FrameTableBuilder::FrameTableBuilder() : impl_(std::make_unique<Impl>()) {}
FrameTableBuilder::~FrameTableBuilder() = default;

Status FrameTableBuilder::validate(const FrameTableSpec& spec, const FrameTable& out) {
  const auto keys = spec.keyframes.size();
  if (keys < 1 || keys > kMaxKeyframes) return invalid("frame table needs 1 to 256 keyframes");
  if (!spec.gaps.empty() && spec.gaps.size() != keys - 1) return invalid("frame table gaps must be keyframes − 1");
  for (const GapMode m : spec.gaps)
    if (m != GapMode::Spectral && m != GapMode::Crossfade) return invalid("unknown gap mode");
  float prevPos = 0.0f;
  for (std::size_t k = 0; k < keys; ++k) {
    const Keyframe& kf = spec.keyframes[k];
    if (kf.cycle.size() != kKeyframeCycle) return invalid("keyframe cycles must have 2048 samples");
    if (!(kf.position >= prevPos && kf.position <= 1.0f))
      return invalid("keyframe positions must be in [0, 1] and non-decreasing");
    prevPos = kf.position;
    for (const float v : kf.cycle) {
      if (!std::isfinite(v)) return invalid("keyframe cycle has a non-finite sample");
      if (std::fabs(v) > kMaxKeyframeSample) return invalid("keyframe cycle has a sample beyond ±64");
    }
  }
  if (spec.denseFrames < 1 || spec.denseFrames > kFrameTableMaxFrames) return invalid("dense frames must be 1 to 256");
  const FrameBake& b = spec.bake;
  if (!(b.warp >= -1.0f && b.warp <= 1.0f) || !(b.fold >= 0.0f && b.fold <= 1.0f) ||
      !(b.sync >= 0.0f && b.sync <= 1.0f) || !(b.pd >= -1.0f && b.pd <= 1.0f) || !(b.drive >= 0.0f && b.drive <= 1.0f) ||
      !(b.bias >= -1.0f && b.bias <= 1.0f) || static_cast<uint32_t>(b.warpMode) >= kWarpModeCount)
    return invalid("bake values out of range (warp, pd and bias [−1, 1], fold, sync and drive [0, 1])");
  if (spec.bakeResolution < 4 || spec.bakeResolution > 128 || !std::has_single_bit(spec.bakeResolution))
    return invalid("bake resolution must be a power of two in [4, 128]");
  if (spec.sweep.active()) {  // AQ.11
    if (spec.sweep.control > SweepControl::Bias || !(spec.sweep.position >= 0.0f && spec.sweep.position <= 1.0f))
      return invalid("a sweep's control is fold, drive or bias, its position in [0, 1]");
    if (spec.denseFrames < 2 || spec.antiderivative)
      return invalid("a swept table has two frames or more and no antiderivative");
  }
  if (out.frames() != spec.denseFrames || out.layout().sampleRate != spec.sampleRate ||
      out.hasAntiderivative() != spec.antiderivative)
    return invalid("frame table was allocated for another frame count, sample rate or mode");
  return Ok{};
}

Status FrameTableBuilder::buildInto(const FrameTableSpec& spec, FrameTable& out) {
  if (auto s = validate(spec, out); !s) return s;
  impl_->selCount = spec.denseFrames;
  if (auto s = impl_->ensure(spec); !s) return s;
  for (uint32_t d = 0; d < spec.denseFrames; ++d) impl_->sel[d] = d;
  return impl_->run(spec, out, true);
}

Status FrameTableBuilder::buildFramesInto(const FrameTableSpec& spec, FrameTable& out, std::span<const uint32_t> frames) {
  if (auto s = validate(spec, out); !s) return s;
  for (size_t i = 0; i < frames.size(); ++i) {
    if (frames[i] >= spec.denseFrames) return invalid("buildFramesInto: frame index out of range");
    if (i > 0 && frames[i] <= frames[i - 1]) return invalid("buildFramesInto: frames must be ascending and distinct");
  }
  if (frames.empty()) return Ok{};
  impl_->selCount = static_cast<uint32_t>(frames.size());
  if (auto s = impl_->ensure(spec); !s) return s;
  std::copy(frames.begin(), frames.end(), impl_->sel.begin());
  return impl_->run(spec, out, frames.size() == spec.denseFrames);
}

Status FrameTableBuilder::Impl::run(const FrameTableSpec& spec, FrameTable& out, bool all) {
  keyframeSpectra(spec);
  denseFrames(spec);
  levels(out, spec.antiderivative);
  if (all) sines(out);
  else if (out.view().sine != nullptr) out.setSine(false);  // TMM.16: the other frames' spectra are not known here
                                                             // (their rows are right: read them). WT.1: written
                                                             // only when set (parallel builds into one table).
  if (spec.antiderivative) {
    edges(out);
    exacts(spec, out);
  }
  lastFrames = spec.denseFrames;
  return Ok{};
}

Result<FrameTable> FrameTableBuilder::build(const FrameTableSpec& spec) {
  auto layout = frameTableLayout(spec.sampleRate);
  if (!layout) return std::move(layout).error();
  if (spec.denseFrames < 1 || spec.denseFrames > kFrameTableMaxFrames) return invalid("dense frames must be 1 to 256");
  auto t = FrameTable::allocate(layout.value(), spec.denseFrames, spec.antiderivative);
  if (!t) return std::move(t).error();
  if (auto s = buildInto(spec, t.value()); !s) return std::move(s).error();
  return t;
}

std::span<const std::complex<double>> FrameTableBuilder::frameSpectrum(uint32_t frame) const noexcept {
  if (frame >= impl_->lastFrames) return {};
  return {impl_->dense.data() + static_cast<std::size_t>(frame) * kBins, kBins};
}

uint32_t FrameTableBuilder::frames() const noexcept { return impl_->lastFrames; }

void FrameTableBuilder::bakeWideOnly(bool on) noexcept { impl_->wideOnly = on; }
uint64_t FrameTableBuilder::bakeTransforms() const noexcept { return impl_->transforms; }

void FrameTableBuilder::releaseLargeArenas() noexcept {
  Impl& i = *impl_;
  if (i.bake4X.size() <= kKeyframeCycle * 16 + 2 * kFrameTableGuard) return;
  // (Swapped, not `= {}`: that assigns an empty initializer list, which keeps the memory.)
  std::vector<detail::Cd4>().swap(i.bake4X);  // (ensure sizes them again for the next bake that reads taps)
  std::vector<detail::Cd4>().swap(i.bakeY);
  for (auto& v : i.tapPos) std::vector<double>().swap(v);
  i.tapsValid = false;
}

std::size_t FrameTableBuilder::bakeArenaBytes() const noexcept {
  const Impl& i = *impl_;
  std::size_t bytes = (i.bake4X.capacity() + i.bakeY.capacity()) * sizeof(detail::Cd4);
  for (const auto& v : i.tapPos) bytes += v.capacity() * sizeof(double);
  return bytes;
}

uint64_t frameTableSpecHash(const FrameTableSpec& spec) noexcept {
  // FNV-1a over 64-bit words, then a final avalanche (splitmix64).
  uint64_t h = 0xcbf29ce484222325ull;
  auto mix = [&h](uint64_t v) {
    h ^= v;
    h *= 0x100000001b3ull;
  };
  auto bits = [](float f) { return static_cast<uint64_t>(std::bit_cast<uint32_t>(f)); };
  mix(std::bit_cast<uint64_t>(spec.sampleRate));
  mix(spec.denseFrames | (static_cast<uint64_t>(spec.bakeResolution) << 32));
  mix(static_cast<uint64_t>(spec.removeDc) | static_cast<uint64_t>(spec.normalise) << 1 |
      static_cast<uint64_t>(spec.antiderivative) << 2 |
      static_cast<uint64_t>(spec.bake.warpMode) << 8);
  mix(bits(spec.bake.warp) | bits(spec.bake.fold) << 32);
  mix(bits(spec.bake.sync) | bits(spec.bake.pd) << 32);
  mix(bits(spec.bake.drive) | bits(spec.bake.bias) << 32);
  if (spec.sweep.active()) mix(static_cast<uint64_t>(spec.sweep.control) << 40 | bits(spec.sweep.position));  // AQ.11
  mix(spec.keyframes.size());
  for (std::size_t g = 0; g < spec.gaps.size(); ++g) mix(static_cast<uint64_t>(spec.gaps[g]) + (g << 8));
  for (const Keyframe& k : spec.keyframes) {
    mix(bits(k.position));
    if (k.exact != nullptr) {  // WS.1: a given exact form changes the table (step 7)
      const ExactCycle& e = *k.exact;
      mix(0x5753ull + (static_cast<uint64_t>(e.pieces) << 16));
      for (uint32_t p = 0; p <= e.pieces && p <= kExactMaxPieces; ++p) mix(std::bit_cast<uint64_t>(e.start[p]));
      for (uint32_t p = 0; p < e.pieces && p < kExactMaxPieces; ++p)
        for (const double c : e.c[p]) mix(std::bit_cast<uint64_t>(c));
      mix(std::bit_cast<uint64_t>(e.sineAmp));
      mix(std::bit_cast<uint64_t>(e.sineTheta));
    }
    const float* c = k.cycle.data();
    for (std::size_t i = 0; i + 1 < k.cycle.size(); i += 2) mix(bits(c[i]) | bits(c[i + 1]) << 32);
    if (k.cycle.size() % 2) mix(bits(c[k.cycle.size() - 1]));
  }
  h ^= h >> 30;
  h *= 0xbf58476d1ce4e5b9ull;
  h ^= h >> 27;
  h *= 0x94d049bb133111ebull;
  h ^= h >> 31;
  return h;
}

AlignedBuffer<float> basicCycle(BasicCycle shape, uint32_t n, uint64_t seed) {
  AlignedBuffer<float> c(n);
  if (shape == BasicCycle::Noise) {
    uint64_t z = seed * 0x9E3779B97F4A7C15ull + 0x5DEECE66Dull;
    std::vector<double> v(n);
    double mean = 0.0;
    for (uint32_t i = 0; i < n; ++i) {
      z = z * 6364136223846793005ull + 1442695040888963407ull;  // PCG's LCG step
      v[i] = static_cast<double>(z >> 11) / 9007199254740992.0 * 2.0 - 1.0;
      mean += v[i];
    }
    mean /= n;
    double peak = 0.0;
    for (double& x : v) {
      x -= mean;
      peak = std::max(peak, std::fabs(x));
    }
    for (uint32_t i = 0; i < n; ++i) c[i] = static_cast<float>(peak > 0 ? v[i] / peak : 0.0);
    return c;
  }
  for (uint32_t i = 0; i < n; ++i) {
    const double ph = static_cast<double>(i) / n;
    double v = 0;
    switch (shape) {
      case BasicCycle::Sine: v = std::sin(kTwoPi * ph); break;
      case BasicCycle::Triangle: v = ph < 0.25 ? 4.0 * ph : ph < 0.75 ? 2.0 - 4.0 * ph : 4.0 * ph - 4.0; break;
      case BasicCycle::Saw: v = 2.0 * ph - 1.0; break;
      case BasicCycle::Square: v = ph < 0.5 ? 1.0 : -1.0; break;
      case BasicCycle::Pulse25: v = ph < 0.25 ? 1.0 : -1.0; break;
      case BasicCycle::Noise: break;
    }
    c[i] = static_cast<float>(v);
  }
  return c;
}

}  // namespace pq::dsp
