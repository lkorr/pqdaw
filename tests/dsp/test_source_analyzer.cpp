// VS.1: one source's analysis (pq/dsp/source_analyzer.h): cells hold the true power of sines (any frequency, any pan,
// across the seam of the two windows) and of noise, pan is exact for a panned mono source, width tells mono, unrelated
// and inverted channels apart, silence costs no transform, attacks stay in their column, the input's rate and
// chunking do not matter, a sound after a pause is not judged by the one before it, RtScope.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/dsp/fft.h"
#include "pq/dsp/source_analyzer.h"

using namespace pq::dsp;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Stereo {
  std::vector<float> l, r;
  explicit Stereo(size_t n) : l(n), r(n) {}
};

double db(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

// The columns of `x`, chunk frames per push.
std::vector<SourceColumn> columns(SourceKernel& k, const Stereo& x, uint32_t chunk = 480, uint64_t* ffts = nullptr) {
  SourceAnalyzer a(k);
  std::vector<SourceColumn> out;
  for (size_t i = 0; i < x.l.size(); i += chunk) {
    const auto n = static_cast<uint32_t>(std::min<size_t>(chunk, x.l.size() - i));
    a.push(x.l.data() + i, x.r.data() + i, n, [&](const SourceColumn& c) { out.push_back(c); });
  }
  if (ffts != nullptr) *ffts = a.transforms();
  return out;
}

double total(const SourceColumn& c, uint32_t r0 = 0, uint32_t r1 = SourceColumn::kRows) {
  double s = 0.0;
  for (uint32_t r = r0; r < r1; ++r) s += c.power[r];
  return s;
}

void addSine(Stereo& x, double sr, double hz, double gl, double gr, double phase = 0.3) {
  for (size_t i = 0; i < x.l.size(); ++i) {
    const double s = std::sin(2.0 * kPi * hz * static_cast<double>(i) / sr + phase);
    x.l[i] += static_cast<float>(gl * s);
    x.r[i] += static_cast<float>(gr * s);
  }
}

}  // namespace

TEST_CASE("source analyser: a sine's cells sum to its power at its row, any frequency and pan") {
  pq::DenormalGuard dg;
  for (const double sr : {44100.0, 48000.0, 96000.0, 192000.0}) {
    SourceKernel k(sr);
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    double worst = 0.0, off = 0.0, spread = 0.0, panOff = 0.0;
    for (int i = 0; i < 60; ++i) {
      // Every other one in the seam (300 … 800 Hz).
      const double hz = i % 2 != 0 ? 300.0 * std::pow(800.0 / 300.0, u(rng)) : 24.0 * std::pow(19000.0 / 24.0, u(rng));
      const double angle = u(rng) * kPi / 2.0, amp = std::pow(10.0, -40.0 * u(rng) / 20.0);
      const double gl = amp * std::cos(angle), gr = amp * std::sin(angle);
      Stereo x(static_cast<size_t>(sr * 0.5));
      addSine(x, sr, hz, gl, gr);
      const auto cols = columns(k, x);
      const SourceColumn& c = cols[cols.size() - 8];
      const double want = 0.5 * (gl * gl + gr * gr);
      worst = std::max(worst, std::fabs(db(total(c)) - db(want)));
      // Where: the power's middle row; all of it (but 1 %) within a row of it.
      double at = 0.0;
      for (uint32_t r = 0; r < SourceColumn::kRows; ++r) at += (r + 0.5) * c.power[r];
      at /= total(c);
      const auto mid = static_cast<int>(at);
      off = std::max(off, std::fabs(at - sourceRowOf(static_cast<float>(hz))));
      const double near = total(c, static_cast<uint32_t>(std::max(0, mid - 1)), static_cast<uint32_t>(std::min(384, mid + 2)));
      spread = std::max(spread, 1.0 - near / total(c));
      const double pan = (gr * gr - gl * gl) / (gr * gr + gl * gl);
      for (uint32_t r = 0; r < SourceColumn::kRows; ++r)
        if (c.power[r] > 1e-4 * want) panOff = std::max(panOff, std::fabs(c.pan(r) - pan));
      CHECK(c.width[static_cast<size_t>(mid) / 4] < 0.01f);
    }
    MESSAGE("rate " << sr << ": level within " << worst << " dB, row within " << off << ", outside 3 rows " << spread
                    << ", pan within " << panOff);
    CHECK(worst < 0.1);
    CHECK(off < 0.75);
    CHECK(spread < 0.01);
    CHECK(panOff < 0.002);
  }
}

TEST_CASE("source analyser: noise sums to its power, in every band and across the seam") {
  pq::DenormalGuard dg;
  constexpr double kSr = 48000.0;
  SourceKernel k(kSr);
  std::mt19937 rng(3);
  std::normal_distribution<float> g(0.0f, 0.1f);
  Stereo x(static_cast<size_t>(kSr * 20));
  for (size_t i = 0; i < x.l.size(); ++i) {
    x.l[i] = g(rng);
    x.r[i] = 0.5f * g(rng);
  }
  const auto cols = columns(k, x);
  std::vector<double> rows(SourceColumn::kRows, 0.0);
  double side = 0.0;
  size_t n = 0;
  for (size_t c = 10; c < cols.size(); ++c, ++n)
    for (uint32_t r = 0; r < SourceColumn::kRows; ++r) {
      rows[r] += cols[c].power[r];
      side += cols[c].side[r];
    }
  double all = 0.0;
  for (double& p : rows) all += (p /= static_cast<double>(n));
  const double perHz = (0.01 + 0.0025) / (kSr / 2.0);
  CHECK(std::fabs(db(all) - db(perHz * 19980.0)) < 0.1);
  CHECK(side / static_cast<double>(n) / all == doctest::Approx(-0.6).epsilon(0.02));
  // Every third of the axis' 24 parts (16 rows, 0.4 octaves).
  double worst = 0.0;
  for (uint32_t r = 0; r < SourceColumn::kRows; r += 16) {
    double p = 0.0;
    for (uint32_t j = r; j < r + 16; ++j) p += rows[j];
    const double want = perHz * (sourceRowHz(static_cast<float>(r + 16)) - sourceRowHz(static_cast<float>(r)));
    const double e = db(p) - db(want);
    // 20 s of noise in 6 … 50 Hz of bandwidth: the estimate itself scatters by 4.3 / sqrt(20 · Hz) dB (σ).
    const double sigma = 4.34 / std::sqrt(20.0 * want / perHz);
    if (std::fabs(e) - 3.0 * sigma > worst) MESSAGE("row " << r << ": " << e << " dB (sigma " << sigma << ")");
    worst = std::max(worst, std::fabs(e) - 3.0 * sigma);
  }
  CHECK(worst < 0.3);
}

TEST_CASE("source analyser: the lows of an attack have no steps where one bin ends and the next begins") {
  // A click has power everywhere and no pitch: at 30 … 300 Hz every bin spreads over 3 … 14 rows.
  SourceKernel k(48000.0);
  Stereo x(48000);
  x.l[20000] = x.r[20000] = 1.0f;
  double steepest = 0.0;
  int heard = 0;
  for (const SourceColumn& c : columns(k, x)) {
    if (c.silent) continue;
    for (uint32_t r = 24; r + 9 < 150; ++r) {
      const double most = *std::max_element(c.power.begin() + r - 8, c.power.begin() + r + 9);
      if (most < 1e-9) continue;
      ++heard;
      steepest = std::max(steepest, std::fabs(static_cast<double>(c.power[r + 1]) - c.power[r]) / most);
    }
  }
  MESSAGE("largest step between two rows: " << 100.0 * steepest << " % of the power around");
  CHECK(heard > 100);
  CHECK(steepest < 0.08);  // (flat over each bin's width it was 0.13: rectangles under every kick)
}

TEST_CASE("source analyser: width tells mono, unrelated and inverted channels apart; pan stays right") {
  pq::DenormalGuard dg;
  constexpr double kSr = 48000.0;
  SourceKernel k(kSr);
  std::mt19937 rng(5);
  std::normal_distribution<float> g(0.0f, 0.1f);
  auto mean = [&](auto&& gen, double& width, double& pan) {
    Stereo x(static_cast<size_t>(kSr * 2));
    for (size_t i = 0; i < x.l.size(); ++i) gen(x.l[i], x.r[i]);
    const auto cols = columns(k, x);
    double w = 0.0, p = 0.0, s = 0.0;
    size_t n = 0;
    for (size_t c = 40; c < cols.size(); ++c) {
      for (uint32_t j = 24; j < SourceColumn::kWidthCells; ++j, ++n) w += cols[c].width[j];
      for (uint32_t r = 0; r < SourceColumn::kRows; ++r) {
        p += cols[c].power[r];
        s += cols[c].side[r];
      }
    }
    width = w / static_cast<double>(n);
    pan = s / p;
  };
  double w = 0.0, p = 0.0;
  mean([&](float& l, float& r) { l = 0.8f * (r = g(rng)); }, w, p);  // mono, a little right
  CHECK(w < 0.001);
  CHECK(p == doctest::Approx(0.36 / 1.64).epsilon(0.001));
  mean([&](float& l, float& r) { r = -(l = g(rng)); }, w, p);  // inverted: in the centre, width 2
  CHECK(w > 1.999);
  CHECK(std::fabs(p) < 1e-4);
  mean([&](float& l, float& r) { l = g(rng), r = g(rng); }, w, p);  // unrelated
  CHECK(w == doctest::Approx(1.0).epsilon(0.05));
  CHECK(std::fabs(p) < 0.02);
  mean([&](float& l, float& r) { l = 0.0f, r = g(rng); }, w, p);  // hard right
  CHECK(w == 0.0);
  CHECK(p > 0.99999);
}

TEST_CASE("source analyser: silence runs no transform, the columns keep their places") {
  pq::DenormalGuard dg;
  SourceKernel k(48000.0);
  SourceAnalyzer a(k, 1000.0);
  std::vector<double> centres;
  uint32_t sounding = 0;
  auto sink = [&](const SourceColumn& c) {
    centres.push_back(c.centre);
    if (!c.silent) ++sounding;
    if (c.silent) {
      CHECK(total(c) == 0.0);
    }
  };
  std::vector<float> zero(48000, 0.0f), tone(480);
  a.push(zero.data(), zero.data(), 48000, sink);
  CHECK(a.transforms() == 0);
  a.pushSilence(480000, sink);
  CHECK(a.transforms() == 0);
  CHECK(sounding == 0);
  // One 10 ms tone burst: the columns whose windows see it sound, then it rests again.
  for (size_t i = 0; i < tone.size(); ++i) tone[i] = 0.5f * static_cast<float>(std::sin(0.1 * static_cast<double>(i)));
  a.push(tone.data(), tone.data(), 480, sink);
  CHECK_FALSE(a.silent());
  a.pushSilence(48000, sink);
  CHECK(a.silent());
  CHECK(sounding >= 5);
  CHECK(sounding <= 20);
  const uint64_t ran = a.transforms();
  CHECK(ran <= 40);
  a.push(zero.data(), zero.data(), 48000, sink);
  CHECK(a.transforms() == ran);
  for (size_t i = 0; i < centres.size(); ++i) CHECK(centres[i] == 1000.0 + 512.0 * static_cast<double>(i));
  CHECK(a.position() == 1000.0 + 48000 + 480000 + 480 + 48000 + 48000);
  CHECK(static_cast<double>(centres.size()) == doctest::Approx((a.position() - 1000.0 - k.delayFrames()) / 512.0).epsilon(0.01));
}

TEST_CASE("source analyser: chunking changes nothing; sound after silence reads as sound after zeros; NaN does not stay") {
  pq::DenormalGuard dg;
  std::mt19937 rng(11);
  std::normal_distribution<float> g(0.0f, 0.1f);
  for (const double sr : {48000.0, 96000.0}) {
    SourceKernel k(sr);
    Stereo x(120000);
    for (size_t i = 60000; i < x.l.size(); ++i) x.l[i] = g(rng), x.r[i] = g(rng);
    const auto a = columns(k, x, 480), b = columns(k, x, 77), c = columns(k, x, 4096);
    REQUIRE(a.size() == b.size());
    REQUIRE(a.size() == c.size());
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
      for (uint32_t r = 0; r < SourceColumn::kRows; ++r)
        worst = std::max({worst, std::fabs(static_cast<double>(a[i].power[r] - b[i].power[r])), std::fabs(static_cast<double>(a[i].power[r] - c[i].power[r]))});
    CHECK(worst < 1e-9);
  }
  SourceKernel k(48000.0);
  Stereo x(48000);
  addSine(x, 48000.0, 1000.0, 0.5, 0.5);
  x.l[100] = std::numeric_limits<float>::quiet_NaN();
  x.r[2000] = std::numeric_limits<float>::infinity();
  const auto cols = columns(k, x);
  for (const SourceColumn& c : cols) CHECK(std::isfinite(total(c)));
  CHECK(std::fabs(db(total(cols[70])) - db(0.25)) < 0.1);
  CHECK(cols[70].width[static_cast<size_t>(sourceRowOf(1000.0f)) / 4] < 0.01f);
}

TEST_CASE("source analyser: sound far over 0 dBFS is as loud as it gets, not silence (VS.49)") {
  pq::DenormalGuard dg;
  SourceKernel k(48000.0);
  for (const double amplitude : {1e3, 1e6, 1e20}) {
    CAPTURE(amplitude);
    Stereo x(48000);
    addSine(x, 48000.0, 1000.0, amplitude, amplitude);
    const auto cols = columns(k, x);
    for (const SourceColumn& c : cols) CHECK(std::isfinite(total(c)));
    CHECK(db(total(cols[70])) > 59.0);
    CHECK(cols[70].width[static_cast<size_t>(sourceRowOf(1000.0f)) / 4] < 0.01f);
  }
}

TEST_CASE("source analyser: an attack lands in its own column; newest() is the same picture, half the delay earlier") {
  pq::DenormalGuard dg;
  SourceKernel k(48000.0);
  CHECK(k.delayFrames() - k.newestDelayFrames() == 6 * 512);
  CHECK(k.delayFrames() < 48000 * 0.13);
  // A burst of a low and a high tone starting in the middle of column 60.
  Stereo x(48000);
  for (size_t i = 60 * 512; i < x.l.size(); ++i) {
    const double t = static_cast<double>(i - 60 * 512) / 48000.0;
    x.l[i] = x.r[i] = static_cast<float>(0.4 * std::sin(2 * kPi * 110.0 * t) + 0.4 * std::sin(2 * kPi * 3000.0 * t));
  }
  const auto cols = columns(k, x);
  double before = 0.0;
  for (size_t c = 0; c < 59; ++c) before += total(cols[c]);
  const double steady = total(cols[75]);
  CHECK(std::fabs(db(steady) - db(0.32)) < 0.1);
  CHECK(before < 0.1 * steady);  // of 59 columns, 5 of which see it in the long window
  SourceAnalyzer a(k);
  SourceColumn now;
  a.newest(now);
  CHECK(now.silent);
  double worst = 0.0;
  for (size_t i = 0; i + 512 <= x.l.size(); i += 512) {
    a.push(&x.l[i], &x.r[i], 512, [](const SourceColumn&) {});
    a.newest(now);
    const uint64_t c = a.computed();
    if (c == 0) continue;
    CHECK(now.centre == static_cast<double>((c - 1) * 512));
    if (c > 70 && c - 1 < cols.size()) worst = std::max(worst, std::fabs(db(total(now)) - db(total(cols[c - 1]))));
    if (c < 50) CHECK(now.silent);
  }
  CHECK(worst < 0.1);
  CHECK(now.width[20] < 0.01f);
}

// A second sound after a first one of 0.4 s and a pause: hits of 30 ms, 50 ms apart. What the newest columns say of the second
// one's width and pan where it is heard, from the first column whose middle is in it.
namespace {
struct Hits {
  double worst = 0.0;    // the farthest it is from the truth in a cell of the hits' sound (−35 dB of the loudest)
  double settled = 0.0;  // ms after the first hit's start: the last column that is over 0.02 off
};
enum class Sound { WideNoise, MonoNoise, MonoTones, LeftTones, RightTones };
Hits hits(Sound first, Sound hit, double pauseMs, float hitDb, float loHz, float hiHz) {
  SourceKernel k(48000.0);
  SourceAnalyzer a(k);
  std::mt19937 rng(5);
  std::normal_distribution<float> noise(0.0f, 0.2f);
  Stereo x(48000);
  auto put = [&](Sound s, double from, double seconds, float gain) {
    const auto at = static_cast<size_t>(from * 48000.0), n = static_cast<size_t>(seconds * 48000.0);
    for (size_t i = 0; i < n && at + i < x.l.size(); ++i) {
      const float g = gain * std::min(1.0f, static_cast<float>(std::min(i, n - i)) / 96.0f);
      float tones = 0.0f;
      for (const double hz : {110.0, 277.0, 700.0, 1500.0, 4000.0, 9000.0}) tones += static_cast<float>(0.1 * std::sin(2 * kPi * hz * static_cast<double>(i) / 48000.0));
      const float l = s == Sound::WideNoise || s == Sound::MonoNoise ? noise(rng) : s == Sound::RightTones ? 0.0f : tones;
      const float r = s == Sound::WideNoise ? noise(rng) : s == Sound::MonoNoise ? l : s == Sound::LeftTones ? 0.0f : tones;
      x.l[at + i] += g * l, x.r[at + i] += g * r;
    }
  };
  put(first, 0.1, 0.4, 1.0f);
  const double start = 0.5 + pauseMs / 1000.0;
  for (int i = 0; i < 4; ++i) put(hit, start + 0.08 * i, 0.03, std::pow(10.0f, hitDb / 20.0f));
  Hits h;
  SourceColumn now;
  uint64_t seen = 0;
  const auto c0 = static_cast<uint32_t>(sourceRowOf(loHz) / 4), c1 = static_cast<uint32_t>(sourceRowOf(hiHz) / 4);
  const float want = hit == Sound::WideNoise ? 1.0f : 0.0f;
  for (size_t i = 0; i + 64 <= x.l.size(); i += 64) {
    a.push(&x.l[i], &x.r[i], 64, [](const SourceColumn&) {});
    if (a.computed() == seen) continue;
    seen = a.computed();
    a.newest(now);
    const double ms = now.centre / 48.0 - start * 1000.0;
    if (now.silent || ms < 0.0) continue;
    std::vector<float> power(SourceColumn::kWidthCells), side(SourceColumn::kWidthCells);
    for (uint32_t r = 0; r < SourceColumn::kRows; ++r) power[r / 4] += now.power[r], side[r / 4] += now.side[r];
    const float loudest = *std::max_element(power.begin() + c0, power.begin() + c1);
    for (uint32_t c = c0; c < c1; ++c) {
      if (power[c] < loudest * 3e-4f || power[c] < 1e-8f) continue;
      double off = std::fabs(std::min(now.width[c], 1.0f) - want);
      if (hit == Sound::RightTones) off = std::fabs(side[c] / power[c] - 1.0f);
      h.worst = std::max(h.worst, off);
      if (off > 0.02) h.settled = std::max(h.settled, ms);
    }
  }
  return h;
}
}  // namespace

TEST_CASE("source analyser: a sound after a pause is as wide as it is from its first column on, whatever was before") {
  pq::DenormalGuard dg;
  for (const Sound first : {Sound::WideNoise, Sound::LeftTones})
    for (const Sound hit : {Sound::MonoNoise, Sound::MonoTones, Sound::RightTones})
      for (const float db : {0.0f, -20.0f})
        for (const double pause : {50.0, 200.0}) {
          CAPTURE(static_cast<int>(first));
          CAPTURE(static_cast<int>(hit));
          CAPTURE(db);
          CAPTURE(pause);
          CHECK(hits(first, hit, pause, db, 650.0f, 16000.0f).worst < 0.02);
          // The lows' window is 128 ms long: it still holds the end of what stopped less than 64 ms ago.
          const Hits low = hits(first, hit, pause, db, 60.0f, 600.0f);
          if (pause > 64.0) CHECK(low.worst < 0.02);
          else CHECK(low.settled < 50.0);
        }
  // Without a pause: from the first gap between the hits or the second one on (it was 350 ms at every frequency, after a pause as well).
  for (const float db : {0.0f, -20.0f}) {
    const Hits high = hits(Sound::WideNoise, Sound::MonoNoise, 0.0, db, 650.0f, 16000.0f), low = hits(Sound::WideNoise, Sound::MonoNoise, 0.0, db, 60.0f, 600.0f);
    MESSAGE("mono hits right after a wide sound (" << db << " dB): within 0.02 after " << high.settled << " ms, under 600 Hz " << low.settled << " ms");
    CHECK(high.settled < 90.0);
    CHECK(low.settled < 90.0);
  }
}

TEST_CASE("source analyser: steady unrelated channels stay as wide, and as steady, as an average of 100 ms makes them") {
  pq::DenormalGuard dg;
  SourceKernel k(48000.0);
  SourceAnalyzer a(k);
  std::mt19937 rng(5);
  std::normal_distribution<float> noise(0.0f, 0.1f);
  Stereo x(48000 * 8);
  for (size_t i = 0; i < x.l.size(); ++i) x.l[i] = noise(rng), x.r[i] = noise(rng);
  std::vector<double> sum(SourceColumn::kWidthCells), square(SourceColumn::kWidthCells);
  int n = 0;
  a.push(x.l.data(), x.r.data(), static_cast<uint32_t>(x.l.size()), [&](const SourceColumn& c) {
    if (c.centre < 24000.0) return;
    for (uint32_t w = 0; w < SourceColumn::kWidthCells; ++w) sum[w] += std::min(c.width[w], 1.0f), square[w] += std::min(c.width[w], 1.0f) * std::min(c.width[w], 1.0f);
    ++n;
  });
  // Before fadePast(): 0.874 ± 0.167, 0.930 ± 0.100, 0.965 ± 0.052, 0.979 ± 0.031.
  const float edge[] = {60.0f, 300.0f, 1500.0f, 6000.0f, 18000.0f};
  const double mean[] = {0.874, 0.930, 0.965, 0.979}, sway[] = {0.167, 0.100, 0.052, 0.031};
  for (int b = 0; b < 4; ++b) {
    double m = 0.0, s = 0.0;
    int cells = 0;
    for (uint32_t w = 0; w < SourceColumn::kWidthCells; ++w) {
      const float hz = sourceRowHz(4.0f * static_cast<float>(w) + 2.0f);
      if (hz < edge[b] || hz >= edge[b + 1]) continue;
      const double at = sum[w] / n;
      m += at, s += std::sqrt(square[w] / n - at * at), ++cells;
    }
    MESSAGE("unrelated noise " << edge[b] << " to " << edge[b + 1] << " Hz: width " << m / cells << " +- " << s / cells);
    CHECK(m / cells == doctest::Approx(mean[b]).epsilon(0.01));
    CHECK(s / cells < sway[b] * 1.1);
  }
}

TEST_CASE("source analyser: push allocates nothing") {
  pq::DenormalGuard dg;
  SourceKernel k(96000.0);
  SourceAnalyzer a(k);
  std::vector<float> x(4096);
  for (size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(std::sin(0.05 * static_cast<double>(i)));
  uint64_t n = 0;
  auto sink = [&](const SourceColumn&) { ++n; };
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (int i = 0; i < 40; ++i) a.push(x.data(), x.data(), 4096, sink);
          a.pushSilence(200000, sink);
          a.push(x.data(), x.data(), 4096, sink);
        }) == 0);
  CHECK(n > 300);
}

TEST_CASE("source analyser: its transform is the discrete Fourier transform") {
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  CHECK_FALSE(ComplexFft::validSize(1024));
  for (const uint32_t n : {2048u, 768u}) {
    CAPTURE(n);
    REQUIRE(ComplexFft::validSize(n));
    ComplexFft f(n);
    pq::AlignedBuffer<float> z(2 * n), re(n), im(n);
    std::vector<double> c(n), s(n);
    for (uint32_t i = 0; i < n; ++i) c[i] = std::cos(2.0 * kPi * i / n), s[i] = -std::sin(2.0 * kPi * i / n);
    // Noise, and a line in every residue the passes tell apart.
    for (int kind = 0; kind < 2; ++kind) {
      double all = 0.0;
      for (uint32_t i = 0; i < n; ++i) {
        z[2 * i] = kind == 0 ? u(rng) : static_cast<float>(c[(5 * i) % n] + 0.1 * c[(n / 2 - 3) * size_t{i} % n]);
        z[2 * i + 1] = kind == 0 ? u(rng) : static_cast<float>(s[(77 * i) % n]);
        all += double{z[2 * i]} * z[2 * i] + double{z[2 * i + 1]} * z[2 * i + 1];
      }
      CHECK(pq::alloc_trap::countRtViolations([&] { f.forward(z.data(), re.data(), im.data()); }) == 0);
      double worst = 0.0;
      for (uint32_t k = 0; k < n; ++k) {
        double x = 0.0, y = 0.0;
        for (uint32_t i = 0; i < n; ++i) {
          const size_t j = size_t{k} * i % n;
          x += z[2 * i] * c[j] - z[2 * i + 1] * s[j], y += z[2 * i] * s[j] + z[2 * i + 1] * c[j];
        }
        worst = std::max(worst, std::hypot(x - double{re[k]}, y - double{im[k]}));
      }
      CHECK(worst < 1e-6 * std::sqrt(all * n));  // -120 dB under the whole
    }
  }
}

TEST_CASE("source analyser: columns made of the kept spectra are the columns") {
  pq::DenormalGuard dg;
  SourceKernel k(48000.0);
  SourceAnalyzer a(k), b(k);
  SpectraQueue queue;
  a.keep(&queue);
  Stereo x(48000);
  addSine(x, 48000.0, 82.0, 0.3, 0.1);
  addSine(x, 48000.0, 1234.0, 0.1, 0.2);
  addSine(x, 48000.0, 9000.0, 0.05, 0.0);
  std::vector<SourceColumn> one, two;
  for (uint32_t i = 0; i + 512 <= x.l.size(); i += 512) {
    a.push(x.l.data() + i, x.r.data() + i, 512, [&](const SourceColumn& c) { one.push_back(c); });
    for (; !queue.empty(); queue.pop()) b.pushSpectra(queue.front(), [&](const SourceColumn& c) { two.push_back(c); });
  }
  REQUIRE(one.size() == two.size());
  REQUIRE(one.size() > 60);
  for (size_t i = 0; i < one.size(); ++i) {
    CAPTURE(i);
    CHECK(one[i].power == two[i].power);
    CHECK(one[i].side == two[i].side);
  }
}
