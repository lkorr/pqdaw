// VS.1: the print (pq/dsp/print_store.h): analysed columns on the song's grid keep their energy at any tempo, through
// loops and jumps; levels, revisions, silence, the memory limit, shares of a region against the truth, a reader beside the
// writer. "print store: a picture" leaves print_picture.png (the print beside the Spectrogram module's picture).

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <random>
#include <thread>
#include <vector>

#include "../support/test_png.h"
#include "pq/core/denormal_guard.h"
#include "pq/dsp/print_store.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/dsp/spectrogram.h"

using namespace pq::dsp;
using pq::kPpq;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSr = 48000.0;
constexpr auto kCol = static_cast<double>(PrintStore::kColumnTicks);

struct Stereo {
  std::vector<float> l, r;
  explicit Stereo(size_t n) : l(n), r(n) {}
};

double db(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

// A flat column: `power` in every row of [r0, r1), all at `pan`.
SourceColumn flat(float power, float pan, uint32_t r0 = 0, uint32_t r1 = PrintStore::kRows, float width = 0.5f) {
  SourceColumn c;
  for (uint32_t r = r0; r < r1; ++r) c.power[r] = power, c.side[r] = power * pan;
  c.width.fill(width);
  c.silent = false;
  return c;
}
const SourceColumn kSilent{};

// Analyses x while the song plays as `clock` says, printing into `source`.
struct Printer {
  SourceAnalyzer a;
  Printer(SourceKernel& k) : a(k) {}
  void push(PrintStore& s, const PrintClock& clock, uint32_t source, uint32_t revision, const float* l, const float* r, uint32_t n) {
    a.push(l, r, n, [&](const SourceColumn& c) {
      clock.spans(c.centre - 0.5 * c.frames, c.centre + 0.5 * c.frames,
                  [&](double t0, double t1) { s.write(source, t0, t1, revision, c); });
    });
  }
};

double ticksPerFrame(double bpm) { return bpm / 60.0 * static_cast<double>(kPpq) / kSr; }

// Mean power of a source over grid columns [c0, c1).
double mean(PrintStore& s, uint32_t source, int64_t c0, int64_t c1, float f0 = 20.0f, float f1 = 20000.0f, float p0 = -1.0f, float p1 = 1.0f) {
  const PrintStore::Region g{c0 * PrintStore::kColumnTicks, c1 * PrintStore::kColumnTicks, f0, f1, p0, p1};
  return s.view().energy(source, {&g, 1}) / (static_cast<double>(c1 - c0) * kCol);
}

// 8 s: a chord pad (saws) on the left, a melody (triangles) on the right, a kick in the middle, a sweep.
Stereo testSong() {
  Stereo x(static_cast<size_t>(8 * kSr));
  auto add = [&](size_t i, double v, double pan) {
    x.l[i] += static_cast<float>(v * std::cos((pan + 1.0) * kPi / 4.0));
    x.r[i] += static_cast<float>(v * std::sin((pan + 1.0) * kPi / 4.0));
  };
  const double chords[4][4] = {{130.81, 164.81, 196.0, 246.94}, {110.0, 130.81, 164.81, 196.0}, {87.31, 130.81, 174.61, 220.0}, {98.0, 123.47, 146.83, 196.0}};
  for (int c = 0; c < 4; ++c)
    for (const double f : chords[c])
      for (int h = 1; h * f < 9000.0; ++h)
        for (size_t i = 0; i < static_cast<size_t>(2 * kSr); ++i) {
          const double t = static_cast<double>(i) / kSr;
          const double env = std::min({1.0, t / 0.08, (2.0 - t) / 0.1});
          add(static_cast<size_t>(c * 2 * kSr) + i, 0.05 * env / h * std::exp(-f * h / 3500.0) * std::sin(2 * kPi * f * h * t), -0.8);
        }
  const double mel[16] = {659.3, 784, 880, 784, 659.3, 587.3, 523.3, 587.3, 659.3, 880, 1046.5, 987.8, 880, 784, 659.3, 587.3};
  for (int n = 0; n < 16; ++n)
    for (int h = 1; h < 12; h += 2)
      for (size_t i = 0; i < static_cast<size_t>(0.45 * kSr); ++i) {
        const double t = static_cast<double>(i) / kSr;
        const double env = std::min(1.0, t / 0.003) * std::exp(-t * 5.0) * std::min(1.0, (0.45 - t) / 0.01);
        const double vib = 0.6 * std::sin(2 * kPi * 5.5 * t);
        add(static_cast<size_t>(n * 0.5 * kSr) + i, 0.2 * env / (h * h) * std::sin(2 * kPi * mel[n] * h * t + h * vib), 0.7);
      }
  std::mt19937 rng(1);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  for (int n = 0; n < 16; ++n) {
    double ph = 0.0;
    for (size_t i = 0; i < static_cast<size_t>(0.35 * kSr); ++i) {
      const double t = static_cast<double>(i) / kSr;
      ph += 2 * kPi * (48.0 + 180.0 * std::exp(-t * 35.0)) / kSr;
      add(static_cast<size_t>(n * 0.5 * kSr) + i, 0.7 * std::exp(-t * 9.0) * std::sin(ph) + 0.15 * std::exp(-t * 400.0) * u(rng), 0.0);
    }
    if (n % 2 == 1)
      for (size_t i = 0; i < static_cast<size_t>(0.2 * kSr); ++i)
        add(static_cast<size_t>(n * 0.5 * kSr) + i, 0.12 * std::exp(-static_cast<double>(i) / kSr * 22.0) * u(rng), 0.0);
  }
  double ph = 0.0;
  for (size_t i = 0; i < x.l.size(); ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(x.l.size());
    ph += 2 * kPi * 200.0 * std::pow(80.0, t) / kSr;
    add(i, 0.03 * std::sin(ph), 0.0);
  }
  return x;
}

struct Rgb {
  double r, g, b;
};
Rgb heat(double db) {  // −84 … 0 dB
  const double u = std::clamp((db + 84.0) / 84.0, 0.0, 1.0);
  static constexpr double k[6][3] = {{0, 0, 6}, {50, 12, 94}, {130, 37, 105}, {213, 72, 65}, {249, 157, 28}, {252, 255, 190}};
  const double x = u * 5.0;
  const int i = std::min(4, static_cast<int>(x));
  const double f = x - i;
  return {k[i][0] + f * (k[i + 1][0] - k[i][0]), k[i][1] + f * (k[i + 1][1] - k[i][1]), k[i][2] + f * (k[i + 1][2] - k[i][2])};
}
}  // namespace

TEST_CASE("print clock: spans over loops, stops, tempo changes; what is forgotten is left out") {
  PrintClock c;
  std::vector<std::pair<double, double>> got;
  auto spans = [&](double a, double b) {
    got.clear();
    c.spans(a, b, [&](double x, double y) { got.emplace_back(x, y); });
  };
  for (int i = 0; i < 10; ++i) c.push(i * 100, 100, 1000 + i * 200, 2.0, true);  // runs on: one piece
  spans(150, 350);
  REQUIRE(got.size() == 1);
  CHECK(got[0] == std::pair{1300.0, 1700.0});
  c.push(1000, 40, 3000, 2.0, true);
  c.push(1040, 60, 1000, 2.0, true);  // the loop wraps
  c.push(1100, 100, 1120, 4.0, true);  // twice the tempo
  c.push(1200, 100, 1520, 4.0, false);  // stopped
  c.push(1300, 100, 9000, 4.0, true);
  spans(950, 1350);
  REQUIRE(got.size() == 4);
  CHECK(got[0] == std::pair{2900.0, 3080.0});
  CHECK(got[1] == std::pair{1000.0, 1120.0});
  CHECK(got[2] == std::pair{1120.0, 1520.0});
  CHECK(got[3] == std::pair{9000.0, 9200.0});
  CHECK(c.end() == 1400.0);
  spans(1210, 1290);
  CHECK(got.empty());
  for (int i = 0; i < 2000; ++i) c.push(1400 + i * 10, 10, (i % 2) * 5000, 1.0, true);
  spans(1300, 1500);
  CHECK(got.empty());
  spans(21390, 21400);
  REQUIRE(got.size() == 1);
  CHECK(got[0] == std::pair{5000.0, 5010.0});
}

TEST_CASE("print store: energy survives the way from samples to cells at any tempo") {
  pq::DenormalGuard dg;
  SourceKernel k(kSr);
  std::mt19937 rng(9);
  std::normal_distribution<float> g(0.0f, 0.05f);
  Stereo x(static_cast<size_t>(6 * kSr));
  for (size_t i = 0; i < x.l.size(); ++i) {
    const double t = static_cast<double>(i) / kSr;
    const float s = static_cast<float>(0.3 * std::sin(2 * kPi * 523.25 * t) + 0.2 * std::sin(2 * kPi * 65.4 * t));
    x.l[i] = 0.3f * s + g(rng);
    x.r[i] = 0.9f * s + 0.2f * g(rng);
  }
  for (const double bpm : {50.0, 120.0, 173.0, 400.0}) {
    PrintStore s;
    PrintClock clock;
    Printer p(k);
    double tick = 0.0, truth = 0.0, ticks = 0.0, low = 0.0;
    for (size_t i = 0; i + 256 <= x.l.size(); i += 256) {
      // The tempo wanders by a quarter up and down over the song.
      const double rate = ticksPerFrame(bpm) * (1.0 + 0.25 * std::sin(static_cast<double>(i) / 40000.0));
      clock.push(static_cast<double>(i), 256, tick, rate, true);
      p.push(s, clock, 3, 1, &x.l[i], &x.r[i], 256);
      if (i >= 48000 && i < 240000) {
        for (size_t j = i; j < i + 256; ++j) truth += rate * (static_cast<double>(x.l[j]) * x.l[j] + static_cast<double>(x.r[j]) * x.r[j]);
        ticks += rate * 256;
      }
      if (i < 48000) low += rate * 256;
      tick += rate * 256;
    }
    const PrintStore::Region all{static_cast<pq::Ticks>(low), static_cast<pq::Ticks>(low + ticks)};
    const PrintStore::Region tone{all.from, all.to, 500.0f, 550.0f};
    const double e = s.view().energy(3, {&all, 1}), t = s.view().energy(3, {&tone, 1});
    CAPTURE(bpm);
    CHECK(std::fabs(db(e) - db(truth)) < 0.15);  // (noise above 20 kHz: −0.1 dB of a tenth of it)
    CHECK(std::fabs(db(t / ticks) - db(0.9 * 0.09 / 2.0)) < 0.15);
  }
}

TEST_CASE("print store: a click's energy lands in its column") {
  pq::DenormalGuard dg;
  SourceKernel k(kSr);
  PrintStore s;
  PrintClock clock;
  Printer p(k);
  const double rate = ticksPerFrame(120.0);
  Stereo x(48000);
  const size_t at = 24100;  // grid column 48.2
  x.l[at] = x.r[at] = 1.0f;
  clock.push(0, 48000, 0, rate, true);
  p.push(s, clock, 0, 1, x.l.data(), x.r.data(), 48000);
  // Its spectrum is flat: 19980 / 24000 of 2.0 lies in the rows, over the click's one frame.
  const double want = 2.0 * 19980.0 / 24000.0 * rate;
  const PrintStore::Region all{0, 48 * 2 * PrintStore::kColumnTicks}, near{47 * PrintStore::kColumnTicks, 50 * PrintStore::kColumnTicks};
  const double e = s.view().energy(0, {&all, 1}), n = s.view().energy(0, {&near, 1});
  MESSAGE("click: " << db(e / want) << " dB in all, " << 100.0 * n / e << " % within a column of it");
  CHECK(std::fabs(db(e / want)) < 0.5);
  CHECK(n > 0.9 * e);
}

TEST_CASE("print store: loops and jumps print each place with its own sound") {
  pq::DenormalGuard dg;
  SourceKernel k(kSr);
  PrintStore s;
  PrintClock clock;
  Printer p(k);
  const double rate = ticksPerFrame(120.0);
  // One bar of the song, looped: 440 Hz in its first half, 2 kHz in its second. Then a jump to bar 9.
  const double bar = 4.0 * static_cast<double>(kPpq);
  double tick = 0.0, ph = 0.0;
  std::vector<float> l(128), r(128);
  for (int b = 0; b < 3 * 96000 / 128; ++b) {
    if (b == 2 * 96000 / 128) tick = 8 * bar + 1000.0;
    clock.push(b * 128, 128, tick, rate, true);
    for (int i = 0; i < 128; ++i) {
      const double hz = std::fmod(tick + i * rate, bar) < 0.5 * bar ? 440.0 : 2000.0;
      ph += 2 * kPi * hz / kSr;
      l[i] = r[i] = static_cast<float>(0.5 * std::sin(ph));
    }
    p.push(s, clock, 0, 1, l.data(), r.data(), 128);
    tick += 128 * rate;
    if (b < 2 * 96000 / 128 && tick >= bar - 1e-3) tick -= bar;
  }
  s.flush(0);
  // Away from the changes by the long window's half (64 ms, 7 columns) there is the one tone alone.
  for (const int64_t at : {int64_t{0}, int64_t{8 * 192}}) {
    CAPTURE(at);
    CHECK(std::fabs(db(mean(s, 0, at + 8, at + 88, 400, 480)) - db(0.25)) < 0.3);
    CHECK(mean(s, 0, at + 8, at + 88, 1000, 20000) < 1e-5);
    CHECK(mean(s, 0, at + 104, at + 160, 300, 700) < 1e-5);
    CHECK(std::fabs(db(mean(s, 0, at + 104, at + 160, 1900, 2100)) - db(0.25)) < 0.3);
  }
  const auto v = s.view();
  CHECK(v.printed(0, 0, static_cast<pq::Ticks>(bar), 1));
  CHECK_FALSE(v.printed(0, 0, static_cast<pq::Ticks>(bar), 2));
  CHECK(v.revision(0, 192) == 0);
  CHECK(v.revision(0, 8 * 192 - 1) == 0);
  CHECK(v.revision(0, 8 * 192) == 1);
}

// VS.31
TEST_CASE("print store: what is hidden is as if it was never printed, and comes back") {
  PrintStore s;
  const SourceColumn loud = flat(1e-3f, 0.0f), quiet = flat(1e-6f, 0.0f);
  const auto put = [&](int64_t c0, int64_t c1, uint32_t revision, const SourceColumn& c) { s.write(3, static_cast<double>(c0) * kCol, static_cast<double>(c1) * kCol, revision, c); };
  const auto revision = [&](int64_t c) { return s.view(false).revision(3, c); };
  const auto energy = [&](int64_t c0, int64_t c1) {
    PrintStore::Region g;
    g.from = c0 * PrintStore::kColumnTicks, g.to = c1 * PrintStore::kColumnTicks;
    return s.view(false).energy(3, std::span(&g, 1)) / static_cast<double>(PrintStore::kColumnTicks);
  };
  // It lay in [c0, c1); what is printed without it has a revision from `below` on.
  const auto gone = [](uint32_t id, int64_t c0, int64_t c1, int64_t until, uint32_t below) {
    PrintStore::Gone g;
    g.id = g.uncovered = id, g.early = std::max<int64_t>(c0 - 16, 0), g.place0 = g.c0 = c0, g.place1 = c1, g.c1 = c1, g.until = until, g.below = below;
    return g;
  };
  // Every level's columns, as a reader gets them.
  const auto picture = [&] {
    std::vector<uint8_t> all;
    for (uint32_t level = 0; level < PrintStore::kLevels; ++level)
      s.view(false).blocks(3, 0, 1024, level, [&](const PrintStore::Block& b) {
        for (uint32_t i = 0; i < b.columns; ++i) {
          all.push_back(static_cast<uint8_t>(b.revisions[i].load()));
          for (uint32_t r = 0; r < PrintStore::kRows; ++r) all.push_back(b.cells ? b.levels[size_t{i} * PrintStore::kRows + r] : uint8_t{0});
        }
      });
    return all;
  };

  SUBCASE("a stretch between others, on every level") {
    put(0, 640, 1, loud);
    s.flush(3);
    const std::vector<uint8_t> was = picture();
    const double whole = energy(0, 640);
    const uint32_t stamp = s.stamp();
    s.hide(3, gone(7, 128, 320, 1000, 2));
    CHECK(s.stamp() > stamp);  // (whoever draws it looks again)
    CHECK(revision(127) == 1);
    CHECK(revision(128) == 0);
    CHECK(revision(319) == 0);
    CHECK(revision(320) == 1);  // (it sounds before it, too: what sounds after it need not be its)
    CHECK_FALSE(s.view(false).gaveUp(3, 200));
    CHECK(energy(128, 320) == 0.0);
    CHECK(energy(0, 640) == doctest::Approx(whole * 0.7).epsilon(1e-3));
    s.view(false).blocks(3, 128, 192, 3, [&](const PrintStore::Block& b) {
      CHECK(b.revisions[0].load() == 0);
      for (uint32_t r = 0; r < PrintStore::kRows && b.cells; ++r) REQUIRE(b.levels[r] == 0);
    });
    s.show(3, 6, 3);  // (another one)
    CHECK(revision(200) == 0);
    s.show(3, 7, 3);
    CHECK(picture() == was);
    s.show(3, 7, 3);
    CHECK(picture() == was);
    // Off and on again, though nothing was printed in between.
    s.hide(3, gone(7, 128, 320, 1000, 4));
    CHECK(energy(128, 320) == 0.0);
    s.show(3, 7, 5);
    CHECK(picture() == was);
  }
  SUBCASE("what rings on goes with it, up to the next silence or the next clip") {
    put(0, 200, 1, kSilent), put(200, 300, 1, loud), put(300, 340, 1, quiet), put(340, 400, 1, kSilent), put(400, 450, 1, loud);
    s.flush(3);
    s.hide(3, gone(1, 184, 300, 400, 2));
    CHECK(energy(0, 400) == 0.0);
    CHECK(revision(339) == 0);
    CHECK(revision(345) == 1);
    CHECK(energy(400, 450) > 0.0);
    s.show(3, 1, 3);
    CHECK(energy(300, 340) > 0.0);
    s.hide(3, gone(1, 200, 300, 320, 4));  // (the next clip begins in its tail)
    CHECK(energy(200, 320) == 0.0);
    CHECK(energy(320, 340) > 0.0);
  }
  SUBCASE("what is still to come of it") {
    put(480, 500, 1, kSilent), put(500, 520, 1, loud);
    s.hide(3, gone(1, 500, 600, 700, 2));
    put(520, 530, 1, loud);  // heard before the edit
    CHECK(energy(480, 530) == 0.0);
    put(530, 560, 2, quiet);  // … and after it
    s.flush(3);
    CHECK(energy(500, 530) == 0.0);
    CHECK(revision(540) == 2);
    CHECK(energy(530, 560) > 0.0);
    s.show(3, 1, 3);
    CHECK(revision(505) == 1);
    CHECK(revision(525) == 1);
    CHECK(revision(540) == 2);
    CHECK(energy(500, 530) == doctest::Approx(30.0 * energy(505, 506)).epsilon(1e-3));
    // From then on an old revision is what it is.
    put(700, 710, 1, loud);
    CHECK(energy(700, 710) > 0.0);
  }
  SUBCASE("what was printed there since stays") {
    put(0, 256, 1, loud);
    s.hide(3, gone(1, 0, 256, 256, 2));
    put(0, 128, 2, kSilent);
    s.flush(3);
    s.show(3, 1, 3);
    CHECK(energy(0, 128) == 0.0);
    CHECK(revision(100) == 2);
    CHECK(revision(200) == 1);
    CHECK(energy(128, 256) > 0.0);
  }
  SUBCASE("only what was printed while it was there: not what is older or newer") {
    put(0, 64, 1, loud);  // live, before it came
    s.flush(3);
    s.show(3, 1, 2);
    put(64, 128, 2, loud);  // … while it was there
    s.flush(3);
    s.hide(3, gone(1, 0, 256, 256, 3));
    CHECK(energy(0, 64) > 0.0);
    CHECK(energy(64, 128) == 0.0);
    put(128, 192, 3, loud);  // … and since
    s.flush(3);
    PrintStore::Gone later = gone(1, 0, 256, 256, 9);  // (what came to its place after it has left, too)
    later.first = false, later.uncovered = 5;
    s.hide(3, later);
    CHECK(energy(0, 64) > 0.0);
    CHECK(energy(128, 192) > 0.0);
    PrintStore::Gone stranger = gone(8, 0, 256, 256, 9);  // (it had left before anything was printed here)
    stranger.first = false;
    s.hide(3, stranger);
    CHECK(energy(0, 64) > 0.0);
    // Back, off again: what was printed while it was away is not its.
    s.show(3, 1, 9);
    CHECK(energy(64, 128) > 0.0);
    s.hide(3, gone(1, 0, 256, 256, 10));
    CHECK(energy(64, 128) == 0.0);
    CHECK(energy(128, 192) > 0.0);
  }
  SUBCASE("a tail another one lies over, and goes from there") {
    put(0, 100, 1, loud), put(100, 164, 1, quiet), put(164, 200, 1, kSilent), put(200, 256, 1, loud);
    s.flush(3);
    s.show(3, 2, 2);
    s.hide(3, gone(1, 0, 100, 120, 2));  // the other one begins in its tail
    CHECK(energy(0, 120) == 0.0);
    CHECK(energy(120, 164) > 0.0);
    PrintStore::Gone rest = gone(1, 120, 120, 256, 3);
    rest.first = false, rest.tail = true, rest.uncovered = 2, rest.early = 120;
    CHECK(s.hide(3, rest));
    CHECK(energy(120, 164) == 0.0);
    CHECK(energy(200, 256) > 0.0);
    // Not where it did not ring up to there.
    rest.c0 = rest.c1 = rest.early = 200;
    CHECK_FALSE(s.hide(3, rest));
    CHECK(energy(200, 256) > 0.0);
    s.show(3, 1, 4);
    CHECK(energy(120, 164) > 0.0);
  }
  SUBCASE("the steps of a drag: where nothing was printed nothing is remembered") {
    put(0, 128, 1, loud);
    s.flush(3);
    CHECK(s.hide(3, gone(1, 0, 128, 128, 2)));
    s.show(3, 2, 2);
    CHECK_FALSE(s.hide(3, gone(2, 32, 160, 160, 3)));
    PrintStore::Gone later = gone(2, 32, 160, 160, 4);
    later.first = false;
    CHECK_FALSE(s.hide(3, later));
    // Printed, and another one lies over it: it is not forgotten.
    PrintStore::Gone under = gone(4, 200, 200, 200, 2);
    put(200, 264, 1, loud);
    s.flush(3);
    under.place1 = 264;
    CHECK(s.hide(3, under));
    CHECK(energy(200, 264) > 0.0);
  }
  SUBCASE("what lay under another one comes back with either") {
    put(0, 128, 1, loud);
    s.flush(3);
    s.show(3, 2, 2);  // it came, and lies over the second half
    s.hide(3, gone(1, 0, 64, 64, 2));
    CHECK(energy(64, 128) > 0.0);
    s.hide(3, gone(2, 64, 128, 128, 3));
    CHECK(energy(64, 128) > 0.0);  // (not its)
    PrintStore::Gone under = gone(1, 64, 128, 128, 3);
    under.first = false, under.uncovered = 2;
    s.hide(3, under);
    CHECK(energy(0, 128) == 0.0);
    SUBCASE("the one over it") {
      s.show(3, 2, 4);
      CHECK(energy(0, 64) == 0.0);
      CHECK(energy(64, 128) > 0.0);
    }
    SUBCASE("itself") {
      s.show(3, 1, 4);
      CHECK(energy(0, 64) > 0.0);
      CHECK(energy(64, 128) > 0.0);
    }
  }
  SUBCASE("where one that has nothing of it sounds, too, it stays") {
    put(0, 200, 1, loud);
    s.write(4, 50 * kCol, 80 * kCol, 1, quiet);
    s.write(4, 80 * kCol, 90 * kCol, 1, kSilent);
    s.flush(3), s.flush(4);
    const uint32_t other = 4;
    PrintStore::Gone g = gone(1, 0, 100, 200, 2);
    s.hide(3, g, std::span(&other, 1));
    CHECK(energy(0, 50) == 0.0);
    CHECK(energy(50, 80) > 0.0);
    CHECK(energy(80, 200) == 0.0);
  }
  SUBCASE("a sound that was there before it tells nothing about its tail") {
    put(0, 640, 1, loud);
    s.flush(3);
    s.hide(3, gone(1, 128, 256, 640, 2));
    CHECK(energy(0, 128) > 0.0);
    CHECK(revision(127) == 1);
    CHECK(energy(128, 256) == 0.0);
    CHECK(revision(256) == 1);
    PrintStore::Gone g = gone(2, 400, 500, 640, 2);  // (but a clip that ended there)
    g.joined = true;
    s.hide(3, g);
    CHECK(revision(399) == 1);
    CHECK(energy(400, 640) == 0.0);
  }
  SUBCASE("a source that was cleared, one that was never printed") {
    put(0, 128, 1, loud);
    s.hide(3, gone(1, 0, 128, 128, 2));
    s.clear(3);
    s.show(3, 1, 3);
    CHECK(energy(0, 128) == 0.0);
    s.hide(9, gone(1, 0, 128, 128, 2)), s.show(9, 1, 3), s.hide(1u << 30, gone(1, 0, 128, 128, 2)), s.show(1u << 30, 1, 3);
  }
}

TEST_CASE("print store: what is hidden is given up before anything that can be seen") {
  PrintStore::Config c;
  c.maxBytes = size_t{6} << 20;
  PrintStore s(c);
  const auto put = [&](uint32_t source, int64_t c0, int64_t c1) { s.write(source, static_cast<double>(c0) * kCol, static_cast<double>(c1) * kCol, 1, flat(1e-3f, 0.0f)); };
  put(0, 0, 30 * 64), put(1, 0, 30 * 64);
  s.flush(0), s.flush(1);
  PrintStore::Gone g;
  g.id = g.uncovered = 1, g.place1 = g.c1 = g.until = 30 * 64, g.below = 2;
  s.hide(1, g);
  put(2, 0, 40 * 64);  // more than there is room for beside them
  s.flush(2);
  CHECK(s.bytes() <= c.maxBytes);
  const auto view = s.view(false);
  uint32_t fine = 0;
  view.blocks(0, 0, 30 * 64, 0, [&](const PrintStore::Block& b) { fine += b.level == 0 ? 1 : 0; });
  CHECK(fine == 30);
  for (int64_t k = 0; k < 30 * 64; k += 64) CHECK_FALSE(view.gaveUp(1, k));  // (nobody looks for it)
}

// VS.31
TEST_CASE("print store: how far what is being played has been printed") {
  PrintStore s;
  const auto c = static_cast<double>(PrintStore::kColumnTicks);
  const SourceColumn loud = flat(1e-3f, 0.0f);
  const auto head = [&] { return s.view(false).head(3); };
  CHECK(head() == -1);
  s.write(3, 0.0, 400.0 * c, 1, loud);
  s.flush(3);
  CHECK(head() == -1);  // a print that is there: nobody follows it
  s.write(3, 100.0 * c, 110.5 * c, 1, loud);
  s.follow(3);
  CHECK(head() == 110);  // (the open column is the old one yet)
  s.write(3, 110.5 * c, 112.0 * c, 1, loud);
  s.follow(3);
  CHECK(head() == 112);
  s.write(3, 40.0 * c, 41.25 * c, 1, SourceColumn{});  // it goes back
  s.follow(3);
  CHECK(head() == 41);
  s.flush(3);
  CHECK(head() == 41);
  s.clear(3);
  CHECK(head() == -1);
}

TEST_CASE("print store: columns denser and sparser than the grid are averaged by power over time") {
  PrintStore s;
  // Four to a column, one of them loud: a quarter of its power. Then one over three columns: the same in each.
  for (int i = 0; i < 4; ++i) s.write(0, i * kCol / 4, (i + 1) * kCol / 4, 1, flat(i == 2 ? 0.4f : 0.0004f, i == 2 ? 0.5f : -1.0f));
  s.write(0, kCol, 4 * kCol, 1, flat(0.01f, 0.0f));
  // A column and a half at 0.02, then half a one at 0.06.
  s.write(0, 4 * kCol, 5.5 * kCol, 1, flat(0.02f, 0.0f));
  s.write(0, 5.5 * kCol, 6 * kCol, 1, flat(0.06f, 0.0f));
  s.flush(0);
  auto row = [&](int64_t c) { return mean(s, 0, c, c + 1) / 384.0; };
  CHECK(std::fabs(db(row(0)) - db(0.1003)) < 0.3);
  CHECK(std::fabs(db(row(1)) - db(0.01)) < 0.3);
  CHECK(row(2) == row(1));
  CHECK(row(3) == row(1));
  CHECK(std::fabs(db(row(4)) - db(0.02)) < 0.3);
  CHECK(std::fabs(db(row(5)) - db(0.04)) < 0.3);
  const auto v = s.view();
  v.blocks(0, 0, 1, 0, [&](const PrintStore::Block& b) { CHECK(PrintStore::panOf(b.pans[100]) == doctest::Approx(0.4955).epsilon(0.02)); });
}

TEST_CASE("print store: revisions, silence, partial columns") {
  PrintStore s;
  s.write(5, 0, 100 * kCol, 3, flat(0.1f, 0.0f));
  s.flush(5);
  const size_t full = s.bytes();
  {
    const auto v = s.view();
    CHECK(v.printed(5, 0, 100 * PrintStore::kColumnTicks, 3));
    CHECK(v.revision(5, 100) == 0);
    CHECK(v.revision(4, 0) == 0);
  }
  // Heard for a fifth of the column only: does not replace a print of the same revision, does an outdated one.
  s.write(5, 10.8 * kCol, 11 * kCol, 3, flat(0.001f, 0.0f));
  s.flush(5);
  CHECK(std::fabs(db(mean(s, 5, 10, 11) / 384) - db(0.1)) < 0.3);
  s.write(5, 10.8 * kCol, 11 * kCol, 4, flat(0.001f, 0.0f));
  s.flush(5);
  CHECK(std::fabs(db(mean(s, 5, 10, 11) / 384) - db(0.001)) < 0.3);
  CHECK(s.view().revision(5, 10) == 4);
  s.view().blocks(5, 0, 64, 1, [&](const PrintStore::Block& b) {
    CHECK(b.level == 1);
    CHECK(b.columns == 16);
    CHECK(b.revisions[2].load() == 3);  // the oldest of columns 8 … 11
  });
  // The part is silent now: printed, without cells, and the memory is back.
  s.write(5, 0, 100 * kCol, 5, kSilent);
  s.flush(5);
  CHECK(mean(s, 5, 0, 100) == 0.0);
  CHECK(s.view().printed(5, 0, 100 * PrintStore::kColumnTicks, 5));
  CHECK(s.bytes() < full - 140000);
  int blocks = 0;
  s.view().blocks(5, 0, 192, 0, [&](const PrintStore::Block& b) {
    CHECK_FALSE(b.cells);
    CHECK(b.stamp > 0);
    ++blocks;
  });
  CHECK(blocks == 2);
  // A mixed column is as old as its oldest part.
  s.write(5, 0, 0.5 * kCol, 5, flat(0.1f, 0.0f));
  s.write(5, 0.5 * kCol, kCol, 6, flat(0.1f, 0.0f));
  CHECK(s.view().revision(5, 0) == 5);
  s.clear(5);
  CHECK(s.view().revision(5, 0) == 0);
  CHECK(s.bytes() == 0);
}

TEST_CASE("print store: coarse levels and queries agree with the cells; behind levels are not used") {
  std::mt19937 rng(2);
  std::uniform_real_distribution<float> u(0.0f, 1.0f);
  PrintStore s;
  std::vector<SourceColumn> truth;
  for (int c = 0; c < 300; ++c) {
    SourceColumn x = kSilent;
    if (c % 7 != 0 && (c < 128 || c > 200)) {
      x.silent = false;
      for (uint32_t r = 0; r < PrintStore::kRows; ++r) {
        x.power[r] = std::pow(10.0f, -8.0f * u(rng));
        x.side[r] = x.power[r] * (r % 3 == 0 ? -0.75f : 0.25f);
      }
      x.width.fill(1.0f);
    }
    truth.push_back(x);
    s.write(0, c * kCol, (c + 1) * kCol, 1, x);
  }
  // No flush: columns 296 … 299 complete their group, 256 … 299's larger ones are behind.
  const auto v = s.view();
  for (int i = 0; i < 400; ++i) {
    const double a = 300.0 * u(rng), b = std::min(300.0, a + 200.0 * u(rng) * u(rng) + 0.1);
    const float r0 = 380.0f * u(rng), r1 = std::min(384.0f, r0 + 0.2f + 200.0f * u(rng));
    const bool panned = i % 2 == 1;
    PrintStore::Region g{static_cast<pq::Ticks>(a * kCol), static_cast<pq::Ticks>(b * kCol), sourceRowHz(r0), sourceRowHz(r1)};
    if (panned) g.panLo = 0.0f, g.panHi = 0.5f;
    double want = 0.0;
    const double ta = static_cast<double>(g.from) / kCol, tb = static_cast<double>(g.to) / kCol;
    for (int c = static_cast<int>(ta); c < tb && c < 300; ++c) {
      const double w = std::min(tb, c + 1.0) - std::max(ta, static_cast<double>(c));
      for (auto r = static_cast<uint32_t>(r0); static_cast<float>(r) < r1; ++r) {
        if (panned && r % 3 == 0) continue;
        const float h = std::min(r1, static_cast<float>(r + 1)) - std::max(r0, static_cast<float>(r));
        want += w * static_cast<double>(h) * truth[static_cast<size_t>(c)].power[r];
      }
    }
    const double got = v.energy(0, {&g, 1}) / kCol;
    CAPTURE(a);
    CAPTURE(b);
    CAPTURE(r0);
    CAPTURE(r1);
    if (want > 1e-6) CHECK(std::fabs(db(got) - db(want)) < 0.5);
  }
  for (uint32_t level = 1; level < 4; ++level)
    v.blocks(0, 0, 192, level, [&](const PrintStore::Block& b) {
      REQUIRE(b.level == level);
      if (!b.cells) return;
      for (uint32_t i = 0; i < b.columns; ++i)
        for (uint32_t r = 0; r < PrintStore::kRows; r += 37) {
          double p = 0.0, side = 0.0;
          const auto n = static_cast<int64_t>(PrintStore::span(level));
          for (int64_t c = b.column + i * n; c < b.column + (i + 1) * n; ++c)
            p += truth[static_cast<size_t>(c)].power[r], side += truth[static_cast<size_t>(c)].side[r];
          const uint8_t got = b.levels[i * PrintStore::kRows + r];
          if (p > 0.0) {
            CHECK(std::fabs(static_cast<double>(PrintStore::levelDb(got)) - db(p / static_cast<double>(n))) < 0.8);
            CHECK(std::fabs(static_cast<double>(PrintStore::panOf(b.pans[i * PrintStore::kRows + r])) - side / p) < 0.05);
          } else {
            CHECK(got == 0);
          }
        }
    });
}

TEST_CASE("print store: the memory limit drops fine columns nobody looks at first, and what is left still sums") {
  PrintStore::Config cfg;
  cfg.maxBytes = 3000000;  // about 40 chunks in full
  PrintStore s(cfg);
  auto look = [&](int64_t a, int64_t b) {
    std::vector<uint32_t> levels;
    s.view().blocks(1, a, b, 0, [&](const PrintStore::Block& x) { levels.push_back(x.cells ? x.level : 9); });
    return levels;
  };
  s.write(1, 0, 640 * kCol, 1, flat(0.01f, 0.3f));  // 10 chunks, looked at all the time
  for (int c = 10; c < 100; ++c) {
    s.write(1, c * 64 * kCol, (c + 1) * 64 * kCol, 1, flat(0.01f, 0.3f));
    const auto seen = look(0, 640);
    CHECK(std::count(seen.begin(), seen.end(), 0u) == 10);
    CHECK(s.bytes() <= cfg.maxBytes);
  }
  // The oldest unseen ones have lost their fine columns, not their sound.
  auto levels = look(640, 6400);
  REQUIRE(levels.size() == 90);
  CHECK(levels.front() == 1);
  CHECK(levels.back() == 0);
  CHECK(std::is_sorted(levels.rbegin(), levels.rend()));
  CHECK(std::fabs(db(mean(s, 1, 645, 900) / 384.0) - db(0.01)) < 0.5);
  CHECK(std::fabs(db(mean(s, 1, 0, 6400) / 384.0) - db(0.01)) < 0.5);
  // Playing into one brings them back, the rest of it as fine as it is known.
  s.write(1, 650 * kCol, 652 * kCol, 1, flat(0.1f, 0.0f));
  s.flush(1);
  CHECK(look(640, 641).front() == 0);
  CHECK(std::fabs(db(mean(s, 1, 650, 652) / 384.0) - db(0.1)) < 0.5);
  CHECK(std::fabs(db(mean(s, 1, 653, 700) / 384.0) - db(0.01)) < 0.8);
  // Far more than fits even coarsely: the longest unseen are forgotten, and say so.
  for (int c = 100; c < 1200; ++c) s.write(1, c * 64 * kCol, (c + 1) * 64 * kCol, 1, flat(0.01f, 0.3f));  // (5 KB each)
  CHECK(s.bytes() <= cfg.maxBytes);
  const auto v = s.view();
  CHECK(v.revision(1, 700) == 0);
  CHECK(v.revision(1, 1199 * 64) == 1);
}

TEST_CASE("print store: shrunk, it is as small as it gets without forgetting anything, and what was seen last is as it was") {
  PrintStore s;
  constexpr int kChunks = 100;
  constexpr uint32_t kSources = 2;
  for (uint32_t k = 0; k < kSources; ++k) {
    s.write(k, 0, kChunks * 64 * kCol, 1, flat(0.01f, 0.3f));
    s.flush(k);
  }
  const PrintStore::Gone gone{.id = 7, .uncovered = 7, .place0 = 6272, .place1 = 6336, .early = 6272, .c0 = 6272, .c1 = 6336, .until = 6336, .below = 2};
  REQUIRE(s.hide(1, gone));  // (a clip that was deleted: chunk 98)
  const auto levels = [&](uint32_t k, int64_t a, int64_t b) {
    std::vector<uint32_t> out;
    s.view(false).blocks(k, a, b, 0, [&](const PrintStore::Block& x) { out.push_back(x.cells ? x.level : 9); });
    return out;
  };
  const auto look = [&] { s.view().blocks(0, 640, 1280, 0, [](const PrintStore::Block&) {}); };  // chunks 10 to 19 are on screen
  for (int i = 0; i < 4; ++i) look();
  const size_t full = s.bytes();
  REQUIRE(full > size_t{12} << 20);
  s.shrink(full);  // (it is no larger)
  CHECK(s.bytes() == full);

  s.shrink(size_t{8} << 20);
  CHECK(s.bytes() <= size_t{8} << 20);
  CHECK(s.bytes() + 100000 > size_t{8} << 20);
  s.shrink(0);  // as far as it goes
  CHECK(s.bytes() < size_t{2200000});  // (10 chunks in full and the hidden one, 5 KB of each of the others)
  const auto now = levels(0, 0, kChunks * 64);
  REQUIRE(now.size() == static_cast<size_t>(kChunks));
  for (int c = 0; c < kChunks; ++c) {
    CAPTURE(c);
    CHECK(now[static_cast<size_t>(c)] == (c >= 10 && c < 20 ? 0u : 2u));
  }
  for (uint32_t k = 0; k < kSources; ++k) {
    CHECK(s.view(false).printed(k, 0, 98 * 64 * PrintStore::kColumnTicks, 1));
    CHECK(std::fabs(db(mean(s, k, 0, 98 * 64) / 384.0) - db(0.01)) < 0.5);
  }
  s.show(1, 7, 3);  // the delete is undone
  CHECK(levels(1, 6272, 6336) == std::vector<uint32_t>{0u});
  CHECK(s.view(false).printed(1, 0, kChunks * 64 * PrintStore::kColumnTicks, 1));
  // It is played on: there is room again.
  s.write(0, 0, 64 * kCol, 1, flat(0.1f, 0.3f));
  s.flush(0);
  CHECK(levels(0, 0, 64) == std::vector<uint32_t>{0u});
}

TEST_CASE("print store: at the limit it is full to within a few chunks, the oldest go first, and what is left is what was printed") {
  PrintStore::Config cfg;
  cfg.maxBytes = size_t{8} << 20;  // about 110 chunks in full
  PrintStore s(cfg), all;
  std::mt19937 rng(9);
  std::uniform_int_distribution<int> level(0, 60);
  constexpr uint32_t kSources = 3;
  constexpr int kChunks = 90;
  size_t least = cfg.maxBytes;
  bool full = false;
  for (int c = 0; c < kChunks * 64; ++c) {
    for (uint32_t k = 0; k < kSources; ++k) {
      const SourceColumn x = flat(std::pow(10.0f, -0.1f * static_cast<float>(level(rng))), 0.3f, 10 * k, 300);
      s.write(k, c * kCol, (c + 1) * kCol, 1, x);
      all.write(k, c * kCol, (c + 1) * kCol, 1, x);
      REQUIRE(s.bytes() <= cfg.maxBytes);
    }
    if (c % 32 == 0) (void)s.view();  // (somebody looks, at nothing: what is old is unseen)
    full = full || s.bytes() + 100000 > cfg.maxBytes;
    if (full) least = std::min(least, s.bytes());
  }
  REQUIRE(full);
  // A 64th is free at most, and what one chunk is made of.
  CHECK(least + cfg.maxBytes / 64 + 300000 > cfg.maxBytes);
  const auto v = s.view(), w = all.view();
  for (uint32_t k = 0; k < kSources; ++k) {
    std::vector<uint32_t> levels;
    v.blocks(k, 0, kChunks * 64, 0, [&](const PrintStore::Block& b) {
      REQUIRE(b.cells);
      levels.push_back(b.level);
      w.blocks(k, b.column, b.column + 64, b.level, [&](const PrintStore::Block& q) {
        REQUIRE(q.level == b.level);
        CHECK(std::memcmp(q.levels, b.levels, size_t{b.columns} * PrintStore::kRows) == 0);
        CHECK(std::memcmp(q.pans, b.pans, size_t{b.columns} * PrintStore::kRows) == 0);
        CHECK(std::memcmp(q.widths, b.widths, size_t{b.columns} * PrintStore::kWidthCells) == 0);
      });
    });
    REQUIRE(levels.size() == kChunks);
    CHECK(levels.front() == 1);
    CHECK(levels.back() == 0);
    CHECK(std::is_sorted(levels.rbegin(), levels.rend()));
  }
}

TEST_CASE("print store: a song that is far over the limit in fine columns is still known as a whole, as it was printed") {
  PrintStore::Config cfg;
  cfg.maxBytes = size_t{4} << 20;  // 4 prints of 90 chunks: 27 MB, 6.8 without the fine columns, 1.9 as a whole
  PrintStore s(cfg), all;
  std::mt19937 rng(11);
  std::uniform_int_distribution<int> level(0, 60);
  constexpr uint32_t kSources = 4;
  constexpr int kChunks = 90, kColumns = kChunks * 64;
  for (int c = 0; c < kColumns; ++c) {
    for (uint32_t k = 0; k < kSources; ++k) {
      const SourceColumn x = c / 100 % 5 == 4 ? kSilent : flat(std::pow(10.0f, -0.1f * static_cast<float>(level(rng))), 0.3f, 10 * k, 300);
      s.write(k, c * kCol, (c + 1) * kCol, 1, x);
      all.write(k, c * kCol, (c + 1) * kCol, 1, x);
    }
    REQUIRE(s.bytes() <= cfg.maxBytes);
    if (c % 32 != 31) continue;
    // What is on screen (the newest columns, as they are printed) stays fine.
    const auto v = s.view();
    for (uint32_t k = 0; k < kSources; ++k)
      v.blocks(k, c - 127, c + 1, 0, [&](const PrintStore::Block& b) { CHECK((b.level == 0 || !b.cells)); });
  }
  const auto same = [&](const PrintStore::View& v, const PrintStore::View& w, uint32_t k, uint32_t asked) {
    int blocks = 0;
    v.blocks(k, 0, kColumns, asked, [&](const PrintStore::Block& b) {
      ++blocks;
      CHECK(b.level <= std::max(asked, 2u));
      w.blocks(k, b.column, b.column + 64, b.level, [&](const PrintStore::Block& q) {
        REQUIRE(q.cells == b.cells);
        for (uint32_t i = 0; i < b.columns; ++i) REQUIRE(q.revisions[i].load() == b.revisions[i].load());
        if (!b.cells) return;
        CHECK(std::memcmp(q.levels, b.levels, size_t{b.columns} * PrintStore::kRows) == 0);
        CHECK(std::memcmp(q.pans, b.pans, size_t{b.columns} * PrintStore::kRows) == 0);
        CHECK(std::memcmp(q.widths, b.widths, size_t{b.columns} * PrintStore::kWidthCells) == 0);
      });
    });
    CHECK(blocks == kChunks);
  };
  {
    const auto v = s.view(), w = all.view();
    for (uint32_t k = 0; k < kSources; ++k) {
      for (const uint32_t asked : {0u, 1u, 2u, 3u}) same(v, w, k, asked);
      CHECK(v.printed(k, 0, kColumns * PrintStore::kColumnTicks, 1));
      const PrintStore::Region song{0, kColumns * PrintStore::kColumnTicks}, part{100 * PrintStore::kColumnTicks, 1500 * PrintStore::kColumnTicks, 100.0f, 2000.0f};
      CHECK(v.energy(k, {&song, 1}) == w.energy(k, {&song, 1}));
      CHECK(std::fabs(db(v.energy(k, {&part, 1})) - db(w.energy(k, {&part, 1}))) < 0.2);
    }
  }
  // Played again there: what is new is fine, what is not stays as it was known.
  const PrintStore::Region rest{16 * PrintStore::kColumnTicks, 64 * PrintStore::kColumnTicks};
  const double was = s.view().energy(0, {&rest, 1});
  s.write(0, 2 * kCol, 5 * kCol, 2, flat(0.5f, -0.5f));
  s.flush(0);
  CHECK(std::fabs(db(mean(s, 0, 2, 5) / 384.0) - db(0.5)) < 0.5);
  CHECK(std::fabs(db(s.view().energy(0, {&rest, 1})) - db(was)) < 0.05);
  CHECK(s.view().revision(0, 3) == 2);
  CHECK(s.view().revision(0, 20) == 1);
}

TEST_CASE("print store: a bar known only in steps keeps the energy of its hits when a part of it is played again") {
  for (const int others : {60, 420}) {  // so many chunks after it: known in steps of 4, of 16
    CAPTURE(others);
    PrintStore::Config cfg;
    cfg.maxBytes = size_t{3} << 20;
    PrintStore s(cfg);
    // One column in 16 sounds, and at the end two in four.
    for (int c = 0; c < 64; ++c) s.write(0, c * kCol, (c + 1) * kCol, 1, c % 16 == 5 || c >= 60 ? (c == 61 || c == 62 ? kSilent : flat(0.1f, 0.3f)) : kSilent);
    s.flush(0);
    s.write(1, 0, others * 64 * kCol, 1, flat(0.01f, 0.0f));
    for (int i = 0; i < 4; ++i) (void)s.view();
    s.write(1, others * 64 * kCol, (others + 20) * 64 * kCol, 1, flat(0.01f, 0.0f));
    uint32_t level = 9;
    s.view().blocks(0, 0, 64, 0, [&](const PrintStore::Block& b) { level = b.level; });
    REQUIRE(level == (others == 60 ? 1u : 2u));
    const PrintStore::Region rest{16 * PrintStore::kColumnTicks, 64 * PrintStore::kColumnTicks};
    const double was = s.view().energy(0, {&rest, 1});
    CHECK(std::fabs(db(was) - db(5 * 384 * 0.1 * kCol)) < 0.5);
    s.write(0, 2 * kCol, 3 * kCol, 2, flat(0.5f, 0.0f));
    s.flush(0);
    s.view().blocks(0, 0, 64, 0, [&](const PrintStore::Block& b) { level = b.level; });
    REQUIRE(level == 0);
    const PrintStore::Region whole{0, 64 * PrintStore::kColumnTicks};
    CHECK(std::fabs(db(s.view().energy(0, {&rest, 1})) - db(was)) < 0.6);  // (two roundings)
    CHECK(std::fabs(db(s.view().energy(0, {&whole, 1})) - db((5 * 0.1 + 0.1 + 0.5) * 384 * kCol)) < 0.6);
    s.view().blocks(0, 0, 64, 0, [&](const PrintStore::Block& b) {  // column by column: hits, and nothing beside them
      for (const uint32_t c : {5u, 21u, 37u, 53u, 60u, 63u}) CHECK(std::fabs(static_cast<double>(PrintStore::levelDb(b.levels[size_t{c} * PrintStore::kRows + 7])) + 10.0) < 1.1);
      for (const uint32_t c : {0u, 6u, 20u, 22u, 61u}) CHECK(b.levels[size_t{c} * PrintStore::kRows + 7] == 0);
    });
    CHECK(s.view().revision(0, 21) == 1);
  }
}

TEST_CASE("print store: what is being written is not given up for another source's, also when nobody looks") {
  PrintStore::Config cfg;
  cfg.maxBytes = size_t{8} << 20;
  PrintStore s(cfg);
  constexpr uint32_t kSources = 12;
  int coarse = 0, other = 0;
  for (int c = 0; c < 64 * 64; ++c) {
    for (uint32_t k = 0; k < kSources; ++k) s.write(k, c * kCol, (c + 1) * kCol, 1, flat((c + static_cast<int>(k)) % 2 == 0 ? 0.1f : 0.001f, 0.0f));
    if (c % 64 != 63) continue;
    REQUIRE(s.bytes() <= cfg.maxBytes);
    const auto v = s.view(false);
    for (uint32_t k = 0; k < kSources; ++k)
      v.blocks(k, c - 63, c + 1, 0, [&](const PrintStore::Block& b) {
        if (b.level != 0) {
          ++coarse;
          return;
        }
        for (uint32_t i = 0; i < 64; ++i)
          if (std::fabs(static_cast<double>(PrintStore::levelDb(b.levels[size_t{i} * PrintStore::kRows])) - ((i + k) % 2 == 0 ? -10.0 : -30.0)) > 0.3) ++other;
      });
  }
  CHECK(coarse == 0);
  CHECK(other == 0);
}

TEST_CASE("print store: what was given up for the memory is told from what was never printed") {
  PrintStore::Config cfg;
  cfg.maxBytes = 3000000;
  PrintStore s(cfg);
  s.write(1, 10 * kCol, 50 * kCol, 1, flat(0.01f, 0.3f));  // a part of the first chunk
  s.flush(1);
  for (int64_t c = 0; c < 64; ++c) CHECK_FALSE(s.view().gaveUp(1, c));
  // Enough of another source that all of it goes, its coarsest columns too. (A look now and then, as the window has them: what nobody
  // sees goes first.)
  for (int c = 0; c < 1200; ++c) {
    s.write(2, c * 64 * kCol, (c + 1) * 64 * kCol, 1, flat(0.01f, 0.3f));
    s.view().blocks(2, c * 64, (c + 1) * 64, 0, [](const PrintStore::Block&) {});
  }
  s.flush(2);
  {
    const auto v = s.view();
    REQUIRE(v.revision(1, 20) == 0);
    for (int64_t c = 0; c < 64; ++c) {
      CAPTURE(c);
      CHECK(v.gaveUp(1, c) == (c >= 10 && c < 50));
    }
    CHECK_FALSE(v.gaveUp(1, 64));     // a chunk that never was
    CHECK_FALSE(v.gaveUp(1, -1));
    CHECK_FALSE(v.gaveUp(7, 20));     // a source that never was
    CHECK_FALSE(v.gaveUp(2, 1199 * 64));  // known
    CHECK_FALSE(v.gaveUp(2, 1200 * 64));  // never printed
  }
  // Played again it is known again, silence too; and a number that is used again starts as if there had been nothing.
  s.write(1, 20 * kCol, 30 * kCol, 2, kSilent);
  s.flush(1);
  CHECK_FALSE(s.view().gaveUp(1, 25));
  CHECK(s.view().revision(1, 25) == 2);
  CHECK(s.view().gaveUp(1, 15));
  s.clear(1);
  CHECK_FALSE(s.view().gaveUp(1, 15));
}

TEST_CASE("print store: a reader beside the writer sees only valid cells, and what is dropped stays readable") {
  // Once with room for everything (then a fine cell is exactly one of the levels written), once with a limit of about 20
  // chunks (fine columns come and go; a cell may be the mean of some, never more than the loudest).
  for (const bool tight : {false, true}) {
    CAPTURE(tight);
    PrintStore::Config cfg;
    if (tight) cfg.maxBytes = 1500000;
    PrintStore s(cfg);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
      pq::DenormalGuard dg;
      std::mt19937 rng(1);
      const SourceColumn loud = flat(0.1f, 1.0f), soft = flat(0.001f, -1.0f);
      for (int i = 0; i < 40000; ++i) {
        const auto c = static_cast<double>(rng() % 4000);
        const uint32_t source = rng() % 3;
        s.write(source, c * kCol, (c + 1 + rng() % 5) * kCol, 1 + rng() % 9, i % 11 == 0 ? kSilent : i % 2 == 0 ? loud : soft);
        if (i % 5000 == 4999) s.clear(rng() % 3);
      }
      stop.store(true);
    });
    uint64_t cells = 0, bad = 0, looks = 0;
    std::mt19937 rng(77);
    while (!stop.load()) {
      const auto v = s.view();
      const uint32_t source = rng() % 3, level = rng() % 4;
      const int64_t a = rng() % 4000;
      v.blocks(source, a, a + 200, level, [&](const PrintStore::Block& b) {
        if (!b.cells) return;
        for (size_t i = 0; i < size_t{b.columns} * PrintStore::kRows; i += 61, ++cells) {
          if (b.levels[i] == 0) continue;
          const float p = PrintStore::levelDb(b.levels[i]);
          if (p > -9.0f) ++bad;
          if (!tight && b.level == 0 && std::fabs(p + 10.0f) > 0.6f && std::fabs(p + 30.0f) > 0.6f) ++bad;
        }
      });
      const PrintStore::Region g{a * PrintStore::kColumnTicks, (a + 300) * PrintStore::kColumnTicks, 20, 20000, -0.5f, 1.0f};
      const double e = v.energy(source, {&g, 1});
      if (!(e >= 0.0 && e <= 300.0 * kCol * 384.0 * 0.12)) ++bad;
      ++looks;
    }
    writer.join();
    MESSAGE(looks << " looks, " << cells << " cells, " << s.bytes() / 1000 << " kB");
    CHECK(bad == 0);
    CHECK(cells > 0);
    if (tight) CHECK(s.bytes() < cfg.maxBytes + 100000);
  }
}

TEST_CASE("print store: shares of a region are the sources' true power shares") {
  pq::DenormalGuard dg;
  SourceKernel k(kSr);
  PrintStore s;
  PrintClock clock;
  clock.push(0, 4 * kSr, 0, ticksPerFrame(120.0), true);
  // Pads: three notes, 60 % of the power between 200 and 700 Hz; melody: one note there (40 %) and one above.
  Stereo pad(static_cast<size_t>(4 * kSr)), mel(pad.l.size());
  for (size_t i = 0; i < pad.l.size(); ++i) {
    const double t = static_cast<double>(i) / kSr;
    const double a = std::sqrt(0.6 / 3.0);
    pad.l[i] = static_cast<float>(0.1 * a * (std::sin(2 * kPi * 261.6 * t) + std::sin(2 * kPi * 329.6 * t) + std::sin(2 * kPi * 392.0 * t)));
    mel.r[i] = static_cast<float>(0.1 * (std::sqrt(0.4) * std::sin(2 * kPi * 415.3 * t) + std::sin(2 * kPi * 880.0 * t)));
  }
  Printer a(k), b(k);
  a.push(s, clock, 0, 1, pad.l.data(), pad.r.data(), static_cast<uint32_t>(pad.l.size()));
  b.push(s, clock, 1, 1, mel.l.data(), mel.r.data(), static_cast<uint32_t>(mel.l.size()));
  const double p = mean(s, 0, 20, 300, 200, 700), m = mean(s, 1, 20, 300, 200, 700);
  MESSAGE("pads " << 100.0 * p / (p + m) << " %");
  CHECK(p / (p + m) == doctest::Approx(0.6).epsilon(0.01));
  CHECK(mean(s, 1, 20, 300, 200, 700, -1.0f, 0.0f) == 0.0);  // it is on the right
}

TEST_CASE("print store: a picture") {
  pq::DenormalGuard dg;
  const Stereo x = testSong();
  SourceKernel k(kSr);
  PrintStore s;
  PrintClock clock;
  Printer p(k);
  const double rate = ticksPerFrame(120.0);
  for (size_t i = 0; i < x.l.size(); i += 128) {
    clock.push(static_cast<double>(i), 128, static_cast<double>(i) * rate, rate, true);
    p.push(s, clock, 0, 1, &x.l[i], &x.r[i], 128);
  }
  s.flush(0);
  struct Keep final : Spectrogram::Sink {
    std::vector<std::vector<float>> c;
    std::vector<double> at;
    void column(const float* rows, uint64_t, double centre) override {
      c.emplace_back(rows, rows + Spectrogram::kRows);
      at.push_back(centre);
    }
  } keep;
  SpectrogramConfig sc;
  sc.hop = 512;
  sc.fMin = 20.0f, sc.fMax = 20000.0f;
  Spectrogram g(sc);
  std::vector<float> mid(x.l.size());
  for (size_t i = 0; i < mid.size(); ++i) mid[i] = 0.5f * (x.l[i] + x.r[i]);
  g.push(mid.data(), static_cast<uint32_t>(mid.size()), keep);
  // Top: the print, level as brightness, pan as hue (left blue, middle white, right orange). Middle: the print's level.
  // Bottom: the Spectrogram module's analysis (mid) of the same sound. 750 columns × 2, 384 rows × 2.
  const uint32_t W = 740, H = 768, zoom = 2, gap = 8;
  std::vector<uint8_t> img(static_cast<size_t>(W * zoom) * (3 * H + 2 * gap) * 3, 90);
  auto put = [&](uint32_t px, uint32_t py, Rgb c) {
    for (uint32_t z = 0; z < zoom; ++z) {
      uint8_t* q = img.data() + (static_cast<size_t>(py) * W * zoom + px * zoom + z) * 3;
      q[0] = static_cast<uint8_t>(c.r), q[1] = static_cast<uint8_t>(c.g), q[2] = static_cast<uint8_t>(c.b);
    }
  };
  uint32_t printed = 0;
  s.view().blocks(0, 0, W, 0, [&](const PrintStore::Block& b) {
    REQUIRE(b.cells);
    for (uint32_t i = 0; i < b.columns && b.column + i < W; ++i, ++printed)
      for (uint32_t y = 0; y < H; ++y) {
        const size_t at = size_t{i} * PrintStore::kRows + (PrintStore::kRows - 1 - y / 2);
        const double level = b.levels[at] == 0 ? -200.0 : static_cast<double>(PrintStore::levelDb(b.levels[at]));
        const double v = std::clamp((level + 84.0) / 84.0, 0.0, 1.0) * 255.0, pan = static_cast<double>(PrintStore::panOf(b.pans[at]));
        const auto c = static_cast<uint32_t>(b.column + i);
        put(c, y, {v * std::min(1.0, 1.0 + pan), v * (1.0 - 0.45 * std::fabs(pan)), v * std::min(1.0, 1.0 - pan)});
        put(c, y + H + gap, heat(level));
      }
  });
  CHECK(printed == W);
  size_t j = 0;
  for (uint32_t c = 0; c < W; ++c) {
    while (j + 1 < keep.at.size() && keep.at[j] < (c + 0.5) * 500.0) ++j;
    for (uint32_t y = 0; y < H; ++y) {
      float m = 0.0f;  // the loudest of the rows under this pixel
      for (uint32_t q = y * 1024 / H; q < std::max(y * 1024 / H + 1, (y + 1) * 1024 / H); ++q) m = std::max(m, keep.c[j][q]);
      put(c, y + 2 * (H + gap), heat(db(static_cast<double>(m))));
    }
  }
  const std::string path = (std::filesystem::current_path() / "print_picture.png").string();
  CHECK(pq::test::writeTestPng(path, W * zoom, 3 * H + 2 * gap, img));
  MESSAGE(path);
}

TEST_CASE("PrintStore: a sum through another pan is the sum of what was printed at it, over all pans and a range of them") {
  std::mt19937 rng(34);
  std::uniform_real_distribution<float> any(0.0f, 1.0f);
  PrintStore s;
  // One sound of cells all over the place, and the same with both sides turned up and down.
  const float left = 0.3f, right = 1.4f, flat = 0.5f * (left + right), lean = (right - left) / (right + left);
  for (int64_t c = 0; c < 640; ++c) {
    SourceColumn is, was;
    is.silent = was.silent = false;
    for (uint32_t r = 0; r < PrintStore::kRows; ++r) {
      const float p = std::pow(10.0f, -6.0f * any(rng)), pan = 2.0f * any(rng) - 1.0f, l = 0.5f * p * (1.0f - pan), h = 0.5f * p * (1.0f + pan);
      was.power[r] = p, was.side[r] = p * pan;
      is.power[r] = left * l + right * h, is.side[r] = right * h - left * l;
    }
    s.write(0, static_cast<double>(c) * kCol, static_cast<double>(c + 1) * kCol, 1, was);
    s.write(1, static_cast<double>(c) * kCol, static_cast<double>(c + 1) * kCol, 1, is);
  }
  s.flush(0), s.flush(1);
  std::vector<float> weight(PrintStore::kRows, flat);
  const auto v = s.view();
  for (const auto& [c0, c1] : {std::pair{0, 640}, std::pair{3, 4}, std::pair{17, 300}})
    for (const auto& [p0, p1] : {std::pair{-1.0f, 1.0f}, std::pair{-1.0f, 0.1f}, std::pair{0.1f, 1.0f}, std::pair{-0.4f, 0.65f}}) {
      CAPTURE(c0);
      CAPTURE(p0);
      CAPTURE(p1);
      const PrintStore::Region g{c0 * PrintStore::kColumnTicks, c1 * PrintStore::kColumnTicks, 60.0f, 9000.0f, p0, p1};
      CHECK(std::fabs(db(v.energy(0, {&g, 1}, weight.data(), lean)) - db(v.energy(1, {&g, 1}))) < (c1 - c0 > 1 ? 0.1 : 0.4));
    }
  // All to one side: of the other nothing is left.
  const PrintStore::Region all{0, 640 * PrintStore::kColumnTicks}, half{0, 640 * PrintStore::kColumnTicks, 20.0f, 20000.0f, -1.0f, 0.99f};
  CHECK(v.energy(0, {&half, 1}, weight.data(), 1.0f) < 1e-6 * v.energy(0, {&all, 1}, weight.data(), 1.0f));
}
