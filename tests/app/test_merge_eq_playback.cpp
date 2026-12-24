// VS.46: two EQs with something between them that lets an EQ pass, and the one they are put into, as the engine plays them: noise through both,
// what comes out compared.
//   nothing moves          the same but for rounding, whatever is between them
//   strokes, a gain        the same: a gain has no memory
//   strokes, an imager     that does not widen: its filters' memory is short; that WIDENS: the side it adds comes 8 ms late, through all-passes
//                          (dsp atoms.h "widen"), so in one EQ the strokes act on that part some ms earlier than they did. No null, then: the
//                          levels are compared, by third octaves of 50 ms.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/modules_imager.h"
#include "pq/document/paint_eq.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kSr = 48000.0, kBeatFrames = 24000.0;  // 120 BPM
constexpr uint32_t kBlock = 256;

struct Song {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  TrackId track;
  DeviceId a, imager, b;
  Song() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const auto made = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "In");
    REQUIRE(made.ok());
    dispatch(made->command);
    track = made->tracks.at(0);
    dispatch(SetTrackAudioInput{track, AudioInput{0, 2}});
    dispatch(SetTrackMonitor{track, MonitorMode::In});
    playback_fixture::wireSeries(store);
  }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  DeviceId edit(const ops::EditResult& r) {
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    dispatch(r->command);
    return r->devices.at(0);
  }
  DeviceId line(bool fresh, double hz, double db) {
    ops::PaintBandEdit e;
    e.hz = hz, e.gainDb = db;
    return edit(ops::paintBands(*store.current(), store.ids(), {track, {}, fresh}, std::span(&e, 1), "EQ Line"));
  }
  DeviceId paint(bool fresh, const EqBrush& brush, const std::vector<std::pair<double, double>>& way) {  // beats, Hz
    BrushMask m(brush);
    for (const auto& [beat, hz] : way) m.moveTo(beat * static_cast<double>(kPpq), hz);
    return edit(ops::paintStroke(*store.current(), store.ids(), {track, {}, fresh}, fitBrush(m)));
  }
  void units(DeviceId block, double v) {
    const dsp::Curve& c = *findDevice(*store.current(), block).device->curve(kValueParam);
    dispatch(SetDeviceParam{block, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, v))});
  }
  // As the first EQ of a song, an imager with its curve, Wide and Pan set, and `second`: a second EQ behind it.
  template <class F, class G>
  void build(F first, G second, double wide = 0.8) {
    a = first();
    imager = test_blocks::addModule(store, track, "stereo_imager");
    const ops::EditResult tilt = ops::setImagerPreset(*store.current(), imager, ImagerPreset::Tilt);
    REQUIRE(tilt.ok());
    dispatch(tilt->command);
    units(test_blocks::member(*store.current(), imager, "Wide"), wide);
    units(test_blocks::member(*store.current(), imager, "Pan"), 0.3);
    b = second();
    REQUIRE(a != b);
  }
  // Two seconds of noise, other on the left than on the right, then the song from beat 0: L, R.
  std::vector<float> play(double beats) const {
    app::LinkConfig c;
    c.compileThread = false, c.jit = false, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    const std::unique_ptr<app::ProjectLink> link = std::move(made.value());
    link->flush();
    std::mt19937 rng(46);
    std::vector<float> in[2] = {std::vector<float>(kBlock), std::vector<float>(kBlock)}, l(kBlock), r(kBlock), out;
    int64_t time = 0;
    const auto run = [&](int blocks, bool keep) {
      for (int k = 0; k < blocks; ++k, time += kBlock) {
        for (std::vector<float>& ch : in)
          for (float& x : ch) x = 0.2f * (static_cast<float>(rng() >> 8) / 8388608.0f - 1.0f);
        const float* ins[2] = {in[0].data(), in[1].data()};
        float* outs[2] = {l.data(), r.data()};
        {
          RtScope rt;
          DenormalGuard dg;
          link->engine().process(engine::AudioBlock{ins, 2, outs, 2, kBlock, time});
        }
        if (keep)
          for (uint32_t f = 0; f < kBlock; ++f) out.push_back(l[f]), out.push_back(r[f]);
      }
    };
    run(static_cast<int>(2.0 * kSr / kBlock), false);
    link->play(0);
    run(static_cast<int>(beats * kBeatFrames / kBlock), true);
    return out;
  }
  // The one EQ, instead of the two.
  void merge() {
    const EqMerge m = eqMerge(*store.current(), b);
    CHECK(m.into == a);
    REQUIRE_MESSAGE(m.problem.empty(), m.problem);
    CHECK(edit(ops::mergeEqs(*store.current(), store.ids(), b)) == a);
    CHECK(paintEqs(*store.current(), track).size() == 1);
  }
};

struct Apart {
  double rest = -300.0;  // the difference against the sound, dB, over all of it
  double worst = 0.0;    // the most that a 50 ms stretch of it is louder or softer in any third octave, dB
  double most = 0.0;     // … what 99 of 100 of those are within
};
// (A third octave: a two-pole band pass, twice.)
Apart apart(const std::vector<float>& x, const std::vector<float>& y) {
  REQUIRE(x.size() == y.size());
  Apart out;
  double sum = 0.0, off = 0.0;
  for (size_t i = 0; i < x.size(); ++i) sum += static_cast<double>(x[i]) * static_cast<double>(x[i]), off += std::pow(static_cast<double>(y[i]) - static_cast<double>(x[i]), 2.0);
  REQUIRE(sum / static_cast<double>(x.size()) > 1e-4);  // (there is a sound)
  out.rest = 10.0 * std::log10(off / sum + 1e-30);
  constexpr size_t kStretch = 2400;
  std::vector<double> cells;
  for (double hz = 50.0; hz < 18000.0; hz *= std::exp2(1.0 / 3.0)) {
    const double w = 2.0 * 3.14159265358979323846 * hz / kSr, alpha = std::sin(w) / (2.0 * 4.3), a0 = 1.0 + alpha, b0 = alpha / a0, a1 = -2.0 * std::cos(w) / a0, a2 = (1.0 - alpha) / a0;
    for (size_t ch = 0; ch < 2; ++ch) {
      std::vector<double> power[2];
      for (const std::vector<float>* s : {&x, &y}) {
        double z[2][2] = {};
        std::vector<double>& p = power[s == &x ? 0 : 1];
        double acc = 0.0;
        for (size_t i = ch, n = 0; i < s->size(); i += 2) {
          double v = static_cast<double>((*s)[i]);
          for (auto& f : z) {
            const double o = b0 * v + f[0];
            f[0] = f[1] - a1 * o, f[1] = -b0 * v - a2 * o;
            v = o;
          }
          acc += v * v;
          if (++n == kStretch) p.push_back(acc), acc = 0.0, n = 0;
        }
      }
      for (size_t i = 2; i < power[0].size(); ++i) cells.push_back(std::fabs(10.0 * std::log10((power[1][i] + 1e-9) / (power[0][i] + 1e-9))));
    }
  }
  std::sort(cells.begin(), cells.end());
  out.worst = cells.back(), out.most = cells[cells.size() * 99 / 100];
  return out;
}

}  // namespace

TEST_CASE("VS.46 playback: two EQs that stand still, before and behind an imager, are one and the same to the last digits") {
  Song s;
  s.build([&] { return (void)s.line(false, 200.0, 6.0), s.line(false, 3000.0, -9.0); }, [&] { return (void)s.line(true, 900.0, -12.0), s.line(false, 90.0, 4.0); });
  s.units(eqInfo(*s.store.current(), s.b)->output, -3.0);
  const std::vector<float> two = s.play(4.0);
  s.merge();
  const Apart d = apart(two, s.play(4.0));
  MESSAGE("still: the difference is at " << d.rest << " dB; a third octave is " << d.worst << " dB off at the most");
  CHECK(d.rest < -90.0);
  CHECK(d.worst < 0.01);
}

// Strokes that move in frequency and overlap in time, before and behind what is between.
static DeviceId firstStrokes(Song& s) {
  const auto beat = static_cast<double>(kPpq);
  (void)s.paint(false, EqBrush{beat, 1.0, 1.0, -12.0}, {{2.0, 1000.0}});
  return s.paint(false, EqBrush{beat, 0.8, 0.5, 9.0}, {{4.0, 200.0}, {5.0, 800.0}, {6.0, 3200.0}});
}
static DeviceId laterStrokes(Song& s) {
  const auto beat = static_cast<double>(kPpq);
  (void)s.paint(true, EqBrush{0.5 * beat, 1.0, 1.0, 6.0}, {{2.2, 1200.0}});
  return s.paint(false, EqBrush{beat, 1.0, 0.3, -15.0}, {{5.0, 5000.0}, {6.5, 300.0}});
}

TEST_CASE("VS.46 playback: strokes before and behind a Utility are the same in one EQ") {
  Song s;
  s.a = firstStrokes(s);
  const DeviceId utility = test_blocks::addModule(s.store, s.track, "utility");
  s.units(test_blocks::member(*s.store.current(), utility, "Balance"), -0.4);
  s.b = laterStrokes(s);
  REQUIRE(s.a != s.b);
  const std::vector<float> two = s.play(9.0);
  s.merge();
  const Apart d = apart(two, s.play(9.0));
  MESSAGE("utility: the difference is at " << d.rest << " dB");
  CHECK(d.rest < -90.0);
}

TEST_CASE("VS.46 playback: strokes before and behind an imager in one EQ: how far off") {
  Song s;
  bool widens = true, linear = false;
  SUBCASE("it does not widen") { widens = false; }
  SUBCASE("it widens, and Wide moves") {}
  // In its Linear mode the imager holds the sound back by 21 ms, and what comes behind it waits as long (VS.15): no worse.
  SUBCASE("it widens, Linear") { linear = true; }
  s.build([&] { return firstStrokes(s); }, [&] { return laterStrokes(s); }, widens ? 0.8 : 0.0);
  if (widens) {
    auto l = std::make_shared<AutomationLane>();
    l->id = s.store.ids().lane();
    l->param = ParamRef::device(test_blocks::member(*s.store.current(), s.imager, "Wide"), kValueParam);
    l->paramName = std::string(kValueParam);
    l->points = {Breakpoint{0, 0.4f, 0.0f, s.store.ids().breakpoint()}, Breakpoint{4 * kPpq, 0.9f, 0.0f, s.store.ids().breakpoint()}, Breakpoint{9 * kPpq / 2, 0.5f, 0.0f, s.store.ids().breakpoint()},
                 Breakpoint{5 * kPpq, 0.8f, 0.0f, s.store.ids().breakpoint()}};
    s.dispatch(AddAutomationLane{s.track, std::move(l)});
  }
  if (linear) {
    for (const DevicePtr& d : findTrackPtr(*s.store.current(), s.track)->devices)
      if (isMetaDevice(*d) && metaDeviceType(*d) == "imager_eq") s.dispatch(SetDeviceSetting{d->id, "mode", 0.0});
    REQUIRE(reportedLatencySeconds(*s.store.current(), s.imager) > 0.02);
  }
  const std::vector<float> two = s.play(9.0);
  s.merge();
  const Apart d = apart(two, s.play(9.0));
  MESSAGE(std::string(!widens ? "narrow" : linear ? "wide, linear" : "wide") << ": the difference is at " << d.rest << " dB; third octaves of 50 ms are off by " << d.most << " dB (99 of 100), " << d.worst << " dB (the worst)");
  CHECK(d.rest < (widens ? -35.0 : -50.0));
  CHECK(d.most < (widens ? 0.5 : 0.1));
}
