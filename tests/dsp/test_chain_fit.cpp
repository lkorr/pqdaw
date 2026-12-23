// VS.12: what a chain of effects did to a sound (pq/dsp/chain_fit.h): a volume, an EQ, a low-pass and a slow compressor are a gain and
// leave (next to) nothing over; a reverb, an echo and a drive's harmonics are what is left. The spectra an analyser hands out make
// the same columns again. What the fit gets wrong itself is not shown. No allocation once it runs.
// The bounds are what was measured, with room: not what an ear could tell, which is far coarser.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <utility>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/dsp/chain_fit.h"
#include "pq/dsp/source_analyzer.h"

using namespace pq::dsp;

namespace {

constexpr double kPi = 3.14159265358979323846, kSr = 48000.0;
constexpr uint32_t kRows = SourceColumn::kRows;

double db(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

struct Stereo {
  std::vector<float> l, r;
};
using Effect = std::function<Stereo(const Stereo&)>;

// Plucked chords and a hit on every beat: partials from 110 Hz on, noise up to the top, both dying away.
Stereo music(double seconds) {
  Stereo x;
  x.l.resize(static_cast<size_t>(seconds * kSr)), x.r = x.l;
  std::mt19937 rng(3);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  static constexpr double kNotes[4][3] = {{110.0, 277.2, 329.6}, {146.8, 220.0, 370.0}, {164.8, 247.0, 415.3}, {123.5, 311.1, 370.0}};
  const auto beat = static_cast<size_t>(0.5 * kSr);
  for (size_t i = 0; i < x.l.size(); ++i) {
    const double t = static_cast<double>(i % beat) / kSr, T = static_cast<double>(i) / kSr;
    const auto& chord = kNotes[(i / beat) % 4];
    double s = 0.0, d = 0.0;
    for (int n = 0; n < 3; ++n)
      for (int h = 1; h <= 12; ++h) {
        const double v = 0.08 / h * std::exp(-t * (1.5 + 0.8 * h)) * std::sin(2.0 * kPi * chord[n] * h * T + n + h);
        s += v, d += n == 1 ? 0.5 * v : 0.0;
      }
    const double hit = 0.12 * std::exp(-t * 18.0) * u(rng);
    x.l[i] = static_cast<float>(s + d + hit), x.r[i] = static_cast<float>(s - d + hit);
  }
  return x;
}

struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  std::vector<float> operator()(const std::vector<float>& in) const {
    std::vector<float> out(in.size());
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (size_t i = 0; i < in.size(); ++i) {
      const double y = b0 * in[i] + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
      x2 = x1, x1 = in[i], y2 = y1, y1 = y, out[i] = static_cast<float>(y);
    }
    return out;
  }
};
Biquad bell(double hz, double gainDb, double q) {
  const double w = 2 * kPi * hz / kSr, A = std::pow(10.0, gainDb / 40.0), al = std::sin(w) / (2 * q), a0 = 1 + al / A;
  return {(1 + al * A) / a0, -2 * std::cos(w) / a0, (1 - al * A) / a0, -2 * std::cos(w) / a0, (1 - al / A) / a0};
}
Biquad lowPass(double hz, double q) {
  const double w = 2 * kPi * hz / kSr, al = std::sin(w) / (2 * q), a0 = 1 + al, c = std::cos(w);
  return {(1 - c) / 2 / a0, (1 - c) / a0, (1 - c) / 2 / a0, -2 * c / a0, (1 - al) / a0};
}
Stereo through(const Stereo& x, const std::vector<Biquad>& f) {
  Stereo y = x;
  for (const Biquad& b : f) y.l = b(y.l), y.r = b(y.r);
  return y;
}
Stereo each(const Stereo& x, const std::function<double(double, double)>& f) {  // (in, level)
  Stereo y = x;
  double env = 0.0;
  for (size_t i = 0; i < y.l.size(); ++i) {
    const double p = std::max(std::fabs(x.l[i]), std::fabs(x.r[i]));
    env += (p > env ? 1.0 / (0.03 * kSr) : 1.0 / (0.3 * kSr)) * (p - env);
    y.l[i] = static_cast<float>(f(x.l[i], env)), y.r[i] = static_cast<float>(f(x.r[i], env));
  }
  return y;
}

struct Fitted {
  double after = 0.0, added = 0.0;            // power, all cells of the columns that count
  std::vector<double> gain, left;             // per row: |G|² (mean), what was added
};
// From `from` seconds on. `settled`: without what is within the fit's own error, as the app prints it.
Fitted fitted(const Stereo& before, const Stereo& after, bool settled = true, double from = 1.5) {
  SourceKernel k(kSr);
  SourceAnalyzer a(k), b(k), rest(k);
  SpectraQueue in, out;
  a.keep(&in), b.keep(&out);
  std::vector<SourceColumn> whole;
  a.push(before.l.data(), before.r.data(), static_cast<uint32_t>(before.l.size()), [](const SourceColumn&) {});
  b.push(after.l.data(), after.r.data(), static_cast<uint32_t>(after.l.size()), [&](const SourceColumn& c) { whole.push_back(c); });
  ChainFit fit(k);
  SourceSpectra left;
  Fitted f;
  f.gain.assign(kRows, 0.0), f.left.assign(kRows, 0.0);
  std::vector<float> g(kRows);
  size_t at = 0;
  double counted = 0.0;
  while (!in.empty() && !out.empty()) {
    fit.step(in.front(), out.front(), left, g.data());
    if (in.front().centre > from * kSr) {
      for (uint32_t r = 0; r < kRows; ++r) f.gain[r] += g[r];
      counted += 1.0;
    }
    in.pop(), out.pop();
    rest.pushSpectra(left, [&](const SourceColumn& c) {
      SourceColumn x = c;
      while (at < whole.size() && whole[at].centre < c.centre - 0.5) ++at;
      if (at >= whole.size() || c.centre < from * kSr) return;
      if (settled && !x.silent) fit.settle(whole[at].power.data(), x);
      for (uint32_t r = 0; r < kRows; ++r) f.after += whole[at].power[r], f.added += x.power[r], f.left[r] += x.power[r];
    });
  }
  for (double& x : f.gain) x /= std::max(counted, 1.0);
  return f;
}

Stereo plus(const Stereo& a, const Stereo& b, double gain = 1.0) {
  Stereo y = a;
  for (size_t i = 0; i < y.l.size(); ++i) y.l[i] += static_cast<float>(gain * b.l[i]), y.r[i] += static_cast<float>(gain * b.r[i]);
  return y;
}
// A hall of six delay lines, without the sound itself.
Stereo hallOf(const Stereo& x) {
  static constexpr size_t kLen[6] = {4799, 5987, 7103, 8311, 9203, 10501};
  std::vector<std::vector<float>> line;
  for (const size_t n : kLen) line.emplace_back(n, 0.0f);
  Stereo hall = x;
  for (size_t i = 0; i < x.l.size(); ++i) {
    double v[6], sum = 0.0;
    for (size_t k = 0; k < 6; ++k) v[k] = line[k][i % kLen[k]], sum += v[k];
    for (size_t k = 0; k < 6; ++k) line[k][i % kLen[k]] = static_cast<float>(0.3 * (x.l[i] + x.r[i]) + 0.88 * (v[k] - sum / 3.0));
    hall.l[i] = static_cast<float>(0.1 * (v[0] - v[2] + v[4])), hall.r[i] = static_cast<float>(0.1 * (v[1] - v[3] + v[5]));
  }
  return hall;
}
Stereo silence(const Stereo& x) {
  Stereo none = x;
  std::fill(none.l.begin(), none.l.end(), 0.0f), std::fill(none.r.begin(), none.r.end(), 0.0f);
  return none;
}
double energy(const Stereo& x) {
  double e = 0.0;
  for (size_t i = 0; i < x.l.size(); ++i) e += static_cast<double>(x.l[i]) * x.l[i] + static_cast<double>(x.r[i]) * x.r[i];
  return e;
}
Stereo compressed(const Stereo& x) {
  return each(x, [](double v, double env) { return v * (env > 0.1 ? std::pow(env / 0.1, -0.7) : 1.0); });
}

}  // namespace

TEST_CASE("chain fit: what is one gain for all is none of it added: volume, EQ, low-pass, slow compressor") {
  pq::DenormalGuard dg;
  const Stereo x = music(6.0);
  struct Case {
    const char* what;
    Effect f;
    double least;  // dB under what comes out
  };
  const Case cases[] = {
      {"nothing", [](const Stereo& s) { return s; }, 100.0},
      {"volume", [](const Stereo& s) { return each(s, [](double v, double) { return 0.4 * v; }); }, 100.0},
      {"EQ", [](const Stereo& s) { return through(s, {bell(300.0, -6.0, 0.7), bell(3000.0, 5.0, 1.0)}); }, 45.0},
      {"low-pass, 24 dB an octave", [](const Stereo& s) { return through(s, {lowPass(1000.0, 0.54), lowPass(1000.0, 1.31)}); }, 50.0},
      {"slow compressor", compressed, 45.0},
  };
  for (const Case& c : cases) {
    CAPTURE(std::string(c.what));
    const Fitted f = fitted(x, c.f(x));
    MESSAGE(std::string(c.what) << ": added " << db(f.added / f.after) << " dB of what comes out");
    CHECK(db(f.added / f.after) < -c.least);
  }
}

TEST_CASE("chain fit: nothing comes out of it (muted, a fader at the bottom): the gain is nothing, and what comes after a pause is heard") {
  pq::DenormalGuard dg;
  const Stereo x = music(6.0);
  const Fitted shut = fitted(x, silence(x));
  CHECK(*std::max_element(shut.gain.begin(), shut.gain.end()) == 0.0);
  CHECK(shut.added == 0.0);
  // Shut for the first second only: whole after it, at once.
  Stereo late = x;
  std::fill_n(late.l.begin(), static_cast<size_t>(kSr), 0.0f), std::fill_n(late.r.begin(), static_cast<size_t>(kSr), 0.0f);
  CHECK(db(fitted(x, late).gain[static_cast<size_t>(sourceRowOf(277.2f))]) == doctest::Approx(0.0).epsilon(0.5).scale(1.0));
}

TEST_CASE("chain fit: the gain is the EQ's, row by row") {
  pq::DenormalGuard dg;
  const Stereo x = music(6.0);
  const Fitted f = fitted(x, through(x, {bell(1000.0, -9.0, 0.7)}));
  const auto at = [&](double hz) { return db(f.gain[static_cast<size_t>(sourceRowOf(static_cast<float>(hz)))]); };
  CHECK(at(1000.0) == doctest::Approx(-9.0).epsilon(0.12));
  CHECK(std::fabs(at(150.0)) < 0.7);
  CHECK(std::fabs(at(8000.0)) < 0.7);
}

TEST_CASE("chain fit: what comes out and did not go in is added, about as much as it is: a reverb, an echo, a tone, harmonics") {
  pq::DenormalGuard dg;
  const Stereo x = music(6.0);
  // Its own tone: at its row, at its power.
  {
    Stereo y = each(x, [](double v, double) { return 0.5 * v; });
    for (size_t i = 0; i < y.l.size(); ++i) {
      const auto s = static_cast<float>(0.02 * std::sin(2 * kPi * 5000.0 * static_cast<double>(i) / kSr));
      y.l[i] += s, y.r[i] += s;
    }
    const Fitted f = fitted(x, y);
    const auto row = static_cast<size_t>(sourceRowOf(5000.0f));
    double near = 0.0;
    for (size_t r = row - 3; r <= row + 3; ++r) near += f.left[r];
    CHECK(near > 0.8 * f.added);
  }
  const auto heard = [&](const Stereo& wet) { return db(fitted(x, plus(x, wet)).added / fitted(silence(x), wet, false).after); };  // dB found of what is really added
  // An echo, a quarter of a second behind, 10 dB down.
  Stereo echo = x;
  for (size_t i = 0; i < x.l.size(); ++i) echo.l[i] = i >= 11000 ? 0.32f * x.l[i - 11000] : 0.0f, echo.r[i] = i >= 11500 ? 0.32f * x.r[i - 11500] : 0.0f;
  const Stereo hall = hallOf(x);
  for (const auto& [what, wet] : {std::pair{"echo", &std::as_const(echo)}, std::pair{"hall", &hall}}) {
    CAPTURE(std::string(what));
    const double found = heard(*wet);
    MESSAGE(std::string(what) << ": " << found << " dB of what was really added is found");
    CHECK(found > -4.0);
    CHECK(found < 1.0);
  }
}

TEST_CASE("chain fit: what the fit gets wrong itself is not shown") {
  pq::DenormalGuard dg;
  const Stereo x = music(6.0);
  // No effect at all: not a little, nothing.
  CHECK(fitted(x, x).added == 0.0);
  // A chain that adds nothing: an EQ into a compressor whose attack is as long as a window. On its attacks one gain a window is not
  // right, which showed as bright lines at the hits.
  const Stereo y = compressed(through(x, {bell(3000.0, 5.0, 1.0)}));
  const Fitted raw = fitted(x, y, false), f = fitted(x, y);
  MESSAGE("an EQ and a compressor: " << db(raw.added / raw.after) << " dB of what comes out is the error, " << db(f.added / f.after) << " dB of it is shown");
  CHECK(db(raw.added / raw.after) > -36.0);  // (there is something to be left out)
  CHECK(db(f.added / f.after) < -42.0);
  CHECK(f.added < 0.1 * raw.added);
}

TEST_CASE("chain fit: a quiet reverb is still shown, the tail after the sound whole") {
  pq::DenormalGuard dg;
  const Stereo x = music(6.0), hall = hallOf(x);
  const double one = std::sqrt(energy(x) / energy(hall));
  for (const double level : {-20.0, -30.0}) {
    CAPTURE(level);
    const double g = one * std::pow(10.0, level / 20.0);
    Stereo wet = hall;
    for (size_t i = 0; i < wet.l.size(); ++i) wet.l[i] *= static_cast<float>(g), wet.r[i] *= static_cast<float>(g);
    const double all = fitted(silence(x), wet, false).after, raw = db(fitted(x, plus(x, wet), false).added / all), found = db(fitted(x, plus(x, wet)).added / all);
    MESSAGE("a hall " << level << " dB under the sound: " << raw << " dB of it is found, " << found << " dB shown");
    CHECK(found > -5.0);
    CHECK(found > raw - 2.0);
  }
  // The sound stops, the hall goes on: there is no sound around it that an error could be a part of.
  Stereo cut = x;
  const auto stop = static_cast<size_t>(3.0 * kSr);
  std::fill(cut.l.begin() + static_cast<std::ptrdiff_t>(stop), cut.l.end(), 0.0f), std::fill(cut.r.begin() + static_cast<std::ptrdiff_t>(stop), cut.r.end(), 0.0f);
  const Stereo y = plus(cut, hallOf(cut), 0.1 * one);
  CHECK(fitted(cut, y, true, 3.3).added > 0.99 * fitted(cut, y, false, 3.3).added);
  CHECK(fitted(cut, y, true, 3.3).added > 0.95 * fitted(cut, y, false, 3.3).after);
  // The gain is still the fader's: a hall over the pauses does not pull it down.
  CHECK(std::fabs(db(fitted(x, plus(x, hall, 0.1 * one)).gain[static_cast<size_t>(sourceRowOf(277.2f))])) < 0.7);
}

TEST_CASE("chain fit: the spectra an analyser hands out make its columns again") {
  pq::DenormalGuard dg;
  const Stereo x = music(1.0);
  SourceKernel k(kSr);
  SourceAnalyzer a(k), again(k);
  SpectraQueue q;
  a.keep(&q);
  std::vector<SourceColumn> one, two;
  a.push(x.l.data(), x.r.data(), static_cast<uint32_t>(x.l.size()), [&](const SourceColumn& c) { one.push_back(c); });
  for (; !q.empty(); q.pop()) again.pushSpectra(q.front(), [&](const SourceColumn& c) { two.push_back(c); });
  REQUIRE(two.size() + 1 >= one.size());
  double most = 0.0, all = 0.0;
  for (size_t i = 0; i < std::min(one.size(), two.size()); ++i)
    for (uint32_t r = 0; r < kRows; ++r) most = std::max(most, static_cast<double>(std::fabs(one[i].power[r] - two[i].power[r]))), all = std::max(all, static_cast<double>(one[i].power[r]));
  CHECK(most < 1e-5 * all);
}

TEST_CASE("chain fit: nothing is allocated once it runs") {
  pq::DenormalGuard dg;
  const Stereo x = music(1.0);
  SourceKernel k(kSr);
  SourceAnalyzer a(k);
  SpectraQueue q;
  a.keep(&q);
  SourceColumn column;
  a.push(x.l.data(), x.r.data(), static_cast<uint32_t>(x.l.size()), [&](const SourceColumn& c) { column = c; });
  ChainFit fit(k);
  SourceSpectra left;
  std::vector<float> g(kRows);
  fit.step(q.front(), q.front(), left, g.data());
  SourceColumn rest = column;
  pq::RtScope rt;
  for (int i = 0; i < 40 && !q.empty(); ++i, q.pop()) {
    fit.step(q.front(), q.front(), left, g.data());
    rest.centre = q.front().centre;
    fit.settle(column.power.data(), rest);
  }
}
