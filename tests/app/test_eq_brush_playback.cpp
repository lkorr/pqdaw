// VS.5: strokes as the engine plays them, against the lanes they were written as: a tone through a track's EQ, its level followed
// every half millisecond. (The engine takes 20 ms to follow a value, kParamRampSeconds: the level is that much later, and a
// dab of a tenth of a second or less does not get to its full depth. That is every automation's, not the brush's.)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kSr = 48000.0, kBeatFrames = 24000.0;  // 120 BPM
constexpr double kLag = 0.020 * kSr;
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
  // A tone's level from beat 0 on, dB against what it is in the first beat, every kHop frames.
  std::vector<double> level(double hz, double beats) const {
    app::LinkConfig c;
    c.compileThread = false, c.jit = false, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    const std::unique_ptr<app::ProjectLink> link = std::move(made.value());
    link->flush();
    std::vector<float> in(kBlock), l(kBlock), r(kBlock), out;
    int64_t time = 0;
    const auto run = [&](int blocks, bool keep) {
      for (int k = 0; k < blocks; ++k, time += kBlock) {
        for (uint32_t f = 0; f < kBlock; ++f)
          in[f] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(time + f)));
        const float* ins[1] = {in.data()};
        float* outs[2] = {l.data(), r.data()};
        {
          RtScope rt;
          DenormalGuard dg;
          link->engine().process(engine::AudioBlock{ins, 1, outs, 2, kBlock, time});
        }
        if (keep) out.insert(out.end(), l.begin(), l.end());
      }
    };
    run(100, false);
    link->play(0);
    run(static_cast<int>(beats * kBeatFrames / kBlock) + 2, true);
    const size_t win = static_cast<size_t>(std::max(96.0, 2.0 * kSr / hz));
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
    const double still = db[static_cast<size_t>(0.5 * kBeatFrames) / kHop];
    for (double& x : db) x -= still;
    middle_ = 0.5 * static_cast<double>(win);
    return db;
  }
  double beatOf(size_t i) const { return (static_cast<double>(i * kHop) + middle_ - kLag) / kBeatFrames; }
  mutable double middle_ = 0.0;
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
