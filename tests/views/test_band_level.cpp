// VS.11 (src/views/src/visualizer/band_level.h): the level a band's detector hears, read off a print, and the Threshold made of it.
//   the scale    a steady sine, centred, panned hard or in one channel: the detector's own number (dsp::bandHearsPower and the
//                peak of the louder channel), for a bell and both shelves, on and beside the band's frequency
//   acts         the instruments of the fixture's song: the detector itself (the audio engine's kernel) runs over the sound with
//                the Threshold that was made of its print. In every one it does something at the loud moments, and at most half
//                of its Gain at a typical one
//   hears        the detector over a drum kit against the band-pass alone, in double precision
//   threshold    the rule
//   what is heard   an edit since the print, the EQ's own static bands and the fader are reckoned with; silence is no level
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/band_level.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/commands.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/store.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/kernel.h"
#include "pq/dsp/source_analyzer.h"
#include "visualizer_fixture.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

constexpr double kBeat = static_cast<double>(kPpq), kRate = vtest::kRate;

struct Band {
  uint32_t type;
  double hz, q;
  LevelBand level() const { return {dsp::bandHears(type), hz, q, {}}; }
};

// Eight beats of `l`, `r` (functions of the second), printed as source 0.
template <class L, class R>
void print(dsp::PrintStore& store, L&& l, R&& r) {
  dsp::SourceKernel kernel(kRate);
  dsp::SourceAnalyzer x(kernel, 0.0);
  const auto n = static_cast<uint32_t>(4.0 * kRate);
  std::vector<float> a(n), b(n);
  for (uint32_t i = 0; i < n; ++i) a[i] = static_cast<float>(l(i / kRate)), b[i] = static_cast<float>(r(i / kRate));
  const double half = 0.5 * kernel.hopFrames();
  x.push(a.data(), b.data(), n, [&](const dsp::SourceColumn& c) {
    if (c.centre > 8192.0) store.write(0, (c.centre - half) * vtest::kTicksPerFrame, (c.centre + half) * vtest::kTicksPerFrame, 1, c);
  });
  store.flush(0);
}
auto sine(double hz, double db) {
  return [w = 2.0 * std::numbers::pi * hz, a = std::pow(10.0, db / 20.0)](double t) { return a * std::sin(w * t + 0.4); };
}

// What a band of `gainDb` does over a sound, dB, every 128 frames: the detector itself (the audio engine's kernel).
std::vector<double> does(const vtest::Sound& s, const Band& b, double gainDb, double thresholdDb, double ratio = doc::kBandRatio, double attack = doc::kBandAttackSeconds,
                         double release = doc::kBandReleaseSeconds) {
  dsp::StateInit init;
  init.sampleRate = kRate;
  init.lanes = 1;
  AlignedBuffer<float> state(dsp::stateBytes(dsp::Atom::BandDynamics, init) / sizeof(float));
  dsp::initState(dsp::Atom::BandDynamics, state.data(), init);
  constexpr uint32_t kSpl = 0x3FCu;
  const dsp::KernelFn fn = dsp::findKernel(dsp::Atom::BandDynamics, 1, kSpl);
  REQUIRE(fn != nullptr);
  const double v[8] = {b.hz, b.q, std::pow(10.0, gainDb / 20.0), thresholdDb, ratio, attack * kRate, release * kRate, static_cast<double>(b.type)};
  AlignedBuffer<float> held(64), l(128), r(128), out(128);
  for (size_t i = 0; i < 8; ++i) held[8 * i] = static_cast<float>(v[i]);
  std::vector<double> d;
  for (size_t at = 0; at + 128 <= s.l.size(); at += 128) {
    std::copy_n(s.l.data() + at, 128, l.data()), std::copy_n(s.r.data() + at, 128, r.data());
    const float* ins[10] = {l.data(), r.data()};
    for (size_t i = 0; i < 8; ++i) ins[2 + i] = held.data() + 8 * i;
    float* outs[1] = {out.data()};
    fn(dsp::KernelArgs{ins, outs, state.data(), nullptr, 128, 10, 1, kSpl});
    d.push_back(std::fabs(dsp::bandDynamicsGainDb(static_cast<double>(out[127]), gainDb)));
  }
  return d;
}
// Loudness as the detector itself has it: the level it follows is what a band does that has the whole range for it, at once.
Loudness heardIn(const vtest::Sound& s, const Band& b) {
  std::vector<double> d = does(s, b, -110.0, doc::kBandThresholdMinDb, 1e6, 0.0, 0.0);
  for (double& x : d) x += doc::kBandThresholdMinDb;
  const double most = *std::max_element(d.begin(), d.end());
  std::erase_if(d, [&](double x) { return x < most - kSounds; });
  std::sort(d.begin(), d.end());
  return {d[d.size() * 9 / 10], d[d.size() / 2]};
}
double share(const std::vector<double>& d, double of) {
  return static_cast<double>(std::count_if(d.begin(), d.end(), [&](double x) { return x >= of; })) / static_cast<double>(d.size());
}

// An EQ with one bell, as the document has it.
RowGainPtr bell(double hz, double q, double db) {
  doc::DocumentStore store;
  const auto t = doc::ops::createTrack(*store.current(), store.ids(), doc::TrackKind::Audio, {}, "A");
  REQUIRE(t.ok());
  REQUIRE(store.dispatch(t->command).ok());
  doc::ops::PaintBandEdit e;
  e.hz = hz, e.q = q, e.gainDb = db;
  const auto r = doc::ops::paintBands(*store.current(), store.ids(), t->tracks.at(0), std::span(&e, 1), "EQ");
  REQUIRE(r.ok());
  REQUIRE(store.dispatch(r->command).ok());
  return std::make_shared<const EqShape>(*doc::paintEq(*store.current(), t->tracks.at(0)), kRate);
}

}  // namespace

TEST_CASE("VS.11 band level: a steady sine reads what the band's detector hears of it") {
  const auto off = [](double) { return 0.0; };
  double worst = 0.0;
  for (const double hz : {100.0, 1000.0, 6000.0}) {
    dsp::PrintStore both, left, panned;
    print(both, sine(hz, -12.0), sine(hz, -12.0));
    print(left, sine(hz, -12.0), off);
    print(panned, sine(hz, -30.0), sine(hz, -12.0));
    for (const uint32_t mode : {4u, 5u, 6u})
      for (const double beside : {0.7, 1.0, 1.5}) {
        LevelBand b{dsp::bandHears(mode), hz * beside, 1.0, {}};
        const double want = -12.0 + 10.0 * std::log10(dsp::bandHearsPower(b.hears, hz, b.hz, b.q, kRate));
        for (dsp::PrintStore* s : {&both, &left, &panned}) {
          CAPTURE(hz);
          CAPTURE(mode);
          CAPTURE(beside);
          const std::optional<Loudness> is = loudUnder(*s, std::array{LevelSource{}}, b, 0.0, 1e15, kRate);
          REQUIRE(is.has_value());
          worst = std::max({worst, std::fabs(is->loud - want), std::fabs(is->typical - want)});
        }
      }
  }
  MESSAGE("largest distance " << worst << " dB");
  CHECK(worst < 0.7);
}

const std::vector<std::pair<const char*, Band>> kOnes{{"Kick", {4, 55.0, 1.4}},     {"Snare", {4, 190.0, 2.0}},   {"Hats", {6, 7000.0, 0.7}},   {"Bass", {5, 120.0, 0.7}},
                                                      {"Pad", {4, 400.0, 1.0}},     {"Keys", {4, 1000.0, 1.0}},   {"Lead", {4, 1300.0, 2.9}},   {"Vocal", {4, 2500.0, 1.4}},
                                                      {"Vocal", {4, 300.0, 1.0}},   {"Double", {4, 700.0, 1.0}},  {"Texture", {4, 2000.0, 1.0}}, {"Reverb", {4, 600.0, 1.0}},
                                                      {"Drums", {4, 3000.0, 0.5}},  {"Drums", {4, 100.0, 1.0}}};

TEST_CASE("VS.11 band level: with the threshold made of its print a band acts on the loud moments of every instrument, not all the time") {
  for (const auto& [name, band] : kOnes) {
    CAPTURE(name);
    CAPTURE(band.hz);
    dsp::PrintStore store;
    vtest::print(store, 0, 1, name, 0.0, 32.0);
    const std::optional<Loudness> l = loudUnder(store, std::array{LevelSource{}}, band.level(), 0.0, 1e15, kRate);
    REQUIRE(l.has_value());
    const vtest::Sound sound = vtest::instrument(name);
    const double off = l->loud - heardIn(sound, band).loud;
    CHECK(off > -6.0);
    CHECK(off < 3.0);
    for (const double gain : {-6.0, -12.0, 6.0}) {
      CAPTURE(gain);
      const double t = thresholdFor(*l, gain, doc::kBandRatio), all = std::fabs(gain);
      std::vector<double> d = does(sound, band, gain, t);
      const double some = share(d, 1.0);
      std::sort(d.begin(), d.end());
      const double typical = d[d.size() / 2], loud = d[d.size() * 9 / 10];
      if (gain < 0.0)
        MESSAGE(std::string(name) << " " << band.hz << " Hz, " << gain << " dB: threshold " << t << " dB (the print reads " << off << " dB more than the band hears): " << typical << " dB half of the time, "
                                  << loud << " dB a tenth, " << d.back() << " dB at most; over 1 dB " << 100.0 * some << " % of the time");
      CHECK(loud >= 1.2);
      CHECK(some >= 0.1);
      CHECK(some <= 0.92);
      CHECK(typical <= 0.5 * all);
    }
  }
}

TEST_CASE("VS.11 band level: the detector hears of a drum kit what its band-pass lets through") {
  // The band alone, in double precision: the peak over the last wave, of the louder channel.
  const vtest::Sound s = vtest::instrument("Drums");
  for (const Band& b : {Band{4, 3000.0, 1.0}, Band{4, 3000.0, 4.0}, Band{4, 400.0, 1.0}, Band{4, 100.0, 1.0}}) {
    CAPTURE(b.hz);
    CAPTURE(b.q);
    const double g = std::tan(std::numbers::pi * b.hz / kRate), k = 1.0 / b.q, a = 1.0 / (1.0 + g * (g + k));
    const auto wave = static_cast<size_t>(kRate / b.hz) + 1;
    std::vector<double> peaks(s.l.size(), 0.0);
    for (const std::vector<float>* x : {&s.l, &s.r}) {
      double z1 = 0.0, z2 = 0.0;
      for (size_t i = 0; i < x->size(); ++i) {
        const double hp = (static_cast<double>((*x)[i]) - (g + k) * z1 - z2) * a, bp = g * hp + z1, lp = g * bp + z2;
        z1 = g * hp + bp, z2 = g * bp + lp;
        peaks[i] = std::max(peaks[i], std::fabs(k * bp));
      }
    }
    std::vector<double> d = does(s, b, -110.0, doc::kBandThresholdMinDb, 1e6, 0.0, 0.0), off;
    for (size_t i = wave / 128 + 1; i < d.size(); ++i) {
      const size_t end = 128 * i + 128;
      const double is = 20.0 * std::log10(*std::max_element(peaks.begin() + static_cast<std::ptrdiff_t>(end - wave), peaks.begin() + static_cast<std::ptrdiff_t>(end)) + 1e-12);
      if (is > -70.0) off.push_back(d[i] + doc::kBandThresholdMinDb - is);
    }
    std::sort(off.begin(), off.end());
    MESSAGE(b.hz << " Hz, Q " << b.q << ": the detector is " << off[off.size() / 20] << " ... " << off[off.size() / 2] << " ... " << off[off.size() * 19 / 20] << " dB over the band's own peak (5, 50, 95 %)");
    CHECK(std::fabs(off[off.size() / 2]) < 1.5);
    CHECK(off[off.size() / 20] > -3.0);
  }
}

TEST_CASE("VS.11 band level: what comes into the EQ, as it is now") {
  dsp::PrintStore store;
  print(store, sine(1000.0, -20.0), sine(1000.0, -20.0));
  const LevelBand at{dsp::BandHears::Bell, 1000.0, 1.0, {}};
  const auto read = [&](LevelSource s, const RowGainPtr& own = nullptr, double db = 0.0) {
    const std::optional<Loudness> l = loudUnder(store, std::array{s}, at, 0.0, 1e15, kRate, own, db);
    return l ? std::optional<double>(l->loud) : std::nullopt;
  };
  const double as = *read({});
  CHECK(*read({}, nullptr, -6.0) == doctest::Approx(as + 6.0));  // (a fader at −6 dB: before it, it is 6 dB louder)
  // Printed without an EQ; one band was drawn since, and it is this EQ's: what comes into it is what it was.
  const RowGainPtr cut = bell(1000.0, 1.0, -12.0);
  const auto none = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}}), with = std::make_shared<const PrintedGains>(PrintedGains{{1, cut}});
  CHECK(*read({0, cut, none}) == doctest::Approx(as - 12.0).epsilon(0.01));
  CHECK(*read({0, cut, none}, cut) == doctest::Approx(as).epsilon(0.01));
  CHECK(*read({0, cut, with}) == doctest::Approx(as));  // (heard through it)
  CHECK(*read({0, cut, with}, cut) == doctest::Approx(as + 12.0).epsilon(0.01));
  // Nothing printed, silence printed.
  store.clear(0);
  CHECK_FALSE(read({}).has_value());
  vtest::print(store, 0, 1, "Pad", 0.0, 8.0, false);
  CHECK_FALSE(read({}).has_value());
  // A stretch of the song, and a band that moves: at each moment where it is.
  print(store, [](double t) { return t < 2.0 ? sine(300.0, -20.0)(t) : sine(3000.0, -10.0)(t); }, [](double t) { return t < 2.0 ? sine(300.0, -20.0)(t) : sine(3000.0, -10.0)(t); });
  LevelBand low{dsp::BandHears::Bell, 300.0, 3.0, {}};
  const auto between = [&](double a, double b) { return loudUnder(store, std::array{LevelSource{}}, low, a * kBeat, b * kBeat, kRate)->loud; };
  CHECK(between(0.5, 3.5) == doctest::Approx(-20.0).epsilon(0.04));
  CHECK(between(4.5, 7.5) < -30.0);
  low.at = [](double tick) { return std::pair{tick < 4.0 * kBeat ? 300.0 : 3000.0, 3.0}; };
  CHECK(between(4.5, 7.5) == doctest::Approx(-10.0).epsilon(0.08));
}

TEST_CASE("VS.11 band level: the threshold: half the Gain at the loud moments, nothing at a typical one, something where all is as loud") {
  CHECK(thresholdFor({-10.0, -30.0}, -12.0, 4.0) == doctest::Approx(-18.0));
  CHECK(thresholdFor({-10.0, -30.0}, 6.0, 4.0) == doctest::Approx(-14.0));
  CHECK(thresholdFor({-10.0, -15.0}, -12.0, 4.0) == doctest::Approx(-15.0));  // (typical)
  CHECK(thresholdFor({-10.0, -10.0}, -12.0, 4.0) == doctest::Approx(-10.0 - kActs));
  CHECK(thresholdFor({-10.0, -10.0}, -1.5, 4.0) == doctest::Approx(-11.0));  // (half of it is less)
  CHECK(thresholdFor({-10.0, -30.0}, 0.0, 4.0) == -10.0);
  CHECK(thresholdFor({-79.0, -90.0}, -24.0, 4.0) == doc::kBandThresholdMinDb);
  CHECK(thresholdFor({3.0, 3.0}, -1.0, 4.0) == 0.0);
}

TEST_CASE("VS.11 band level: the loud moments are found however long the song is, on the beat too") {
  double least = 1e9, most = -1e9;
  for (const double beats : {64.0, 250.0, 256.0, 500.0, 512.0, 1024.0}) {  // (256 moments: at 256 and 512 even steps would always be between two beats)
    dsp::PrintStore store;
    vtest::print(store, 0, 1, "Kick", 0.0, beats);
    const std::optional<Loudness> l = loudUnder(store, std::array{LevelSource{}}, {dsp::BandHears::Bell, 60.0, 1.0, {}}, 0.0, 1e15, kRate);
    REQUIRE(l.has_value());
    MESSAGE(beats << " beats of kick: loud " << l->loud << " dB");
    least = std::min(least, l->loud), most = std::max(most, l->loud);
  }
  CHECK(most - least < 2.0);
}

TEST_CASE("VS.11 band level perf: a line over 16 tracks" * doctest::test_suite("perf")) {
  dsp::PrintStore store;
  std::vector<LevelSource> all;
  for (uint32_t i = 0; i < 16; ++i) vtest::print(store, i, 1, i % 2 != 0 ? "Pad" : "Vocal", 0.0, 400.0), all.push_back({i, nullptr, nullptr});
  double best = 1e9;
  for (int k = 0; k < 9; ++k) {
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(loudUnder(store, all, {dsp::BandHears::Bell, 500.0 + k, 1.0, {}}, 0.0, 1e15, kRate).has_value());
    best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  MESSAGE("16 sources, 100 bars: " << best << " ms");
}
