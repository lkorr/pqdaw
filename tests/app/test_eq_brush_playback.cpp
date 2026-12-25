// VS.5: strokes as the engine plays them, against the lanes they were written as: a tone through a track's EQ, its level followed
// every half millisecond. (The engine is on a lane that moves one call of 64 frames after it, 1.3 ms, and takes 20 ms to a
// jump: kernels_ramp.cpp, VS.47. That is every automation's, not the brush's.)
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "../ui/thread_cpu.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_eq_path.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kSr = 48000.0, kBeatFrames = 24000.0;  // 120 BPM
constexpr double kLag = 64.0;  // VS.47: a lane's value is reached when the next one comes, a call later (until then 20 ms: every value began a new ramp of that length)
constexpr uint32_t kBlock = 256;
constexpr size_t kHop = 24;

struct Strokes {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  TrackId track;
  Strokes() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const auto made = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "In");
    REQUIRE(made.ok());
    dispatch(made->command);
    track = made->tracks.at(0);
    dispatch(SetTrackAudioInput{track, AudioInput{0, 1}});
    dispatch(SetTrackMonitor{track, MonitorMode::In});
    playback_fixture::wireSeries(store);
  }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  void paint(const EqBrush& b, const std::vector<std::pair<double, double>>& way) {  // beats, Hz
    BrushMask m(b);
    for (const auto& [beat, hz] : way) m.moveTo(beat * static_cast<double>(kPpq), hz);
    const auto r = ops::paintStroke(*store.current(), store.ids(), track, fitBrush(m));
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    dispatch(r->command);
  }
  PaintEq eq() const { return paintEq(*store.current(), track).value(); }
  // What its lanes say, dB.
  static double should(const PaintEq& eq, double beat, double hz) {
    double db = 0.0;
    for (const PaintBand& b : eq.bands) {
      const double tick = beat * static_cast<double>(kPpq);
      dsp::SvfParams p;
      p.mode = dsp::SvfMode::Bell;
      p.cutoffHz = b.frequency.at(tick), p.q = b.q.at(tick), p.gainDb = b.gain.at(tick);
      db += 20.0 * std::log10(std::abs(dsp::svfResponse(p, 2.0 * std::numbers::pi * hz / kSr)));
    }
    return db;
  }
  // A tone's level from beat 0 on, dB against what it is in the first beat, every kHop frames. `first`, `second`: how loud it goes into the
  // two input channels; `at`: the side that is listened to. `click`: what is at `away` Hz at the same moments, dB against the tone.
  std::vector<double> level(double hz, double beats, double first = 1.0, double second = 1.0, int at = 0, double away = 0.0, std::vector<double>* click = nullptr) const {
    const auto tone = [&](int64_t t) { return 0.25 * std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(t)); };
    const std::vector<float> out = heard(tone, beats, first, second, at);
    std::vector<double> db = levels(out, hz);
    const double still = db[static_cast<size_t>(0.5 * kBeatFrames) / kHop];
    for (double& x : db) x -= still;
    if (click != nullptr) {
      *click = levels(out, away, hz);
      for (double& x : *click) x -= still;
    }
    return db;
  }
  // What comes out from beat 0 on while `sound` (its value in a frame of the device's time) goes in.
  std::vector<float> heard(const std::function<double(int64_t)>& sound, double beats, double first = 1.0, double second = 1.0, int at = 0, bool jit = false, uint64_t* noNumber = nullptr) const {
    app::LinkConfig c;
    c.compileThread = false, c.jit = jit, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    const std::unique_ptr<app::ProjectLink> link = std::move(made.value());
    link->flush();
    if (jit) REQUIRE(link->waitForJit(120.0));
    std::vector<float> in(kBlock), other(kBlock), l(kBlock), r(kBlock), out;
    int64_t time = 0;
    const auto run = [&](int blocks, bool keep) {
      for (int k = 0; k < blocks; ++k, time += kBlock) {
        for (uint32_t f = 0; f < kBlock; ++f) {
          const double x = sound(time + f);
          in[f] = static_cast<float>(first * x), other[f] = static_cast<float>(second * x);
        }
        const float* ins[2] = {in.data(), other.data()};
        float* outs[2] = {l.data(), r.data()};
        {
          RtScope rt;
          DenormalGuard dg;
          link->engine().process(engine::AudioBlock{ins, 2, outs, 2, kBlock, time});
        }
        if (keep) out.insert(out.end(), at == 0 ? l.begin() : r.begin(), at == 0 ? l.end() : r.end());
      }
    };
    if (loop.enabled) link->setLoop(loop);
    run(100, false);
    link->play(start);
    run(static_cast<int>(beats * kBeatFrames / kBlock) + 2, true);
    if (noNumber != nullptr) *noNumber = link->engine().nonFiniteBlocks();
    return out;
  }
  // A tone's level in a recording, dB, every kHop frames; `as`: with the window of a tone at that many Hz.
  std::vector<double> levels(const std::vector<float>& out, double hz, double as = 0.0) const {
    const size_t win = static_cast<size_t>(std::max(96.0, 2.0 * kSr / (as > 0.0 ? as : hz)));
    std::vector<double> db;
    for (size_t f = 0; f + win <= out.size(); f += kHop) {
      std::complex<double> sum = 0.0;
      double weight = 0.0;
      for (size_t k = 0; k < win; ++k) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * (static_cast<double>(k) + 0.5) / static_cast<double>(win));
        sum += w * static_cast<double>(out[f + k]) * std::polar(1.0, -2.0 * std::numbers::pi * hz / kSr * static_cast<double>(f + k));
        weight += w;
      }
      db.push_back(20.0 * std::log10(2.0 * std::abs(sum) / weight + 1e-12));
    }
    middle_ = 0.5 * static_cast<double>(win);
    return db;
  }
  double beatOf(size_t i) const { return (static_cast<double>(i * kHop) + middle_ - kLag) / kBeatFrames; }
  mutable double middle_ = 0.0;
  Ticks start = 0;            // heard() plays from here on
  views::TransportLoop loop;  // … round this
};

}  // namespace

TEST_CASE("VS.5 playback: a soft dab and a diagonal are heard as their lanes say, without a step") {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  s.paint(EqBrush{beat, 1.0, 1.0, -12.0}, {{3.0, 1000.0}});
  s.paint(EqBrush{beat, 0.8, 1.0, -6.0}, {{6.0, 300.0}, {7.0, 600.0}, {8.0, 1200.0}, {9.0, 2400.0}});
  const PaintEq eq = s.eq();
  for (const double hz : {300.0, 1000.0, 2000.0}) {
    CAPTURE(hz);
    const std::vector<double> is = s.level(hz, 11.0);
    double worst = 0.0, step = 0.0, deepest = 0.0;
    for (size_t i = 0; i < is.size(); ++i) {
      if (s.beatOf(i) < 1.0) continue;
      worst = std::max(worst, std::fabs(is[i] - Strokes::should(eq, s.beatOf(i), hz)));
      step = std::max(step, std::fabs(is[i] - is[i - 1]));
      deepest = std::min(deepest, is[i]);
    }
    MESSAGE(hz << " Hz: " << deepest << " dB at the deepest, at most " << worst << " dB off, " << step << " dB in half a millisecond");
    CHECK(worst < 0.5);
    CHECK(step < 0.1);
  }
}

// VS.49: boosts have no end; who wants one puts a limiter behind them, and goes on painting.
TEST_CASE("VS.49 playback: painted, a Limiter added, painted again: one EQ in front of the Limiter, and what is heard ends at its ceiling") {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  const EqBrush loud{0.5 * beat, 0.3, 1.0, 24.0};
  const std::vector<std::pair<double, double>> way{{3.0, 1000.0}, {6.0, 1000.0}};
  s.paint(loud, way);
  const DeviceId eq = s.eq().id, limiter = test_blocks::addModule(s.store, s.track, "limiter");
  for (int more = 0; more < 4; ++more) s.paint(loud, way);
  CHECK(s.eq().id == eq);
  CHECK(paintEqs(*s.store.current(), s.track).size() == 1);
  const Track* t = findTrackPtr(*s.store.current(), s.track);
  const MainPath path = mainPath(*s.store.current(), *t);
  REQUIRE(path.complete);
  REQUIRE(path.blocks.size() >= 2);
  CHECK(path.blocks.back()->id == limiter);
  CHECK(path.blocks[path.blocks.size() - 2]->id == eq);
  const auto tone = [](int64_t f) { return 0.05 * std::sin(2.0 * std::numbers::pi * 1000.0 / kSr * static_cast<double>(f)); };
  const auto peak = [](const std::vector<float>& x, double from, double to) {
    float most = 0.0f;
    for (size_t i = static_cast<size_t>(from * kBeatFrames); i < std::min(x.size(), static_cast<size_t>(to * kBeatFrames)); ++i) most = std::max(most, std::fabs(x[i]));
    return 20.0 * std::log10(static_cast<double>(most) + 1e-12);
  };
  uint64_t noNumber = 0;
  const std::vector<float> with = s.heard(tone, 9.0, 1.0, 1.0, 0, false, &noNumber);
  constexpr double kCeiling = -0.3;  // (as it comes)
  CHECK(noNumber == 0);
  CHECK(peak(with, 0.0, 9.0) <= kCeiling + 0.05);
  CHECK(peak(with, 4.0, 5.5) > kCeiling - 1.0);
  CHECK(peak(with, 1.0, 2.0) == doctest::Approx(-26.0).epsilon(0.01));
  // Without it: all that was painted, +120 dB.
  s.dispatch(SetDeviceActive{limiter, false});
  const std::vector<float> alone = s.heard(tone, 9.0, 1.0, 1.0, 0, false, &noNumber);
  CHECK(noNumber == 0);
  CHECK(peak(alone, 4.0, 5.5) == doctest::Approx(94.0).epsilon(0.02));
  CHECK(peak(alone, 8.0, 9.0) == doctest::Approx(-26.0).epsilon(0.02));
}

TEST_CASE("VS.49 playback: strokes as thin as they get, on top of each other and wildly up and down: always a number, and silent again after them") {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  // 24 dB each, a hundredth of an octave wide, over eight octaves in a tenth of a beat and back.
  for (int k = 0; k < 8; ++k) {
    std::vector<std::pair<double, double>> way;
    for (int i = 0; i < 9; ++i) way.push_back({3.0 + 0.1 * i, i % 2 == 0 ? 60.0 : 15000.0});
    s.paint(EqBrush{0.05 * beat, 0.01, 0.3, 24.0}, way);
  }
  std::mt19937 rng(7);
  std::vector<float> noise(4096);
  for (float& x : noise) x = 0.1f * (static_cast<float>(rng()) / 2147483648.0f - 1.0f);
  uint64_t noNumber = 0;
  // (Noise goes in until the strokes are over.)
  const std::vector<float> out = s.heard([&](int64_t f) { return f < 100 * int64_t{kBlock} + static_cast<int64_t>(4.5 * kBeatFrames) ? static_cast<double>(noise[static_cast<size_t>(f) & 4095u]) : 0.0; }, 8.0, 1.0, 1.0, 0, false, &noNumber);
  // (Eight times 24 dB in a stroke, eight strokes: hundreds of dB, and all of them are wanted. What rings in one of the bands is still there when the
  // next one comes by, so it is louder than the lanes say for any one moment, 473 dB and not 391; but not than all the bands together can be.)
  double q = 0.0, most = 0.0, left = 0.0, loudest = 0.0;
  const PaintEq eq = s.eq();
  for (double at = 2.9; at < 4.0; at += 0.01)
    for (const PaintBand& b : eq.bands) q = std::max(q, b.q.at(at * beat)), loudest = std::max(loudest, Strokes::should(eq, at, b.frequency.at(at * beat)));
  for (const float x : out) most = std::max(most, std::fabs(static_cast<double>(x)));
  for (size_t i = static_cast<size_t>(6.0 * kBeatFrames); i < out.size(); ++i) left = std::max(left, std::fabs(static_cast<double>(out[i])));
  MESSAGE(eq.bands.size() << " bands, Q up to " << q << ": at most " << 20.0 * std::log10(most) << " dBFS (the lanes: " << loudest << " dB), " << 20.0 * std::log10(left + 1e-30) << " dBFS a beat and a half after them");
  CHECK(noNumber == 0);
  CHECK(20.0 * std::log10(most) > loudest - 20.0);
  CHECK(20.0 * std::log10(most) < 24.0 * static_cast<double>(eq.bands.size()));
  CHECK(left < 1e-4);
}

TEST_CASE("VS.49 playback: an EQ with all its 128 bands painted plays; a hundred of them at one place, louder than a float can be, and the sound is back after them") {
  // (A band's controls take six of a track's constants. There was room for 768, and the whole project was silent with more.)
  const auto beat = static_cast<double>(kPpq);
  {
    Strokes s;
    for (int i = 0; i < 128; ++i) {
      const double hz = 1000.0 * std::exp2(8.4 * (i - 70) / 127.0);
      s.paint(EqBrush{0.5 * beat, 0.03, 0.3, i % 2 == 0 ? -12.0 : 12.0}, {{3.0, hz}, {6.0, hz}});
    }
    REQUIRE(s.eq().bands.size() == 128);
    const std::vector<double> is = s.level(1000.0, 8.0);
    const PaintEq eq = s.eq();
    CHECK(is[static_cast<size_t>(4.5 * kBeatFrames) / kHop] < -8.0);
    for (const double at : {1.5, 4.0, 4.5, 5.0, 7.5}) CHECK(is[static_cast<size_t>(at * kBeatFrames) / kHop] == doctest::Approx(Strokes::should(eq, at, 1000.0)).epsilon(0.01).scale(10.0));
  }
  Strokes s;
  for (int i = 0; i < 40 && (i == 0 || s.eq().bands.size() < 100); ++i) s.paint(EqBrush{0.5 * beat, 0.5, 0.3, 24.0}, {{2.0, 1000.0}, {6.0, 1000.0}, {2.0, 1000.0}, {6.0, 1000.0}, {2.0, 1000.0}});
  REQUIRE(s.eq().bands.size() >= 100);
  CHECK(Strokes::should(s.eq(), 4.0, 1000.0) > 2000.0);  // (a float ends at 770)
  const std::vector<float> out = s.heard([](int64_t f) { return 0.25 * std::sin(2.0 * std::numbers::pi * 1000.0 / kSr * static_cast<double>(f)); }, 9.0);
  CHECK(std::all_of(out.begin(), out.end(), [](float x) { return std::isfinite(x); }));
  const std::vector<double> db = s.levels(out, 1000.0);
  CHECK(db[static_cast<size_t>(8.5 * kBeatFrames) / kHop] == doctest::Approx(db[static_cast<size_t>(1.0 * kBeatFrames) / kHop]).epsilon(0.01));
}

TEST_CASE("VS.5 playback: from one hard stroke to the next the bell is not heard on its way") {
  const auto beat = static_cast<double>(kPpq);
  for (const double gap : {0.001, 0.04, 0.12, 0.13, 0.5}) {
    CAPTURE(gap);
    Strokes s;
    const EqBrush hard{0.5 * beat, 0.5, 0.0, 24.0};
    s.paint(hard, {{3.0, 100.0}});
    s.paint(hard, {{4.0 + gap, 8000.0}});
    const std::vector<double> is = s.level(900.0, 6.0);  // between the two
    double most = 0.0;
    for (size_t i = 0; i < is.size(); ++i)
      if (s.beatOf(i) > 1.0) most = std::max(most, std::fabs(is[i]));
    CHECK(most < 0.6);
  }
}

TEST_CASE("VS.42 playback: a drawn filter is heard along its line; before and after it nothing is, and it comes and goes without a click") {
  // `away`: a frequency far from the tone, where a click would be.
  struct Drawn {
    uint32_t type;
    std::vector<EqPath::Point> line;  // beats, Hz
    double tone, away;
  };
  const Drawn drawn[] = {
      {0, {{3.0, 8000.0}, {7.0, 500.0}}, 1000.0, 9000.0},  // a Low Pass that closes
      {0, {{3.0, 8000.0}, {7.0, 500.0}}, 15000.0, 4000.0},  // … and what it is the first to take
      {1, {{3.0, 60.0}, {7.0, 1500.0}}, 300.0, 6000.0},    // a High Pass that thins it out
      {1, {{3.0, 1500.0}, {7.0, 1500.0}}, 300.0, 6000.0},  // … and one that is far up at once
      {1, {{3.0, 60.0}, {7.0, 1500.0}}, 50.0, 1000.0},     // … a bass that comes back all at once where it opens
      {2, {{3.0, 300.0}, {7.0, 3000.0}}, 1000.0, 9000.0},
      {6, {{3.0, 6000.0}, {7.0, 500.0}}, 1000.0, 9000.0},
  };
  for (const Drawn& x : drawn) {
    CAPTURE(x.type);
    Strokes s;
    EqPath path;
    path.type = x.type, path.stages = 2, path.gainDb = -12.0, path.width = 2.0;
    path.pieces.emplace_back();
    for (const EqPath::Point& at : x.line) path.pieces[0].push_back({at.tick * static_cast<double>(kPpq), at.hz});
    const auto r = ops::paintPath(*s.store.current(), s.store.ids(), s.track, path);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    s.dispatch(r->command);
    const PaintEq eq = s.eq();
    const std::vector<PaintedStroke> strokes = paintedStrokes(eq);
    REQUIRE(strokes.size() == 1);
    std::vector<double> click;
    const std::vector<double> is = s.level(x.tone, 9.0, 1.0, 1.0, 0, x.away, &click);
    double worst = 0.0, where = 0.0, outside = 0.0, loudest = -200.0;
    const double wide = s.middle_ / kBeatFrames;  // (half of what one place is measured from: 20 ms of a tone at 50 Hz)
    for (size_t i = 0; i < is.size(); ++i) {
      const double beat = s.beatOf(i);
      if (beat < 1.0) continue;
      loudest = std::max(loudest, click[i]);
      if (beat + wide < 2.87 || beat - wide > 7.15) outside = std::max(outside, std::fabs(is[i]));
      // (Down to 30 dB; beyond that the window says more than the filter. From 3.05 on: it is there when the line begins,
      // also from 20 kHz down.)
      if (const double should = strokeDb(eq, strokes[0], beat * static_cast<double>(kPpq), x.tone); beat - wide > 3.05 && beat + wide < 6.95 && should > -30.0)
        if (const double off = std::fabs(is[i] - should); off > worst) worst = off, where = beat;
    }
    MESSAGE("type " << x.type << ": at most " << worst << " dB off its line (at beat " << where << "), " << outside << " dB outside it; at " << x.away << " Hz never more than " << loudest << " dB of the tone");
    CHECK(worst < 1.0);
    CHECK(outside < 0.1);
    CHECK(loudest < -60.0);
  }
}

TEST_CASE("VS.42 playback: a drawn Low Pass is on its line when that begins: played into, from the middle, at the start of a loop") {
  // A line that goes on moving, at 4 kHz: how long after the song is on it does the sound stay within 3 dB of what the line says?
  const auto beats = [](double b) { return static_cast<Ticks>(b * static_cast<double>(kPpq)); };
  struct Way {
    const char* name;
    double start;             // the song is played from here
    views::TransportLoop loop;
    double heard, line;       // beats after that: it comes onto the line, and where on the line that is
  };
  const Way ways[] = {
      {"into it", 2.0, {}, 1.0, 3.0},
      {"from its middle", 5.0, {}, 0.0, 5.0},
      {"a loop that begins with it, open before", 8.0, {beats(3.0), beats(9.0), true}, 1.0, 3.0},
      {"a loop that is all line", 6.0, {beats(3.0), beats(7.0), true}, 1.0, 3.0},
  };
  for (const Way& w : ways) {
    Strokes s;
    EqPath path;
    path.type = 0, path.stages = 2;
    path.pieces = {{{3.0 * static_cast<double>(kPpq), 600.0}, {7.0 * static_cast<double>(kPpq), 1200.0}}};
    const auto r = ops::paintPath(*s.store.current(), s.store.ids(), s.track, path);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    s.dispatch(r->command);
    const PaintEq eq = s.eq();
    const std::vector<PaintedStroke> strokes = paintedStrokes(eq);
    REQUIRE(strokes.size() == 1);
    s.start = beats(w.start), s.loop = w.loop;
    constexpr double kHz = 4000.0;
    const std::vector<double> is = s.levels(s.heard([](int64_t t) { return 0.25 * std::sin(2.0 * std::numbers::pi * kHz / kSr * static_cast<double>(t)); }, w.heard + 1.5), kHz);
    const double full = 20.0 * std::log10(0.25);
    double late = 0.0;
    for (size_t i = 0; i < is.size(); ++i) {
      const double on = (static_cast<double>(i * kHop) + s.middle_) / kBeatFrames - w.heard;  // beats on the line
      if (on < 0.0 || on > 1.0) continue;
      const double should = strokeDb(eq, strokes[0], (w.line + std::max(0.0, on - kLag / kBeatFrames)) * static_cast<double>(kPpq), kHz);
      if (std::fabs(is[i] - full - should) > 3.0) late = on * kBeatFrames / kSr * 1000.0;
    }
    MESSAGE(std::string(w.name) << ": " << late << " ms until it is there");
    // After a jump the cutoff comes from where it was, by the param's ramp of 20 ms, and is on the line then though that moves on (VS.47; it took
    // 46 to 113 ms before). The engine's, for all that is automated; no lane can come before a jump.
    CHECK(late < (w.start == 2.0 ? 5.0 : 25.0));
  }
}

TEST_CASE("VS.42 playback: outside its line a drawn filter leaves the track as it is, up to 20 kHz") {
  // Against the same track without an EQ, not against its own first beat: a filter that colours while it is open does so there too. Eight tones at
  // once, all of them whole periods in what is measured (a quarter of a second).
  constexpr double kTones[] = {20.0, 100.0, 1000.0, 5000.0, 10000.0, 15000.0, 18000.0, 20000.0};
  constexpr double kAmp = 0.05;
  constexpr size_t kLong = 12000;
  const auto sound = [&](int64_t t) {
    double sum = 0.0;
    for (const double hz : kTones) sum += std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(t));
    return kAmp * sum;
  };
  const auto toneAt = [](const std::vector<float>& x, double beat, double hz) {
    std::complex<double> sum = 0.0;
    for (size_t k = 0, f = static_cast<size_t>(beat * kBeatFrames); k < kLong; ++k) sum += static_cast<double>(x[f + k]) * std::polar(1.0, -2.0 * std::numbers::pi * hz / kSr * static_cast<double>(k));
    return std::abs(sum) / static_cast<double>(kLong) * (hz > 0.0 ? 2.0 : 1.0);
  };
  const std::vector<float> plain = Strokes().heard(sound, 8.0);
  for (const uint32_t type : {0u, 1u, 2u})
    for (const uint32_t stages : {1u, 4u}) {
      CAPTURE(type);
      CAPTURE(stages);
      Strokes s;
      EqPath path;
      path.type = type, path.stages = stages, path.width = 2.0;
      path.pieces = {{{3.0 * static_cast<double>(kPpq), 200.0}, {5.0 * static_cast<double>(kPpq), 2000.0}}};
      const auto r = ops::paintPath(*s.store.current(), s.store.ids(), s.track, path);
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
      s.dispatch(r->command);
      const std::vector<float> is = s.heard(sound, 8.0, 1.0, 1.0, 0, stages == 4);
      // (It does something along its line.)
      CHECK(20.0 * std::log10(toneAt(is, 3.5, type == 1 ? 20.0 : 15000.0) / kAmp) < -20.0);
      double worst = 0.0, offset = 0.0;
      for (const double beat : {1.0, 2.4, 5.2, 6.5}) {  // (it begins a twelfth before the line and ends one after it, 30 ms later: 2.92 … 5.14)
        for (const double hz : kTones) worst = std::max(worst, std::fabs(20.0 * std::log10(toneAt(is, beat, hz) / toneAt(plain, beat, hz))));
        offset = std::max(offset, toneAt(is, beat, 0.0));
      }
      MESSAGE("type " << type << ", " << stages << " stages: at most " << worst << " dB from the track without it, an offset of " << 20.0 * std::log10(offset / kAmp + 1e-9) << " dB");
      CHECK(worst < 0.05);
      CHECK(offset < 1e-3 * kAmp);  // (a High Pass that stops at 0 Hz with what it held would leave one)
    }
}

TEST_CASE("VS.20 playback: a scribble is heard no louder than it was painted") {
  // To and fro over a picture of 1200 x 600 px and 32 beats, +13 dB: the bells overlap, and what they play adds up. (Its passes add too, up to
  // 24 dB, VS.16: what counts is the most that was painted at that moment, at any height.)
  struct Heard {
    double most = 0.0, least = 0.0, beyond = -100.0, over = 0.0;  // dB, dB, dB over what was painted then, ms at more than 3 dB over it
  };
  const auto scribble = [](uint32_t seed, double smallest, double largest, int steps, double hz, double beats) {
    std::mt19937 rng(seed);
    const auto any = [&](double a, double b) { return a + (b - a) * static_cast<double>(rng()) / 4294967296.0; };
    const double size = any(smallest, largest), beatsPerPx = 32.0 / 1200.0, pxPerOctave = 600.0 / 9.97;
    std::vector<std::pair<double, double>> way;
    double x = 600.0, y = 400.0;
    for (int k = 0; k < steps; ++k) {
      way.emplace_back(x * beatsPerPx, 20.0 * std::exp2((600.0 - y) / pxPerOctave));
      x = std::clamp(x + any(-40.0, 40.0), 200.0, 1200.0), y = std::clamp(y + any(-40.0, 40.0), 0.0, 600.0);
    }
    Strokes s;
    const EqBrush brush{size * beatsPerPx * static_cast<double>(kPpq), size / pxPerOctave, 0.5, 13.0};
    s.paint(brush, way);
    BrushMask mask(brush);
    for (const auto& [beat, at] : way) mask.moveTo(beat * static_cast<double>(kPpq), at);
    std::vector<float> column(400);
    const auto painted = [&](double beat) {  // … within 20 ms
      double most = 0.0;
      for (const double ms : {-20.0, -10.0, 0.0, 10.0, 20.0}) {
        mask.column((beat + ms * 1e-3 * kSr / kBeatFrames) * static_cast<double>(kPpq), column);
        for (const float db : column) most = std::max(most, static_cast<double>(db));
      }
      return most;
    };
    const std::vector<double> is = s.level(hz, beats);
    Heard h;
    for (size_t i = 0; i < is.size(); ++i) {
      if (s.beatOf(i) < 1.0) continue;
      h.most = std::max(h.most, is[i]), h.least = std::min(h.least, is[i]);
      const double beyond = is[i] - painted(s.beatOf(i));
      h.beyond = std::max(h.beyond, beyond);
      if (beyond > 3.0) h.over += 1000.0 * static_cast<double>(kHop) / kSr;
    }
    MESSAGE("a brush of +13 dB and " << size << " px at " << hz << " Hz: " << h.most << " dB at the most, " << h.beyond << " beyond what was painted then, more than 3 of it for " << h.over
                                     << " ms; " << h.least << " dB at the least");
    CHECK(h.most > 11.0);
    CHECK(h.least > -0.5);
    return h;
  };
  // (4.5 dB before the bells had a limit; 0.5 now)
  CHECK(scribble(48, 12.0, 30.0, 100, 185.0, 21.0).beyond < 1.0);
  // A thin brush and big jumps: 10 dB before there was one. Its bells pass each other within 20 ms: with ramps of that length up to 3.8 dB came
  // through that no lane said; since the engine follows a lane from call to call (VS.47) it is 0.9 of 24 dB. Without a ceiling (VS.49) the same
  // scribble is 55 dB loud, and 1.52 beyond: 6 % is what a fit may be off anywhere (test_eq_brush_over.cpp).
  const Heard thin = scribble(3, 4.0, 9.0, 160, 1947.0, 18.0);
  CHECK(thin.beyond < std::max(1.5, 0.06 * thin.most));
}

TEST_CASE("VS.20 playback: strokes on an EQ that is then switched to L/R or M/S are heard on both sides, as they were painted") {
  const auto beat = static_cast<double>(kPpq);
  for (const EqMode mode : {EqMode::LeftRight, EqMode::MidSide}) {
    CAPTURE(static_cast<int>(mode));
    Strokes s;
    s.dispatch(SetTrackAudioInput{s.track, AudioInput{0, 2}});
    s.paint(EqBrush{beat, 1.0, 1.0, -12.0}, {{3.0, 1000.0}});
    const PaintEq eq = s.eq();
    const auto split = ops::setEqMode(*s.store.current(), s.store.ids(), eq.id, mode);
    REQUIRE_MESSAGE(split.ok(), (split.ok() ? std::string() : split.error().message));
    s.dispatch(split->command);
    for (const bool other : {false, true}) {  // left and right by themselves; the middle, and what is only at the sides
      CAPTURE(other);
      const std::vector<double> is = mode == EqMode::LeftRight ? s.level(1000.0, 5.0, other ? 0.0 : 1.0, other ? 1.0 : 0.0, other ? 1 : 0)
                                                               : s.level(1000.0, 5.0, 1.0, other ? -1.0 : 1.0);
      double worst = 0.0, deepest = 0.0;
      for (size_t i = 0; i < is.size(); ++i) {
        if (s.beatOf(i) < 1.0) continue;
        worst = std::max(worst, std::fabs(is[i] - Strokes::should(eq, s.beatOf(i), 1000.0)));
        deepest = std::min(deepest, is[i]);
      }
      MESSAGE(std::string(mode == EqMode::LeftRight ? (other ? "right" : "left") : (other ? "side" : "mid")) << ": " << deepest << " dB at the deepest, at most " << worst << " dB off");
      CHECK(deepest < -10.0);
      CHECK(worst < 0.5);
    }
  }
}

// ---- live, with the JIT ------------------------------------------------------------------------------------------------------

namespace {

// The song as it plays while it is edited. What is recorded begins with the song.
struct Playing {
  Strokes& s;
  double hz;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub = 0;
  std::vector<float> out;
  double worstUs = 0.0;  // the longest block since it was last set to 0: the audio thread's own time
  Playing(Strokes& strokes, double tone, bool compileThread) : s(strokes), hz(tone) {
    (void)pq::test::threadCpuUs();  // (calibrates its clock once: not within an RtScope)
    app::LinkConfig c;
    c.compileThread = compileThread, c.jit = true, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, s.store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    sub = s.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->flush();
    REQUIRE(link->waitForJit(120.0));
    run(100);
    out.clear();
    link->play(0);
  }
  ~Playing() { s.store.unsubscribe(sub); }
  double beat() const { return static_cast<double>(out.size()) / kBeatFrames; }
  void block() {
    float in[kBlock], l[kBlock], r[kBlock];
    for (uint32_t f = 0; f < kBlock; ++f) in[f] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(time_ + f)));
    const float* ins[1] = {in};
    float* outs[2] = {l, r};
    {
      RtScope rt;
      DenormalGuard dg;
      const double t0 = pq::test::threadCpuUs();
      link->engine().process(engine::AudioBlock{ins, 1, outs, 2, kBlock, time_});
      worstUs = std::max(worstUs, pq::test::threadCpuUs() - t0);
    }
    out.insert(out.end(), l, l + kBlock);
    time_ += kBlock;
    if ((++blocks_ & 63) == 0) link->collect();
  }
  void run(int blocks) {
    for (int k = 0; k < blocks; ++k) block();
  }
  void to(double beat) {
    while (static_cast<double>(out.size()) < beat * kBeatFrames) block();
  }
  // As a device asks for it, until the song is at `beat`.
  void realTime(double beat) {
    const auto t0 = std::chrono::steady_clock::now();
    const size_t begin = out.size();
    while (static_cast<double>(out.size()) < beat * kBeatFrames) {
      const double due = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * kSr;
      if (static_cast<double>(out.size() - begin) < due) block();
      else std::this_thread::yield();
    }
  }
  // The loudest above 9 kHz (36 dB per octave) between two beats: a click, or the edge of a gap.
  double high(double from, double to) const {
    const double w = 2.0 * std::numbers::pi * 9000.0 / kSr, al = std::sin(w) / (2.0 * 0.7071), co = std::cos(w), a0 = 1.0 + al;
    double s1[3] = {}, s2[3] = {}, p = 0.0;
    const size_t a = static_cast<size_t>(from * kBeatFrames), b = std::min(out.size(), static_cast<size_t>(to * kBeatFrames));
    for (size_t i = a < 9600 ? 0 : a - 9600; i < b; ++i) {
      double x = out[i];
      for (int k = 0; k < 3; ++k) {
        const double y = (1.0 + co) / 2.0 / a0 * x + s1[k];
        s1[k] = -(1.0 + co) / a0 * x + 2.0 * co / a0 * y + s2[k];
        s2[k] = (1.0 + co) / 2.0 / a0 * x - (1.0 - al) / a0 * y;
        x = y;
      }
      if (i >= std::max<size_t>(a, 4800)) p = std::max(p, std::fabs(x));
    }
    return 20.0 * std::log10(p + 1e-12);
  }

private:
  int64_t time_ = 0;
  uint32_t blocks_ = 0;
};

// The EQ as it was heard from a beat on.
struct Heard {
  double from = 0.0;
  PaintEq eq;  // without bands: nothing done
};
// How far the level is from what the lanes say, dB: at most, where nothing was edited within the last `settle` beats; within them
// the level has to lie between before and after (`between`: how far it is out of that). A level's window reaches past its beat
// (by the call the engine is behind and half its length), so it hears an edit that much before it.
struct Off {
  double worst = 0.0, between = 0.0, deepest = 0.0;
  double at = 0.0;  // the beat of `worst`
  double late = 0.0;  // ms from the last edit until the level stayed within 0.5 dB of it
};
Off offFrom(const Strokes& s, const Playing& p, const std::vector<Heard>& log, double settle) {
  std::vector<double> is = s.levels(p.out, p.hz);
  const double still = is[static_cast<size_t>(0.5 * kBeatFrames) / kHop], ahead = (kLag + s.middle_) / kBeatFrames;
  Off o;
  for (size_t i = 0; i < is.size(); ++i) {
    const double beat = s.beatOf(i);
    if (beat < 0.5) continue;
    size_t k = log.size();
    while (k > 0 && log[k - 1].from - ahead > beat) --k;
    const double now = k == 0 ? 0.0 : Strokes::should(log[k - 1].eq, beat, p.hz), db = is[i] - still;
    o.deepest = std::min(o.deepest, db);
    if (k == log.size() && k > 0 && std::fabs(db - now) > 0.5) o.late = (beat + ahead - log[k - 1].from) * 1000.0 * kBeatFrames / kSr;
    if (k == 0 || beat > log[k - 1].from + settle) {
      if (std::fabs(db - now) > o.worst) o.worst = std::fabs(db - now), o.at = beat;
    } else {
      const double before = k == 1 ? 0.0 : Strokes::should(log[k - 2].eq, beat, p.hz);
      o.between = std::max({o.between, std::min(now, before) - db, db - std::max(now, before)});
    }
  }
  return o;
}

// To and fro over the whole height and `beats`, by a hand that is in a hurry.
std::vector<std::pair<double, double>> scribbled(double from, double beats, int limbs) {
  std::mt19937 r(9);
  std::vector<std::pair<double, double>> corners{{from, 300.0}}, way;
  for (int i = 0; i < limbs; ++i) corners.push_back({from + beats * static_cast<double>(r() % 1000) / 1000.0, 100.0 * std::pow(60.0, static_cast<double>(r() % 1000) / 1000.0)});
  for (size_t i = 0; i + 1 < corners.size(); ++i)
    for (int k = 0; k < 8; ++k) {
      const double u = k / 8.0;
      way.push_back({corners[i].first + u * (corners[i + 1].first - corners[i].first), corners[i].second * std::pow(corners[i + 1].second / corners[i].second, u)});
    }
  return way;
}

}  // namespace

TEST_CASE("VS.5 playback with the JIT: painted, undone and redone while it plays: heard where it was painted, no gap, no click" * doctest::test_suite("slow")) {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  Playing p(s, 1000.0, false);
  std::vector<Heard> log;
  const auto edited = [&](bool built) {
    p.link->flush();
    if (built) REQUIRE(p.link->waitForJit(120.0));
    const auto e = paintEq(*s.store.current(), s.track);
    log.push_back({p.beat(), e ? *e : PaintEq{}});
  };
  p.to(1.0);
  const double before = p.high(0.2, 1.0);
  s.paint(EqBrush{beat, 1.0, 1.0, -12.0}, {{4.0, 1000.0}});  // ahead of the playhead: the first one makes the EQ
  edited(false);
  p.to(2.0);
  s.paint(EqBrush{beat, 0.8, 1.0, -9.0}, {{8.0, 1000.0}, {24.0, 1000.0}});
  edited(true);
  p.to(12.0);
  REQUIRE(s.store.undo());  // in the middle of it
  edited(false);
  p.to(14.0);
  REQUIRE(s.store.redo());
  edited(true);
  p.to(16.0);
  s.paint(EqBrush{beat, 0.6, 1.0, 6.0}, {{12.0, 3000.0}, {20.0, 500.0}});  // over where it plays
  edited(false);
  p.to(18.0);
  REQUIRE(s.store.undo());
  REQUIRE(s.store.undo());
  edited(true);
  p.to(20.0);
  REQUIRE(s.store.redo());
  edited(false);
  p.to(27.0);
  const Off o = offFrom(s, p, log, 0.12);  // 60 ms: the crossfade, and the engine's 20 ms to a value that jumps
  MESSAGE("at the deepest " << o.deepest << " dB; at most " << o.worst << " dB from what the lanes say (beat " << o.at << "), " << o.between << " dB out of before and after while an edit comes in; above 9 kHz "
                            << before << " dBFS before, at most " << p.high(1.0, 27.0) << " dBFS");
  CHECK(o.deepest < -8.0);
  CHECK(o.worst < 0.5);
  CHECK(o.between < 1.0);
  CHECK(p.high(1.0, 27.0) < std::max(before + 6.0, -80.0));
}

TEST_CASE("VS.5 playback perf: a long scribble while it plays: how long until it is heard, what the audio thread's longest block is" * doctest::test_suite("perf")) {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  Playing p(s, 1000.0, true);
  p.realTime(2.0);
  p.worstUs = 0.0;
  p.realTime(4.0);
  const double quiet = std::exchange(p.worstUs, 0.0);
  const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  // (Found before: the app does it in pieces of 5 ms between frames, tests/views/test_eq_brush_tool.cpp.)
  BrushMask m(EqBrush{beat, 0.6, 1.0, -12.0});
  for (const auto& [b, f] : scribbled(4.0, 32.0, 24)) m.moveTo(b * beat, f);
  double t = now();
  const auto fit = fitBrush(m);
  const double fitted = now() - t;
  p.realTime(5.0);
  t = now();
  const double at = p.beat();
  const auto r = ops::paintStroke(*s.store.current(), s.store.ids(), s.track, fit);
  REQUIRE(r.ok());
  s.dispatch(r->command);
  const double call = now() - t;
  p.realTime(9.0);
  REQUIRE(p.link->waitForJit(120.0));
  p.realTime(12.0);
  const std::vector<Heard> log{{at, s.eq()}};
  size_t points = 0;
  for (const PaintBand& b : s.eq().bands)
    for (const PaintParam* q : {&b.gain, &b.frequency, &b.q}) points += q->lane ? q->lane->points.size() : 0;
  const Off o = offFrom(s, p, log, 0.5);
  MESSAGE("a scribble of 32 beats: " << s.eq().bands.size() << " bands, " << points << " points, found in " << fitted << " ms; the edit's call " << call
                                     << " ms; the audio thread's longest block of 256 frames (5333 us) " << quiet << " us before, " << p.worstUs << " us while it came in; heard " << call + o.late << " ms after the edit began (" << o.deepest << " dB at the deepest); at most " << o.worst
                                     << " dB from what the lanes say from a quarter of a second on, " << o.between << " dB out of before and after until then; above 9 kHz " << p.high(2.0, 4.9)
                                     << " dBFS before, at most " << p.high(5.0, 12.0) << " dBFS");
  CHECK(o.deepest < -6.0);
  CHECK(o.late > 0.0);
  CHECK(o.worst < 0.5);
  CHECK(o.between < 1.0);
  CHECK(p.high(5.0, 12.0) < -80.0);
  CHECK(p.worstUs < 2000.0);
}

TEST_CASE("VS.5 playback perf: 1 to 128 bands with lanes, outside the strokes and inside" * doctest::test_suite("perf")) {
  const auto beat = static_cast<double>(kPpq);
  struct Kind {
    const char* name;
    int bands;
    bool glide;
  };
  double built = 0.0;  // ms, until the compiled one plays
  // (Of one track of many, on the audio thread: the cheapest of 40 stretches of a quarter of a beat each, in % of a core.)
  const auto cost = [&](const Kind& k) {
    Strokes s;
    for (int i = 0; i < k.bands; ++i) {
      const double hz = 40.0 * std::exp2(8.6 * i / std::max(31.0, k.bands - 1.0));
      const EqBrush b{beat, std::min(0.12, 3.7 / std::max(k.bands, 1)), 0.3, i % 2 ? -6.0 : 6.0};
      if (k.glide) s.paint(b, {{16.0, hz}, {31.0, hz * 1.12}});
      else s.paint(b, {{16.0, hz}, {31.0, hz}});
    }
    if (k.bands > 0) REQUIRE(s.eq().bands.size() == static_cast<size_t>(k.bands));
    const auto t = std::chrono::steady_clock::now();
    Playing p(s, 1000.0, false);
    built = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    std::pair<double, double> out{1e9, 1e9};
    const auto measure = [&](double from, double& best) {
      p.link->locate(static_cast<Ticks>(from * beat));
      p.run(20);
      for (int i = 0; i < 40; ++i) {
        const double t0 = pq::test::threadCpuUs();
        p.run(23);
        best = std::min(best, 1e-4 * (pq::test::threadCpuUs() - t0) / (23.0 * kBlock / kSr));
      }
    };
    measure(1.0, out.first);
    measure(17.5, out.second);
    return out;
  };
  const std::pair<double, double> none = cost({"no EQ", 0, false});
  for (const Kind& k : {Kind{"1 band, still", 1, false}, Kind{"1 band, gliding", 1, true}, Kind{"8 bands, gliding", 8, true}, Kind{"32 bands, still", 32, false}, Kind{"32 bands, gliding", 32, true},
                       Kind{"64 bands, gliding", 64, true}, Kind{"128 bands, gliding", 128, true}}) {
    const auto [outside, inside] = cost(k);
    MESSAGE(std::string(k.name) << ": " << outside - none.first << " % of a core outside the strokes, " << inside - none.second << " % inside (the track alone " << none.first << " %); it plays after " << built << " ms");
    const double much = std::max(1.0, k.bands / 32.0);  // (it goes with the bands there are)
    CHECK(outside - none.first < 1.5 * much);  // (2026-12-23: 0.7 and 4.7 with 32 bands)
    CHECK(inside - none.second < 9.0 * much);
  }
}
