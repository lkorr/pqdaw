// VS.52: what a chain of effects adds, as a sound (pq/dsp/chain_solo.h): of a volume, a pan and a turned polarity nothing is left, of
// an oversampled device that does nothing next to nothing, of an EQ the band it changed and little beside it, of a reverb its tail, of a
// tone beside the member's own that tone.
// The bounds are what was measured, with room.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <vector>

#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/dsp/chain_solo.h"
#include "pq/dsp/oversample.h"

using namespace pq::dsp;

namespace {

constexpr double kPi = 3.14159265358979323846, kSr = 48000.0;
constexpr uint32_t kHop = ChainSolo::kHop, kLate = ChainSolo::kFrame - kHop;
constexpr size_t kLen = size_t{kHop} * 470;  // 5 s
constexpr size_t kFrom = 96000, kTo = 230000;  // what is measured
using Mono = std::vector<float>;
using Two = std::array<Mono, 2>;
using Each = std::function<std::function<double(double)>()>;  // a new one for each side

double db(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, s1 = 0, s2 = 0;
  double operator()(double x) {
    const double y = b0 * x + s1;
    s1 = b1 * x - a1 * y + s2, s2 = b2 * x - a2 * y;
    return y;
  }
};
Biquad bell(double hz, double gainDb) {
  const double a = std::pow(10.0, gainDb / 40.0), w = 2 * kPi * hz / kSr, al = std::sin(w) / 2, c = std::cos(w), n = 1 + al / a;
  return {(1 + al * a) / n, -2 * c / n, (1 - al * a) / n, -2 * c / n, (1 - al / a) / n};
}
Biquad pass(double hz, bool high) {
  const double w = 2 * kPi * hz / kSr, al = std::sin(w) / 1.41421356, c = std::cos(w), n = 1 + al, k = high ? (1 + c) / 2 : (1 - c) / 2;
  return {k / n, (high ? -2 : 2) * k / n, k / n, -2 * c / n, (1 - al) / n};
}

// Plucked chords and a noisy hit on every beat, up to 16 kHz.
Two music() {
  Two x{Mono(kLen), Mono(kLen)};
  std::mt19937 rng(3);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  constexpr double kNotes[4][3] = {{110.0, 277.2, 329.6}, {146.8, 220.0, 370.0}, {164.8, 247.0, 415.3}, {123.5, 311.1, 370.0}};
  constexpr size_t kBeat = 24000;
  Biquad low = pass(16000.0, false), low2 = low;
  for (size_t i = 0; i < kLen; ++i) {
    const double t = static_cast<double>(i % kBeat) / kSr, T = static_cast<double>(i) / kSr;
    double s = 0.0, d = 0.0;
    for (int n = 0; n < 3; ++n)
      for (int h = 1; h <= 12; ++h) {
        const double v = 0.08 / h * std::exp(-t * (1.5 + 0.8 * h)) * std::sin(2.0 * kPi * kNotes[(i / kBeat) % 4][n] * h * T + n + h);
        s += v, d += n == 1 ? 0.5 * v : 0.0;
      }
    const double hit = low2(low(0.12 * std::exp(-t * 18.0) * u(rng)));
    x[0][i] = static_cast<float>(s + d + hit), x[1][i] = static_cast<float>(s - d + hit);
  }
  return x;
}
const Two& dry() {
  static const Two x = music();
  return x;
}

Biquad lowShelf(double hz, double gainDb) {
  const double a = std::pow(10.0, gainDb / 40.0), w = 2 * kPi * hz / kSr, c = std::cos(w), q = 2 * std::sqrt(a) * std::sin(w) / 1.41421356, n = (a + 1) + (a - 1) * c + q;
  return {a * ((a + 1) - (a - 1) * c + q) / n, 2 * a * ((a - 1) - (a + 1) * c) / n, a * ((a + 1) - (a - 1) * c - q) / n, -2 * ((a - 1) + (a + 1) * c) / n, ((a + 1) + (a - 1) * c - q) / n};
}

Two through(const Two& in, const Each& make) {
  Two out{Mono(kLen), Mono(kLen)};
  for (size_t c = 0; c < 2; ++c) {
    auto f = make();
    for (size_t i = 0; i < kLen; ++i) out[c][i] = static_cast<float>(f(in[c][i]));
  }
  return out;
}
Two times(Two x, float l, float r) {
  for (float& v : x[0]) v *= l;
  for (float& v : x[1]) v *= r;
  return x;
}

// The half-bands of a region at twice the rate, with nothing in it: turns the phase only, 3.62 frames late at the bottom.
double halfBands(double x, std::array<std::array<double, 2>, 9>& state) {
  for (size_t k = 0; k < 9; ++k) {
    const double y = os::kCoefs[k] * (x - state[k][1]) + state[k][0];
    state[k] = {x, y};
    x = y;
  }
  return x;
}

struct Run {
  ChainSolo fit{kSr};
  // What `after` has more than `before`, `late` frames of it taken out; at the time of `before`.
  Two operator()(const Two& before, const Two& after, size_t late = 0) {
    Two out{Mono(kLen), Mono(kLen)};
    const pq::DenormalGuard dg;
    for (size_t at = 0; at + late + kHop <= kLen; at += kHop) {
      const float* b[2] = {before[0].data() + at, before[1].data() + at};
      const float* a[2] = {after[0].data() + at + late, after[1].data() + at + late};
      Mono l(kHop), r(kHop);
      float* o[2] = {l.data(), r.data()};
      {
        const pq::RtScope rt;
        fit.hop(b, a, o);
      }
      if (at < kLate) continue;
      std::copy(l.begin(), l.end(), out[0].begin() + static_cast<ptrdiff_t>(at - kLate));
      std::copy(r.begin(), r.end(), out[1].begin() + static_cast<ptrdiff_t>(at - kLate));
    }
    return out;
  }
};

double power(const Mono& x) {
  double p = 0.0;
  for (size_t i = kFrom; i < kTo; ++i) p += static_cast<double>(x[i]) * x[i];
  return p;
}
double power(const Two& x) { return power(x[0]) + power(x[1]); }
double inBand(const Two& x, double lo, double hi) {  // 24 dB an octave
  return power(through(x, [&] {
    return [a = pass(lo, true), b = pass(lo, true), c = pass(hi, false), d = pass(hi, false)](double v) mutable { return d(c(b(a(v)))); };
  }));
}

Two tone(double hz, double level, double right, size_t from = 0) {
  Two x{Mono(kLen), Mono(kLen)};
  for (size_t i = 0; i < kLen; ++i) {
    const double v = level * std::sin(2.0 * kPi * std::fmod(hz * static_cast<double>(i + from) / kSr, 1.0));
    x[0][i] = static_cast<float>(v), x[1][i] = static_cast<float>(right * v);
  }
  return x;
}

}  // namespace

TEST_CASE("VS.52 chain solo: a volume, a pan and a turned polarity leave nothing") {
  const Two after = times(dry(), 0.65f, -0.4f);
  Run run;
  CHECK(db(power(run(dry(), after)) / power(after)) < -110.0);
  CHECK(run.fit.gain(0) == doctest::Approx(0.65).epsilon(1e-4));
  CHECK(run.fit.gain(1) == doctest::Approx(0.4).epsilon(1e-4));
}

TEST_CASE("VS.52 chain solo: what the half-bands of an oversampled device do to the phase is nothing added") {
  const Two after = through(dry(), [] { return [s = std::array<std::array<double, 2>, 9>{}](double x) mutable { return halfBands(x, s); }; });
  Two plain{Mono(kLen), Mono(kLen)};
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = 0; i + 4 < kLen; ++i) plain[c][i] = after[c][i + 4] - dry()[c][i];
  const Two added = Run()(dry(), after, 4);
  const double of = inBand(after, 5000.0, 15000.0);
  CHECK(db(inBand(plain, 5000.0, 15000.0) / of) > -20.0);  // (what a difference alone would leave)
  CHECK(db(inBand(added, 5000.0, 15000.0) / of) < -30.0);
  CHECK(db(inBand(added, 100.0, 5000.0) / inBand(after, 100.0, 5000.0)) < -45.0);
}

TEST_CASE("VS.52 chain solo: of an EQ the band it changed, a boost or a cut, and little beside it") {
  for (const double gain : {6.0, -12.0}) {
    CAPTURE(gain);
    const Two after = through(dry(), [&] { return bell(1000.0, gain); });
    Run run;
    const Two added = run(dry(), after);
    Two exact{Mono(kLen), Mono(kLen)};  // (the bell's volume is known here: 1)
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < kLen; ++i) exact[c][i] = after[c][i] - dry()[c][i];
    const float most = gain > 0.0 ? 0.06f : 0.12f;  // the bell does not pull it along (by loudness alone: 1.08 and 0.82)
    CHECK(std::fabs(run.fit.gain(0) - 1.0f) < most);
    CHECK(std::fabs(run.fit.gain(1) - 1.0f) < most);
    CHECK(std::fabs(db(inBand(added, 900.0, 1100.0) / inBand(exact, 900.0, 1100.0))) < 2.5);
    // Beside the bell the volume is as it was, but not the phase: that alone leaves -14 to -23 dB there in a plain difference.
    for (const bool treble : {false, true}) {
      CAPTURE(treble);
      const double lo = treble ? 6000.0 : 40.0, hi = treble ? 15000.0 : 140.0, left = inBand(added, lo, hi);
      CHECK(db(left / inBand(exact, lo, hi)) < -6.0);
      CHECK(db(left / inBand(after, lo, hi)) < -22.0);
    }
  }
}

TEST_CASE("VS.52 chain solo: a shelf that lifts a loud bass is heard as bass, not as the rest turned down") {
  Two bassy = dry();  // with low notes 20 dB over the rest
  double turn = 0.0;
  for (size_t i = 0; i < kLen; ++i) {
    constexpr double kLow[4] = {55.0, 43.65, 49.0, 41.2};
    const double t = static_cast<double>(i % 24000) / kSr;
    turn = std::fmod(turn + kLow[(i / 24000) % 4] / kSr, 1.0);
    double v = 0.0;
    for (int h = 1; h <= 4; ++h) v += 0.9 / (h * h) * std::sin(2.0 * kPi * h * turn);
    v *= std::exp(-3.0 * t) * std::min(t / 0.004, 1.0);
    bassy[0][i] += static_cast<float>(v), bassy[1][i] += static_cast<float>(v);
  }
  for (const double gain : {6.0, -6.0}) {
    CAPTURE(gain);
    const Two after = through(bassy, [&] { return lowShelf(250.0, gain); });
    Run run;
    const Two added = run(bassy, after);
    CHECK(std::fabs(run.fit.gain(0) - 1.0f) < 0.1f);  // (by loudness alone it is that of the shelf)
    CHECK(std::fabs(run.fit.gain(1) - 1.0f) < 0.1f);
    CHECK(db(inBand(added, 1000.0, 15000.0) / inBand(bassy, 1000.0, 15000.0)) < -20.0);
    CHECK(db(inBand(added, 40.0, 100.0) / inBand(bassy, 40.0, 100.0)) > (gain > 0.0 ? -3.0 : -9.0));  // exact: -0.04 and -6.0
  }
}

TEST_CASE("VS.52 chain solo: begun in the middle of a sound it is right as soon as it is heard") {
  // (AddedSolo plays it after 24 hops. The edge of a frame that is half silence would be in the gain for a second.)
  constexpr size_t kFirst = size_t{24} * kHop - kLate, kLast = size_t{41} * kHop - kLate;
  for (const size_t from : {size_t{0}, size_t{300}, size_t{1234}, size_t{5000}, size_t{9999}, size_t{20011}}) {
    CAPTURE(from);
    const Two own = tone(635.0, 0.07, -0.85, from), more = tone(732.0, 0.08, 1.0, from);
    Two after = own;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < kLen; ++i) after[c][i] += more[c][i];
    const Two added = Run()(own, after);
    double off = 0.0, all = 0.0;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = kFirst; i < kLast; ++i) off += std::pow(double{added[c][i]} - more[c][i], 2.0), all += std::pow(double{own[c][i]}, 2.0);
    CHECK(db(off / all) < -40.0);
  }
}

TEST_CASE("VS.52 chain solo: a tone the chain adds beside the member's own: that tone alone, however near") {
  constexpr double kOwn = 635.0;
  // (What the hops see of the beat is folded at 93.75 Hz: nearly still, and as fast as it can be.)
  for (const double away : {97.0, 125.0, 140.0, 155.0, 250.0, -140.0}) {
    CAPTURE(away);
    const Two own = tone(kOwn, 0.07, -0.85), more = tone(kOwn + away, 0.08, 1.0);
    Two after = own;
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < kLen; ++i) after[c][i] += more[c][i];
    Two off = Run()(own, after);
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < kLen; ++i) off[c][i] -= more[c][i];
    CHECK(db(power(off) / power(own)) < -40.0);
  }
}

TEST_CASE("VS.52 chain solo: a reverb's tail between the hits, as it is") {
  // Hits of noise alone, 0.5 s apart, and four combs behind them.
  Two hits{Mono(kLen), Mono(kLen)};
  std::mt19937 rng(9);
  std::uniform_real_distribution<float> u(-0.4f, 0.4f);
  for (size_t i = 0; i < kLen; ++i)
    if (i % 24000 < 1200) hits[0][i] = u(rng), hits[1][i] = 0.7f * hits[0][i] + 0.3f * u(rng);
  const auto tail = [](const Two& in) {
    return through(in, [] {
      return [line = std::array<std::vector<double>, 4>{std::vector<double>(1557), std::vector<double>(1617), std::vector<double>(1491), std::vector<double>(1422)}, at = size_t{0}](double x) mutable {
        double s = 0.0;
        for (auto& l : line) {
          double& v = l[at % l.size()];
          s += v, v = x + 0.85 * v;
        }
        ++at;
        return 0.1 * s;
      };
    });
  };
  const Two wet = tail(hits);
  Two after{Mono(kLen), Mono(kLen)};
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = 0; i < kLen; ++i) after[c][i] = hits[c][i] + wet[c][i];
  const Two added = Run()(hits, after);
  double off = 0.0, all = 0.0;
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = kFrom; i < kTo; ++i)
      if (i % 24000 > 4000) off += std::pow(double{added[c][i]} - wet[c][i], 2.0), all += std::pow(double{wet[c][i]}, 2.0);
  CHECK(db(off / all) < -30.0);                              // between them it is the reverb itself
  CHECK(std::fabs(db(power(added) / power(wet))) < 1.5);     // … and as loud in all
}

TEST_CASE("VS.52 chain solo: a value that is none is silence, and everything is as before a moment later") {
  const Two after = times(dry(), 0.5f, 0.5f);
  ChainSolo fit(kSr);
  Mono l(kHop), r(kHop), bad(kHop, std::numeric_limits<float>::quiet_NaN());
  float* o[2] = {l.data(), r.data()};
  for (size_t at = 0; at + kHop <= kLen; at += kHop) {
    const float* b[2] = {dry()[0].data() + at, dry()[1].data() + at};
    const float* a[2] = {at == size_t{kHop} * 50 ? bad.data() : after[0].data() + at, after[1].data() + at};
    fit.hop(b, a, o);
    for (uint32_t i = 0; i < kHop; ++i) REQUIRE(std::isfinite(l[i] + r[i]));
    if (at > size_t{kHop} * 120)
      for (uint32_t i = 0; i < kHop; ++i) REQUIRE(std::fabs(l[i]) + std::fabs(r[i]) < 1e-5f);
  }
}
