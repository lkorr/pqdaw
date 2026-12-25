// EQ.1: the svf atom's designer and exact response (pq/dsp/svf_design.h has the conventions and the references).

#include "pq/dsp/svf_design.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pq::dsp {

namespace {

using cd = std::complex<double>;
constexpr double kPi = std::numbers::pi;
constexpr double kSqrtHalf = 0.70710678118654752;
constexpr double kMatchedMin = 0.01;  // design pole frequency (rad/sample) below which a section is bilinear

struct Clean {
  SvfMode mode;
  bool matched;
  uint32_t n;
  double w0, q, db;
};
uint32_t protos(const Clean& c, SvfProto* out) noexcept;

Clean sanitise(const SvfParams& p) noexcept {
  Clean c{};
  c.mode = static_cast<uint32_t>(p.mode) < kSvfModeCount ? p.mode : SvfMode::Lowpass;
  c.matched = p.prewarp != SvfPrewarp::Bilinear;
  c.n = svfSectionCount(c.mode, p.stages);
  const double sr = std::isfinite(p.sampleRate) && p.sampleRate > 0.0 ? p.sampleRate : 48000.0;
  const double fc = std::isnan(p.cutoffHz) ? 1000.0 : std::clamp(p.cutoffHz, 1e-3, 0.49 * sr);
  c.w0 = 2.0 * kPi * fc / sr;
  c.q = std::isnan(p.q) ? kSqrtHalf : std::clamp(p.q, 0.01, 100.0);
  c.db = std::isnan(p.gainDb) ? 0.0 : std::clamp(p.gainDb, -120.0, 120.0);
  return c;
}

// Butterworth-spread Q of section k (0-based) of n, the highest-Q one (k = n − 1) scaled by q / √½ (n = 1: q).
double spreadQ(uint32_t k, uint32_t n, double q) noexcept {
  if (n == 1) return q;
  const double qk = 1.0 / (2.0 * std::cos((2.0 * k + 1.0) * kPi / (4.0 * n)));
  return k + 1 == n ? qk * (q / kSqrtHalf) : qk;
}

// Section k of n in the cascade takes spread index 0, n − 1, 1, n − 2, … (lowest Q, highest, next lowest, …): the
// partial products of the sections then stay small, which keeps the float recursion's rounding noise, amplified by the
// sections after it, small (a 64-section Butterworth: max partial gain 2e4 instead of 7e8 either way sorted).
uint32_t interleaved(uint32_t k, uint32_t n) noexcept { return k % 2 == 0 ? k / 2 : n - 1 - k / 2; }

// Impulse-invariant poles of s² + s·wp/qp + wp² (Vicanek eq. 12) as the sums the designs need, computed without
// cancellation: P = 1 + a1 + a2, M = 1 − a1 + a2, a2, and 1 − a2.
struct Poles {
  double P, M, a2, omA2;
};
Poles matchedPoles(double wp, double qp) noexcept {
  const double z = 1.0 / (2.0 * qp);  // damping
  Poles r{};
  if (z < 1.0) {
    // CX.1: e from om (1 − om: e is near 1 where om is small, so it loses nothing), and 1 − e² = om·(1 + e) below:
    // one expm1 instead of an exp and two expm1 (a phaser designs every frame).
    const double om = -std::expm1(-z * wp), e = 1.0 - om;
    const double th = wp * std::sqrt(1.0 - z * z);
    const double sh = std::sin(0.5 * th), ch = std::cos(0.5 * th);
    r.P = om * om + 4.0 * e * sh * sh;
    r.M = om * om + 4.0 * e * ch * ch;
    r.a2 = e * e;
    r.omA2 = om * (1.0 + e);
  } else {  // real poles e^(−α1), e^(−α2), α1 = (z − √(z²−1))·wp written as wp / (z + √(z²−1))
    const double s = std::sqrt(z * z - 1.0);
    const double al1 = wp / (z + s), al2 = (z + s) * wp;
    // CX.1: p = 1 + (p − 1) from the expm1 the sums need, and 1 − p1·p2 = −(m1 + m2 + m1·m2) (same signs: no
    // cancellation): two expm1 instead of two exp and three expm1.
    const double m1 = std::expm1(-al1), m2 = std::expm1(-al2);
    const double p1 = 1.0 + m1, p2 = 1.0 + m2;
    r.P = m1 * m2;
    r.M = (1.0 + p1) * (1.0 + p2);
    r.a2 = p1 * p2;
    r.omA2 = -(m1 + m2 + m1 * m2);
  }
  return r;
}

// |analog prototype|² at ω (no inversion).
double protoMag2(const SvfProto& p, double w) noexcept {
  const double x = w / p.wp;
  const double nr = p.cLp - p.cHp * x * x, ni = p.cBp * x;
  const double dr = 1.0 - x * x, di = x / p.qp;
  return (nr * nr + ni * ni) / (dr * dr + di * di);
}

SvfSection identity(double tanHalf, double qp) noexcept {
  SvfSection s{};
  s.g = tanHalf;
  s.k = 1.0 / qp;
  s.cHp = s.cBp = s.cLp = 0.0;
  s.cX = 1.0;
  return s;
}

// 1 / H in SVF form (svf_design.h): the poles become the zeros. Needs cLp, cHp > 0 (a boost bell / shelf).
SvfSection invert(const SvfSection& s) noexcept {
  const double cl = std::max(s.cLp, 1e-300), ch = std::max(s.cHp, 1e-300);
  const double r = std::sqrt(cl * ch);
  SvfSection o{};
  o.g = s.g * std::sqrt(cl / ch);
  // The boost's zeros are minimum phase (Vicanek eq. 28), so k' > 0. A shelf's are damped like its prototype's
  // (shelfZeros), a bell's by its exact conditions; 1e-5 only keeps the division from ever giving a marginal filter.
  o.k = std::max(s.cBp / r, 1e-5);
  o.cHp = 1.0 / ch;
  o.cBp = s.k / r;
  o.cLp = 1.0 / cl;
  o.cX = 0.0;
  return o;
}

SvfSection bilinear(const SvfProto& p, double tanHalf) noexcept {  // tanHalf = tan(wc / 2)
  SvfSection s{};
  s.g = tanHalf * (p.wp / p.wc);
  s.k = 1.0 / p.qp;
  s.cHp = p.cHp;
  s.cBp = p.cBp;
  s.cLp = p.cLp;
  s.cX = 0.0;
  return s;
}

// Least-squares fit of B1, B2 (Vicanek eq. 25) to the prototype for a shelf, B0 fixed (exact DC gain). False: it has none to give.
// f1 and f2 = 4·f0·f1 are all but the same function low down, so fitted as they stand they come out as small differences that
// rounding fills: a sharp shelf at 80 Hz got a peak up to 6 dB too high (SH.2). f2 − 4·f1 = −4·f1² in place of f2 is the same
// fit, for C1 = B1 + 4·B2 and B2.
bool shelfFit(const SvfProto& p, const Poles& pl, double B0, double& B1, double& C1) noexcept {
  const double A0 = pl.P * pl.P, A1 = pl.M * pl.M, A2 = -4.0 * pl.a2;
  constexpr int kN = 16;
  const double lo = std::log(std::min(0.25 * p.wp, 0.5 * kPi)), hi = std::log(kPi);
  double s11 = 0, s12 = 0, s22 = 0, r1 = 0, r2 = 0;
  for (int i = 0; i < kN; ++i) {
    const double w = i + 1 == kN ? kPi : std::exp(lo + (hi - lo) * i / (kN - 1));
    const double sh = std::sin(0.5 * w), ch = std::cos(0.5 * w);
    const double f1 = sh * sh, f0 = ch * ch, f2 = 4.0 * f0 * f1;
    const double T = protoMag2(p, w) * (A0 * f0 + A1 * f1 + A2 * f2);
    const double u = f1 / T, v = -4.0 * f1 * u, b = 1.0 - B0 * f0 / T;
    s11 += u * u;
    s12 += u * v;
    s22 += v * v;
    r1 += u * b;
    r2 += v * b;
  }
  const double det = s11 * s22 - s12 * s12;
  C1 = (r1 * s22 - r2 * s12) / det;
  B1 = C1 - 4.0 * (s11 * r2 - s12 * r1) / det;
  return det > 0.0 && B1 > 0.0 && std::isfinite(B1) && std::isfinite(C1);
}

// The output mix from B0, B1, B2 with Vicanek's minimum-phase root (eq. 29): cLp = √B0 / P, cHp = √B1 / M, cBp = 2·√(W² + B2) / (g·M).
void mixFromB(const Poles& pl, double B0, double B1, double B2, SvfSection& s) noexcept {
  B1 = std::max(B1, 0.0);
  const double r0 = std::sqrt(std::max(B0, 0.0)), r1 = std::sqrt(B1);
  const double W = 0.5 * (r0 + r1);
  s.cLp = r0 / pl.P;
  s.cHp = r1 / pl.M;
  s.cBp = 2.0 * std::sqrt(std::max(W * W + B2, 0.0)) / (s.g * pl.M);
}

// SH.1: a shelf's zeros (a High Shelf up and a Low Shelf down turn them into POLES: invert), its poles in s.g, s.k. The fit
// sees 16 frequencies. A zero sharper than they are apart lies between two of them unseen and came out with any damping,
// down to none: a filter that rang for a minute, its peak 70 dB too high; and a sharp pole and zero close together (many
// stages) left it no level at Nyquist either. So:
//   - it fits the levels (cLp, cHp) of a section no sharper than Q 12: away from its corner a shelf does not depend on its
//     Q. That puts the zero at the angle 2·atan(g·√(cLp / cHp)), hundredths of an octave below the prototype's; near
//     Nyquist it falls behind, up to a sixth of an octave.
//   - the damping (cBp) of a sharper one is what gives its peak the prototype's height, where the prototype's lies at most
//     4 % higher; where it lies further off, what the prototype has 4 % above the peak, which is less than a full one: one
//     stage of +24 dB at Q 12 is up to 5 dB low at corners from 10 to 12 kHz, where its peak nears Nyquist. (With 10 % a
//     section of Q 12 there peaks over 1 dB too high.) Up to Q 8 the damping is the fit's, which is right to within a few
//     dB, from 12 on this one. (From 4 to 6 instead, four stages at Q 2, whose sharpest has Q 7, lay up to 5 dB too high
//     beside a peak above 15 kHz.)
//   - and never less than the prototype's: a digital pair z with |z|² = e^(−ωz / Q) dies away as fast as it. With
//     γ = g·√(cLp / cHp) and its damping k, |z|² = (1 − γ·k + γ²) / (1 + γ·k + γ²), so k ≥ (1 + γ²) / γ · tanh(ωz / 2Q).
//     ωz is not held at Nyquist: a zero above it is damped the more. Not for real zeros (Q ≤ ½), where |z|² is not what the
//     slower of the two rings by: they come out at k > 2 over the whole range (measured), so nothing there can ring. One
//     hundredth less is let pass, so that an ordinary shelf, whose fit is a few thousandths off, keeps its bits.
// False: no fit (then the section is bilinear).
constexpr double kFitQ = 8.0, kPeakQ = 12.0, kNear = 1.04, kZeroMargin = 0.99;
bool shelfZeros(const SvfProto& p, const Poles& pl, SvfSection& s) noexcept {
  const bool sharp = p.qp > kPeakQ;
  SvfProto blunt = p;
  Poles bl = pl;
  if (sharp) {
    blunt.qp = kPeakQ;
    blunt.cBp = p.cBp * (p.qp / kPeakQ);  // (its zeros have its Q)
    bl = matchedPoles(p.wp, kPeakQ);
  }
  const double B0 = p.cLp * p.cLp * (bl.P * bl.P);
  double B1 = 0.0, C1 = 0.0;
  if (!shelfFit(blunt, bl, B0, B1, C1)) return false;
  // (mixFromB with 4·(W² + B2) = B0 + 2·√(B0·B1) + C1)
  s.cLp = p.cLp;
  s.cHp = std::sqrt(B1) / bl.M;
  s.cBp = std::sqrt(std::max(B0 + 2.0 * std::sqrt(B0 * B1) + C1, 0.0) / (bl.P * bl.M));
  if (p.qp <= 0.5) return true;
  const double x = std::sqrt(s.cLp / s.cHp), wz = p.wp * std::sqrt(p.cLp / p.cHp);  // the zero: x = γ / g, and the prototype's
  if (p.qp > kFitQ) {
    const double at = std::min({wz, kNear * 2.0 * std::atan(s.g * x), kPi});
    const double den = 1.0 - x * x, kx = s.k * x;
    const double peak = std::sqrt(protoMag2(p, at) * (den * den + kx * kx)) / x;
    const double t = std::min((p.qp - kFitQ) / (kPeakQ - kFitQ), 1.0);
    s.cBp += t * t * (3.0 - 2.0 * t) * (peak - s.cBp);
  }
  const double least = std::tanh(0.5 * wz / p.qp) * (s.cHp / s.g + s.g * s.cLp);
  s.cBp = std::max(s.cBp, kZeroMargin * least);
  return true;
}

SvfSection matched(SvfMode mode, const SvfProto& p) noexcept {
  const Poles pl = matchedPoles(p.wp, p.qp);
  SvfSection s{};
  s.g = std::sqrt(pl.P / pl.M);
  s.k = 2.0 * pl.omA2 / (s.g * pl.M);
  s.cX = 0.0;
  if (mode == SvfMode::Allpass) {  // the mirrored poles: |H| = 1 exactly (CX.1: before the terms it does not need)
    s.cLp = 1.0;
    s.cHp = 1.0;
    s.cBp = -s.k;
    return s;
  }
  const double sh = std::sin(0.5 * p.wp), ch = std::cos(0.5 * p.wp);
  const double f1 = sh * sh, f0 = ch * ch, f2 = 4.0 * f0 * f1;  // φ1, φ0, φ2 at the pole frequency
  const double A0 = pl.P * pl.P, A1 = pl.M * pl.M, A2 = -4.0 * pl.a2;
  const double Aw = A0 * f0 + A1 * f1 + A2 * f2;  // |A(e^jωp)|²
  const double gM = s.g * pl.M;
  switch (mode) {
    case SvfMode::Lowpass: {  // §4.1: unity at DC, |H(ωp)| = Q, b2 = 0
      const double B0 = A0;
      mixFromB(pl, B0, (Aw * p.qp * p.qp - B0 * f0) / f1, 0.0, s);
      break;
    }
    case SvfMode::Highpass:  // §4.2: double zero at DC, |H(ωp)| = Q
      s.cLp = 0.0;
      s.cBp = 0.0;
      s.cHp = std::sqrt(Aw) * p.qp / (f1 * pl.M);
      break;
    case SvfMode::Bandpass: {  // §4.3: zero at DC, unity maximum at ωp
      const double R2 = -A0 + A1 + 4.0 * (f0 - f1) * A2;
      const double B2 = (Aw - R2 * f1) / (4.0 * f1 * f1);
      const double B1 = std::max(R2 + 4.0 * (f1 - f0) * B2, 0.0);
      s.cLp = 0.0;
      s.cHp = std::sqrt(B1) / pl.M;
      s.cBp = 2.0 * std::sqrt(std::max(B2 + 0.25 * B1, 0.0)) / gM;
      break;
    }
    case SvfMode::Notch:  // zeros on the unit circle at ωp, unity at DC: b ∝ (1, −2·cos ωp, 1)
      s.cLp = 1.0;
      s.cBp = 0.0;
      s.cHp = (pl.P / pl.M) * (f0 / f1);
      break;
    case SvfMode::Allpass:  // returned above
      break;
    case SvfMode::Bell: {  // §4.4 (boost): unity at DC, |H(ωp)| = G, a maximum at ωp
      const double G = p.cBp * p.qp;  // = A², the prototype's peak
      const double G2 = G * G;
      // SH.1: B1 and B2 are small differences of numbers G² larger. Beyond 96 dB a low corner leaves them no digits, down to
      // no level at all at Nyquist, and a cut turned over from that is not finite. The two designs agree round such a corner
      // (ωp < 0.15); where the one takes over from the other a wide Bell (Q up to 2) moves by 0.3 dB at 5 kHz, 1.5 at 10 and
      // up to 10 at 20 kHz, where the bilinear one falls behind.
      if (G2 > 2e14 * f1) return bilinear(p, std::tan(0.5 * p.wc));
      const double B0 = A0;
      const double R1 = Aw * G2, R2 = (-A0 + A1 + 4.0 * (f0 - f1) * A2) * G2;
      const double B2 = (R1 - R2 * f1 - B0) / (4.0 * f1 * f1);
      mixFromB(pl, B0, R2 + B0 + 4.0 * (f1 - f0) * B2, B2, s);
      break;
    }
    case SvfMode::LowShelf:
    case SvfMode::HighShelf:
      if (!shelfZeros(p, pl, s)) return bilinear(p, std::tan(0.5 * p.wc));
      break;
  }
  return s;
}

}  // namespace

SvfParams svfParamsFromInputs(float cutoff, float q, float gain, float mode, float stages, float prewarp,
                              double sampleRate) noexcept {
  SvfParams p;
  p.mode = svfModeFromInput(mode);
  p.prewarp = svfPrewarpFromInput(prewarp);
  p.stages = svfStagesFromInput(stages);
  p.cutoffHz = cutoff;
  p.q = q;
  const bool gainMode = p.mode == SvfMode::Bell || p.mode == SvfMode::LowShelf || p.mode == SvfMode::HighShelf;
  p.gainDb = !gainMode || std::isnan(gain) ? 0.0 : !(gain > 0.0f) ? -120.0 : 20.0 * std::log10(static_cast<double>(gain));
  p.sampleRate = sampleRate;
  return p;
}

namespace {
uint32_t protos(const Clean& c, SvfProto* out) noexcept {
  const bool shelf = c.mode == SvfMode::LowShelf || c.mode == SvfMode::HighShelf;
  const double shelfDb = shelf ? c.db / c.n : 0.0;
  const double shelfA = shelf ? std::pow(10.0, std::fabs(shelfDb) / 40.0) : 1.0;  // per section
  for (uint32_t k = 0; k < c.n; ++k) {
    SvfProto& p = out[k];
    p = SvfProto{};
    p.cLp = 1.0;
    p.wp = p.wc = c.w0;
    switch (c.mode) {
      case SvfMode::Lowpass:
      case SvfMode::Highpass:
        p.qp = spreadQ(interleaved(k, c.n), c.n, c.q);
        p.cHp = c.mode == SvfMode::Highpass ? 1.0 : 0.0;
        p.cLp = c.mode == SvfMode::Lowpass ? 1.0 : 0.0;
        break;
      case SvfMode::Bandpass:
        p.qp = c.q;
        p.cHp = 0.0;
        p.cBp = 1.0 / c.q;
        p.cLp = 0.0;
        break;
      case SvfMode::Notch:
        p.qp = c.q;
        p.cHp = 1.0;
        p.cLp = 1.0;
        break;
      case SvfMode::Allpass:
        p.qp = c.q;
        p.cHp = 1.0;
        p.cBp = -1.0 / c.q;
        p.cLp = 1.0;
        break;
      case SvfMode::Bell: {  // the boost of |dB| (poles at ωc, Q·A), inverted for a cut
        const double A = std::pow(10.0, std::fabs(c.db) / 40.0);
        p.qp = c.q * A;
        p.cHp = 1.0;
        p.cBp = A / c.q;
        p.cLp = 1.0;
        p.invert = c.db < 0.0;
        break;
      }
      case SvfMode::LowShelf:
      case SvfMode::HighShelf: {  // the variant with its poles at ωc / √A: a low-shelf boost or a high-shelf cut
        const double db = shelfDb;
        const double A = shelfA;
        p.qp = spreadQ(interleaved(k, c.n), c.n, c.q);
        p.wp = c.w0 / std::sqrt(A);
        if (c.mode == SvfMode::LowShelf) {
          p.cHp = 1.0;
          p.cBp = A / p.qp;
          p.cLp = A * A;
          p.invert = db < 0.0;
        } else {
          p.cHp = 1.0 / (A * A);
          p.cBp = 1.0 / (A * p.qp);
          p.cLp = 1.0;
          p.invert = db > 0.0;
        }
        break;
      }
    }
  }
  return c.n;
}
}  // namespace

uint32_t svfPrototype(const SvfParams& in, SvfProto* out) noexcept { return protos(sanitise(in), out); }

// ---- CX.2: the uniform section, four lanes per AVX2 double vector ---------------------------------------------------
// The section of a bandpass / notch / allpass cascade (protos' one prototype, then matched or bilinear) in the formulas
// of sanitise, matchedPoles, matched and bilinear, with SVML's expm1 / sincos / tan: each lane's result depends on that
// lane's inputs only, so a call of 1 lane or 8 — and svfDesign, which calls it too — give the same bits. The three
// cases (matched with complex poles, matched with real ones, bilinear) are computed for the lanes that need them and
// blended.
namespace {
using V = __m256d;
inline V set1(double v) noexcept { return _mm256_set1_pd(v); }
inline V add(V a, V b) noexcept { return _mm256_add_pd(a, b); }
inline V sub(V a, V b) noexcept { return _mm256_sub_pd(a, b); }
inline V mul(V a, V b) noexcept { return _mm256_mul_pd(a, b); }
inline V dvd(V a, V b) noexcept { return _mm256_div_pd(a, b); }
inline V neg(V a) noexcept { return _mm256_xor_pd(a, set1(-0.0)); }
inline V pick(V m, V a, V b) noexcept { return _mm256_blendv_pd(b, a, m); }  // m ? a : b
inline int bitsOf(V m) noexcept { return _mm256_movemask_pd(m); }
inline V allOnes() noexcept { return _mm256_castsi256_pd(_mm256_set1_epi64x(-1)); }

struct Uni4 {
  V g, k, cHp, cBp, cLp;
};

Uni4 uniform4(SvfMode mode, bool matchedPrewarp, V fc, V q, double sr) noexcept {
  const V one = set1(1.0), zero = _mm256_setzero_pd(), four = set1(4.0);
  // sanitise: NaN → 1000 Hz / √½, else the clamps
  fc = pick(_mm256_cmp_pd(fc, fc, _CMP_UNORD_Q), set1(1000.0), _mm256_min_pd(_mm256_max_pd(fc, set1(1e-3)), set1(0.49 * sr)));
  q = pick(_mm256_cmp_pd(q, q, _CMP_UNORD_Q), set1(kSqrtHalf), _mm256_min_pd(_mm256_max_pd(q, set1(0.01)), set1(100.0)));
  const V w0 = dvd(mul(set1(2.0 * kPi), fc), set1(sr));
  const V lin = matchedPrewarp ? _mm256_cmp_pd(w0, set1(kMatchedMin), _CMP_LT_OQ) : allOnes();
  const V invQ = dvd(one, q);
  Uni4 r{zero, zero, zero, zero, zero};
  if (bitsOf(lin) != 0) {  // bilinear: g = tan(ω0 / 2), the prototype's mix
    r.g = _mm256_tan_pd(mul(set1(0.5), w0));
    r.k = invQ;
    r.cHp = mode == SvfMode::Bandpass ? zero : one;
    r.cLp = mode == SvfMode::Bandpass ? zero : one;
    r.cBp = mode == SvfMode::Bandpass ? invQ : mode == SvfMode::Allpass ? neg(invQ) : zero;
    if (bitsOf(lin) == 0xF) return r;
  }
  // matched: the impulse-invariant poles, complex (damping z < 1) or real
  const V wp = w0;
  const V z = dvd(one, mul(set1(2.0), q));
  const V cplx = _mm256_cmp_pd(z, one, _CMP_LT_OQ);
  V P = one, M = one, a2 = zero, omA2 = zero;
  if (bitsOf(_mm256_andnot_pd(lin, cplx)) != 0) {
    const V om = neg(_mm256_expm1_pd(neg(mul(z, wp))));
    const V e = sub(one, om);
    const V th = mul(wp, _mm256_sqrt_pd(sub(one, mul(z, z))));
    V ch;
    const V sh = _mm256_sincos_pd(&ch, mul(set1(0.5), th));
    const V om2 = mul(om, om), e4 = mul(four, e);
    P = add(om2, mul(mul(e4, sh), sh));
    M = add(om2, mul(mul(e4, ch), ch));
    a2 = mul(e, e);
    omA2 = mul(om, add(one, e));
  }
  if (bitsOf(_mm256_andnot_pd(lin, _mm256_andnot_pd(cplx, allOnes()))) != 0) {
    const V s = _mm256_sqrt_pd(_mm256_max_pd(sub(mul(z, z), one), zero));
    const V zs = add(z, s);
    const V m1 = _mm256_expm1_pd(neg(dvd(wp, zs))), m2 = _mm256_expm1_pd(neg(mul(zs, wp)));
    const V p1 = add(one, m1), p2 = add(one, m2);
    P = pick(cplx, P, mul(m1, m2));
    M = pick(cplx, M, mul(add(one, p1), add(one, p2)));
    a2 = pick(cplx, a2, mul(p1, p2));
    omA2 = pick(cplx, omA2, neg(add(add(m1, m2), mul(m1, m2))));
  }
  const V g = _mm256_sqrt_pd(dvd(P, M));
  const V gM = mul(g, M);
  const V k = dvd(mul(set1(2.0), omA2), gM);
  V cHp = one, cBp = neg(k), cLp = one;  // allpass: the mirrored poles, |H| = 1
  if (mode != SvfMode::Allpass) {
    V ch;
    const V sh = _mm256_sincos_pd(&ch, mul(set1(0.5), wp));
    const V f1 = mul(sh, sh), f0 = mul(ch, ch);
    if (mode == SvfMode::Notch) {  // zeros on the unit circle at ωp, unity at DC
      cBp = zero;
      cHp = mul(dvd(P, M), dvd(f0, f1));
    } else {  // bandpass: zero at DC, unity maximum at ωp
      const V f2 = mul(mul(four, f0), f1);
      const V A0 = mul(P, P), A1 = mul(M, M), A2 = mul(set1(-4.0), a2);
      const V Aw = add(add(mul(A0, f0), mul(A1, f1)), mul(A2, f2));
      const V R2 = add(add(neg(A0), A1), mul(mul(four, sub(f0, f1)), A2));
      const V B2 = dvd(sub(Aw, mul(R2, f1)), mul(mul(four, f1), f1));
      const V B1 = _mm256_max_pd(add(R2, mul(mul(four, sub(f1, f0)), B2)), zero);
      cLp = zero;
      cHp = dvd(_mm256_sqrt_pd(B1), M);
      cBp = dvd(mul(set1(2.0), _mm256_sqrt_pd(_mm256_max_pd(add(B2, mul(set1(0.25), B1)), zero))), gM);
    }
  }
  r.g = pick(lin, r.g, g);
  r.k = pick(lin, r.k, k);
  r.cHp = pick(lin, r.cHp, cHp);
  r.cBp = pick(lin, r.cBp, cBp);
  r.cLp = pick(lin, r.cLp, cLp);
  return r;
}
}  // namespace

void svfUniformSections(SvfMode mode, SvfPrewarp prewarp, const double* cutoffHz, const double* q, uint32_t n,
                        double sampleRate, SvfSection* out) noexcept {
  const double sr = std::isfinite(sampleRate) && sampleRate > 0.0 ? sampleRate : 48000.0;
  const bool matchedPrewarp = prewarp != SvfPrewarp::Bilinear;
  for (uint32_t b = 0; b < n; b += 4) {
    alignas(32) double f[4], qq[4];
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t l = b + i < n ? b + i : b;  // past the end: a copy of the block's first lane
      f[i] = cutoffHz[l];
      qq[i] = q[l];
    }
    const Uni4 r = uniform4(mode, matchedPrewarp, _mm256_load_pd(f), _mm256_load_pd(qq), sr);
    alignas(32) double g[4], k[4], hp[4], bp[4], lp[4];
    _mm256_store_pd(g, r.g);
    _mm256_store_pd(k, r.k);
    _mm256_store_pd(hp, r.cHp);
    _mm256_store_pd(bp, r.cBp);
    _mm256_store_pd(lp, r.cLp);
    for (uint32_t i = 0; i < 4 && b + i < n; ++i) out[b + i] = SvfSection{g[i], k[i], hp[i], bp[i], lp[i], 0.0};
  }
}

void svfUniformCoefs(SvfMode mode, SvfPrewarp prewarp, const double* cutoffHz, const double* q, uint32_t n,
                     double sampleRate, SvfKernelCoefs* out) noexcept {
  const double sr = std::isfinite(sampleRate) && sampleRate > 0.0 ? sampleRate : 48000.0;
  const bool matchedPrewarp = prewarp != SvfPrewarp::Bilinear;
  for (uint32_t b = 0; b < n; b += 4) {
    alignas(32) double f[4], qq[4];
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t l = b + i < n ? b + i : b;
      f[i] = cutoffHz[l];
      qq[i] = q[l];
    }
    const Uni4 r = uniform4(mode, matchedPrewarp, _mm256_load_pd(f), _mm256_load_pd(qq), sr);
    // svfKernelCoefs' arithmetic, operation for operation (a uniform section is never the identity)
    const V gk = mul(r.g, add(r.g, r.k));
    const V a1 = dvd(set1(1.0), add(set1(1.0), gk));
    const V b1 = mul(mul(set1(2.0), r.g), a1);
    alignas(16) float c[6][4];
    _mm_store_ps(c[0], _mm256_cvtpd_ps(mul(mul(set1(-2.0), gk), a1)));
    _mm_store_ps(c[1], _mm256_cvtpd_ps(b1));
    _mm_store_ps(c[2], _mm256_cvtpd_ps(mul(b1, r.g)));
    _mm_store_ps(c[3], _mm256_cvtpd_ps(add(r.cHp, _mm256_setzero_pd())));
    _mm_store_ps(c[4], _mm256_cvtpd_ps(mul(set1(0.5), sub(r.cBp, mul(r.k, r.cHp)))));
    _mm_store_ps(c[5], _mm256_cvtpd_ps(mul(set1(0.5), sub(r.cLp, r.cHp))));
    for (uint32_t i = 0; i < 4 && b + i < n; ++i) out[b + i] = SvfKernelCoefs{c[0][i], c[1][i], c[2][i], c[3][i], c[4][i], c[5][i]};
  }
}

uint32_t svfDesign(const SvfParams& in, SvfSection* out) noexcept {
  Clean c = sanitise(in);
  // CP.1: bandpass, notch and allpass cascades repeat one prototype (no Butterworth spread): one section is designed
  // and copied (a deep allpass whose cutoff moves at audio rate, a phaser, is designed every frame). CX.2: by the
  // vector design the svf kernel runs (svfUniformSections), so that both give the same bits.
  const uint32_t total = c.n;
  if (c.mode == SvfMode::Bandpass || c.mode == SvfMode::Notch || c.mode == SvfMode::Allpass) {
    svfUniformSections(c.mode, in.prewarp, &in.cutoffHz, &in.q, 1, in.sampleRate, out);
    for (uint32_t k = 1; k < total; ++k) out[k] = out[0];
    return total;
  }
  SvfProto pr[kSvfMaxStages];  // aggregates: no initialisation cost
  const uint32_t n = protos(c, pr);
  const bool gainMode = c.mode == SvfMode::Bell || c.mode == SvfMode::LowShelf || c.mode == SvfMode::HighShelf;
  double tanHalf = 0.0;  // tan(ω0 / 2): the bilinear prewarp, once per design (only when a section needs it)
  for (uint32_t k = 0; k < n; ++k) {
    const SvfProto& p = pr[k];
    const bool lin = gainMode && c.db == 0.0 ? true : !(c.matched && p.wp >= kMatchedMin);
    if (lin && tanHalf == 0.0) tanHalf = std::tan(0.5 * c.w0);
    if (gainMode && c.db == 0.0) {
      out[k] = identity(tanHalf, p.qp);
      continue;
    }
    const SvfSection s = lin ? bilinear(p, tanHalf) : matched(c.mode, p);
    out[k] = p.invert ? invert(s) : s;
  }
  for (uint32_t k = n; k < total; ++k) out[k] = out[0];
  return total;
}

SvfKernelCoefs svfKernelCoefs(const SvfSection& s) noexcept {
  SvfKernelCoefs c;
  if (s.cHp == 0.0 && s.cBp == 0.0 && s.cLp == 0.0) {  // the identity (or a plain gain): no recursion
    c.m0 = static_cast<float>(s.cX);
    return c;
  }
  const double gk = s.g * (s.g + s.k);
  const double a1 = 1.0 / (1.0 + gk);
  const double b1 = 2.0 * s.g * a1;
  c.d1 = static_cast<float>(-2.0 * gk * a1);
  c.b1 = static_cast<float>(b1);
  c.b2 = static_cast<float>(b1 * s.g);
  c.m0 = static_cast<float>(s.cHp + s.cX);
  c.h1 = static_cast<float>(0.5 * (s.cBp - s.k * s.cHp));
  c.h2 = static_cast<float>(0.5 * (s.cLp - s.cHp));
  return c;
}

SvfSectionPoly svfSectionPoly(const SvfKernelCoefs& c) noexcept {
  const double d1 = c.d1, b1 = c.b1, b2 = c.b2, m0 = c.m0, h1 = c.h1, h2 = c.h2;
  const double C1 = h1 * (2.0 + d1) + h2 * b1, C2 = -h1 * b1 + h2 * (2.0 - b2), D = m0 + h1 * b1 + h2 * b2;
  SvfSectionPoly p{};
  // det = u² + (b2 − d1)·u + (b1² − d1·b2) (each a sum of non-negative terms for a stable section: d1 ≤ 0 ≤ b1, b2);
  // H·det = D·det + C1·b1·u + C2·(b1² − d1·b2 + b2·u).
  p.e1 = b2 - d1;
  p.e0 = b1 * b1 - d1 * b2;
  p.n2 = D;
  p.n1 = D * p.e1 + C1 * b1 + C2 * b2;
  p.n0 = (D + C2) * p.e0;
  return p;
}

std::complex<double> svfEjwMinus1(double omega) noexcept {
  const double sh = std::sin(0.5 * omega);
  return {-2.0 * sh * sh, std::sin(omega)};
}

std::complex<double> svfCascadeResponse(const SvfSectionPoly* sections, uint32_t count, double omega) noexcept {
  return svfCascadeResponseAt(sections, count, svfEjwMinus1(omega));
}

namespace {
// a / b as a·conj(b) / |b|² (|b|² stays in range: b is a product of at most 8 denominators). std::complex's division
// guards against overflow at several times the cost.
cd quotient(cd a, cd b) noexcept {
  const double r = 1.0 / (b.real() * b.real() + b.imag() * b.imag());
  return {(a.real() * b.real() + a.imag() * b.imag()) * r, (a.imag() * b.real() - a.real() * b.imag()) * r};
}
}  // namespace

std::complex<double> svfCascadeResponseAt(const SvfSectionPoly* sections, uint32_t count, std::complex<double> u) noexcept {
  const cd u2 = u * u;
  cd h(1.0, 0.0), num(1.0, 0.0), den(1.0, 0.0);
  for (uint32_t k = 0; k < count; ++k) {
    const SvfSectionPoly& p = sections[k];
    if (p.e1 == 0.0 && p.e0 == 0.0) {  // no recursion: a constant
      num *= p.n2;
      continue;
    }
    num *= p.n2 * u2 + p.n1 * u + p.n0;
    den *= u2 + p.e1 * u + p.e0;
    if ((k & 7u) == 7u) {  // keep the products in range (a deep cascade's denominators reach 1e−6 each near DC)
      h *= quotient(num, den);
      num = den = cd(1.0, 0.0);
    }
  }
  return h * quotient(num, den);
}

std::complex<double> svfSectionResponse(const SvfKernelCoefs& c, double omega) noexcept {
  const SvfSectionPoly p = svfSectionPoly(c);
  return svfCascadeResponse(&p, 1, omega);
}

std::complex<double> svfResponse(std::span<const SvfSection> sections, double omega) noexcept {
  SvfSectionPoly p[kSvfMaxStages];
  const uint32_t n = static_cast<uint32_t>(std::min<size_t>(sections.size(), kSvfMaxStages));
  for (uint32_t k = 0; k < n; ++k) p[k] = svfSectionPoly(svfKernelCoefs(sections[k]));
  return svfCascadeResponse(p, n, omega);
}

std::complex<double> svfResponse(const SvfParams& p, double omega) noexcept {
  SvfSection s[kSvfMaxStages];
  const uint32_t n = svfDesign(p, s);
  return svfResponse(std::span<const SvfSection>(s, n), omega);
}

std::complex<double> svfAnalogResponse(std::span<const SvfProto> sections, double omega) noexcept {
  cd h(1.0, 0.0);
  for (const SvfProto& p : sections) {
    const cd S(0.0, omega / p.wp);
    const cd v = (p.cHp * S * S + p.cBp * S + p.cLp) / (S * S + S / p.qp + 1.0);
    h *= p.invert ? 1.0 / v : v;
  }
  return h;
}

std::complex<double> svfAnalogResponse(const SvfParams& p, double omega) noexcept {
  SvfProto s[kSvfMaxStages];
  const uint32_t n = svfPrototype(p, s);
  return svfAnalogResponse(std::span<const SvfProto>(s, n), omega);
}

}  // namespace pq::dsp
