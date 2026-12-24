// VS.34: the Visualizer's prints and the mixer (pq/document/paint_mixer.h). A track's print is taken behind its volume, its mute and its pan, so an edit of them outdates
// nothing of it: every column says at which fader it was heard, and that divided out and the one of now multiplied in is what the engine plays now. What was
// printed muted, or too far down, cannot be turned up, and only that is outdated. What hears the track (its group) is right again when the fader is back.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../ui/thread_cpu.h"
#include "pq/document/paint_mixer.h"
#include "visualizer_rig.h"

using namespace pq;
using namespace pq::doc;
using namespace visualizer_rig;

namespace {

constexpr Ticks kCol = dsp::PrintStore::kColumnTicks;

struct Fader : Rig {
  TrackId a, b, g;
  Fader() {
    a = tone(0, "A"), b = tone(4, "B");
    g = group({a, b});
    start();
    svc->look(true);
    beats(0.5);
  }
  void stop() {
    link->stop();
    beats(0.5);
    rest();
  }
  const views::PaintState& heardAt(TrackId t, uint32_t revision) {
    const auto& log = source(t).paint;
    REQUIRE(log != nullptr);
    REQUIRE(log->front().revision <= revision);
    const views::PaintState* out = &log->front();
    for (const views::PaintState& s : *log)
      if (s.revision <= revision) out = &s;
    return *out;
  }
  bool outdated(TrackId t, Ticks k) {
    const views::VisualizerSource& s = source(t);
    return views::outdatedPrint(printedAt(t, k), s.revision, s.still.get(), static_cast<double>(k), static_cast<double>(k + kCol));
  }
  bool loose(TrackId t, Ticks k) { return printedAt(t, k) == app::VisualizerService::kLooseRevision; }
};

}  // namespace

TEST_CASE("VS.34 revisions: volume and mute are told apart like an exact EQ: on the track itself alone, what hears it is fed") {
  Fader x;
  app::RevisionTracker tracker;
  CHECK(tracker.changed(x.store.current()).empty());
  const std::pair<TrackId, const char*> names[] = {{x.a, "a"}, {x.b, "b"}, {x.g, "g"}};
  const auto after = [&](const Command& c) {
    x.dispatch(c);
    const std::vector<uint32_t> all = tracker.changed(x.store.current()), own = tracker.takePaintOnly(), fed = tracker.takeFed();
    std::string out;
    for (const auto& [t, name] : names) {
      const auto in = [&](const std::vector<uint32_t>& v) { return std::find(v.begin(), v.end(), t.value) != v.end(); };
      if (in(all)) out += (out.empty() ? "" : " ") + std::string(name) + (in(own) ? "*" : in(fed) ? "~" : "");
    }
    const auto m = tracker.takeMaster();
    using Master = app::RevisionTracker::Master;
    return out + (m == Master::Same ? "" : m == Master::PaintOnly ? " m*" : m == Master::Fed ? " m~" : " m");
  };
  CHECK(after(SetTrackVolume{x.a, -6.0f}) == "a* g~ m~");
  CHECK(after(SetTrackMute{x.a, true}) == "a* g~ m~");
  CHECK(after(SetTrackVolume{x.g, -3.0f}) == "g* m~");
  CHECK(after(SetTrackVolume{x.store.current()->master->id, -3.0f}) == " m*");
  CHECK(after(SetTrackPan{x.a, 0.5f}) == "a* g~ m~");
  CHECK(after(SetTrackPanMode{x.a, PanMode::Linear}) == "a* g~ m~");
  CHECK(after(SetTrackPan{x.g, -0.5f}) == "g* m~");
  // Two things at once: by more than its fader.
  CHECK(after(Batch{"Both", {SetTrackVolume{x.b, -9.0f}, SetTrackDelay{x.b, 5.0f}}}) == "b g m");
}

TEST_CASE("VS.34 service: every column says at which volume it was heard, and only what cannot be turned up is outdated") {
  Fader x;
  x.link->play(0);
  const auto turn = [&](const Command& c) {
    x.dispatch(c);
    x.beats(1.0);
  };
  x.beats(1.0);
  turn(SetTrackVolume{x.a, -12.0f});
  turn(SetTrackMute{x.a, true});
  turn(SetTrackMute{x.a, false});
  turn(SetTrackVolume{x.a, -40.0f});
  turn(SetTrackVolume{x.a, 3.0f});
  x.stop();
  const auto look = [&] {
    int told = 0, gone = 0;
    const PaintMixer now = paintMixer(*x.store.current(), x.a, {});
    for (Ticks k = kPpq / 4; k < 6 * kPpq - kPpq / 8; k += kCol) {
      if (x.printedAt(x.a, k) == 0 || x.loose(x.a, k)) continue;
      CAPTURE(static_cast<double>(k) / kPpq);
      const PaintMixer& then = x.heardAt(x.a, x.printedAt(x.a, k)).mixer;
      const double is = x.at(x.a, 0, k, k + kCol), should = then.power();
      if (should > 0.0) REQUIRE(std::fabs(10.0 * std::log10(std::max(is, 1e-9) / should)) < 1.0);
      else REQUIRE(is < 1e-6);
      REQUIRE(x.outdated(x.a, k) == !then.tells(now));
      ++(then.tells(now) ? told : gone);
    }
    return std::pair{told, gone};
  };
  const auto [told, gone] = look();  // at +3 dB: not what was muted, nor the −40 dB
  CHECK(told > 2 * 48);  // (where an edit landed, a third of a beat each time, nothing is known: loose)
  CHECK(gone > 48);
  // Turned down it is all right again, but for what was muted; muted all of it is.
  x.dispatch(SetTrackVolume{x.a, -20.0f});
  x.rest();
  const auto [more, less] = look();
  CHECK(more > told + 24);
  CHECK(less > 0);
  x.dispatch(SetTrackMute{x.a, true});
  x.rest();
  CHECK(look().second == 0);
  CHECK(x.source(x.a).still == nullptr);
}

TEST_CASE("VS.34 service: the group's print is outdated by a member's fader, and right again once it is back") {
  Fader x;
  x.link->play(0);
  x.beats(4.0);
  x.stop();
  const Ticks at = 2 * kPpq;
  CHECK_FALSE(x.outdated(x.g, at));
  x.dispatch(SetTrackVolume{x.a, -6.0f});
  x.rest();
  CHECK_FALSE(x.outdated(x.a, at));
  CHECK_FALSE(x.outdated(x.b, at));
  CHECK(x.outdated(x.g, at));
  REQUIRE(x.store.undo());
  x.rest();
  CHECK_FALSE(x.outdated(x.g, at));
  // Its own fader: exact there too.
  x.dispatch(SetTrackVolume{x.g, -9.0f});
  x.rest();
  CHECK_FALSE(x.outdated(x.g, at));
  // Its pan, likewise; of what was panned away nothing can be told once it is to be back.
  x.dispatch(SetTrackPan{x.a, 0.5f});
  x.rest();
  CHECK_FALSE(x.outdated(x.a, at));
  CHECK(x.outdated(x.g, at));
  REQUIRE(x.store.undo());
  x.dispatch(SetTrackPan{x.g, 1.0f});
  x.rest();
  CHECK_FALSE(x.outdated(x.g, at));
  REQUIRE(x.store.undo());
  // A real edit, then the fader: both hold.
  x.dispatch(SetTrackDelay{x.a, 5.0f});
  x.dispatch(SetTrackVolume{x.a, -1.0f});
  x.rest();
  CHECK(x.outdated(x.a, at));
  CHECK(x.outdated(x.g, at));
}

TEST_CASE("VS.34 service: a long drag of a fader keeps one state for what was printed, not one for each step") {
  Fader x;
  x.link->play(0);
  x.beats(2.0);
  x.stop();
  const size_t before = x.source(x.a).paint->size();
  for (int i = 1; i <= 400; ++i) {
    x.dispatch(SetTrackVolume{x.a, -0.05f * static_cast<float>(i)});
    x.rest();
  }
  CHECK(x.source(x.a).paint->size() <= before + 1);
  CHECK(x.source(x.a).paint->back().mixer.volumeDb == -20.0f);
  CHECK_FALSE(x.outdated(x.a, kPpq));
}

// What is told of a print is what is played with the volume of now, whatever the chain does before it.
TEST_CASE("VS.34 service: the print behind a compressor and a limiter, turned down, is what is played then; a member into a compressed group waits for it") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), g = x.group({a, b});
  const auto squash = [&](DeviceId mod, const char* knob, double value) {
    const DeviceId v = test_blocks::member(*x.store.current(), mod, knob);
    REQUIRE(v.valid());
    const dsp::Curve& c = *findDevice(*x.store.current(), v).device->curve(kValueParam);
    x.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)});
  };
  squash(test_blocks::addModule(x.store, a, "compressor"), "Threshold", -30.0);
  const DeviceId limiter = test_blocks::addModule(x.store, a, "limiter");
  squash(limiter, "Gain", 24.0);
  squash(limiter, "Ceiling", -6.0);
  squash(test_blocks::addModule(x.store, g, "compressor"), "Threshold", -30.0);
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  constexpr Ticks kFrom = 2 * kPpq, kTo = 3 * kPpq;
  const auto play = [&] {  // the same four beats from their start, everything come to rest in the third
    x.link->play(0);
    x.beats(4.0);
    x.link->stop();
    x.beats(0.5);
    x.rest();
    return std::pair{x.at(a, 0, kFrom, kTo), x.at(g, 0, kFrom, kTo)};
  };
  const auto [own, sum] = play();
  MESSAGE("A behind its chain: " << 10.0 * std::log10(own) << " dB of its tone, in the group " << 10.0 * std::log10(sum) << " dB");
  CHECK(std::fabs(10.0 * std::log10(own)) > 3.0);  // (the chain does something)
  for (const float db : {-9.0f, -24.0f, 4.0f}) {
    CAPTURE(db);
    const views::VisualizerSource& s = x.source(a);
    const PaintMixer then = s.paint->back().mixer;
    const double before = x.at(a, 0, kFrom, kTo);
    x.dispatch(SetTrackVolume{a, db});
    x.rest();
    const PaintMixer now = paintMixer(*x.store.current(), a, {});
    REQUIRE(then.tells(now));
    CHECK(x.printedAt(a, kFrom) >= x.source(a).revision);
    CHECK(x.printedAt(g, kFrom) < x.source(g).revision);  // (its compressor answers to the level: not told)
    const double told = before * now.power() / then.power();
    const auto [is, inGroup] = play();
    CHECK(std::fabs(10.0 * std::log10(told / is)) < 0.5);
    CHECK(std::fabs(10.0 * std::log10(sum / inGroup)) < std::fabs(db) - 1.0);  // … as it does here
    CHECK(x.printedAt(g, kFrom) >= x.source(g).revision);
  }
}

// The engine's word on it: printed at one pan and drawn at another is what is printed there. A sound with much on the left at 520 Hz, much on the right at 1370.
TEST_CASE("VS.34 service: a print made at one pan is told at another as the engine plays it there, side by side, for every law; True Stereo is played again") {
  Rig x;
  x.signal = [](uint32_t c, int64_t t) {
    const auto sine = [&](uint32_t k) { return std::sin(6.283185307179586 * kHz[k] / kSr * static_cast<double>(t)); };
    return c > 1 ? 0.0 : (c == 0 ? 1.0 : 0.4) * sine(2) + (c == 0 ? 0.3 : 0.9) * sine(4) + 0.5 * sine(6);
  };
  const TrackId a = x.tone(0, "A");
  x.dispatch(SetTrackAudioInput{a, AudioInput{0, 2}});
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  constexpr Ticks kFrom = kPpq, kTo = 2 * kPpq;
  using Pair = std::pair<double, double>;  // the power on the left and on the right
  using Both = std::array<Pair, 3>;        // around each tone
  constexpr uint32_t kTones[] = {2, 4, 6};
  const auto sides = [&](const SideGains& by) {
    Both out;
    const auto v = x.svc->prints().view();
    const float* powers = x.svc->prints().levelPowers();
    for (size_t i = 0; i < 3; ++i) {
      const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(kHz[kTones[i]])));
      double p = 0.0, s = 0.0;
      v.blocks(x.slot(a), kFrom / kCol, kTo / kCol, 0, [&](const dsp::PrintStore::Block& b) {
        for (uint32_t k = 0; b.cells && k < b.columns; ++k)
          if (const int64_t c = b.column + k; c >= kFrom / kCol && c < kTo / kCol)
            for (uint32_t r = row - 6; r <= row + 6; ++r) {
              const double cell = static_cast<double>(powers[b.levels[size_t{k} * dsp::PrintStore::kRows + r]]);
              p += cell, s += cell * static_cast<double>(dsp::PrintStore::panOf(b.pans[size_t{k} * dsp::PrintStore::kRows + r]));
            }
      });
      const double f = static_cast<double>(by.flat()), l = static_cast<double>(by.lean()), P = f * (p + l * s), S = f * (s + l * p);
      out[i] = {0.5 * (P - S), 0.5 * (P + S)};
    }
    return out;
  };
  const auto play = [&] {
    x.flush();  // (another law is another unit)
    x.link->play(0);
    x.beats(2.5);
    x.link->stop();
    x.beats(0.5);
    x.rest();
  };
  struct Place {
    PanMode law;
    float pan, db;
    bool told;  // from the one before
  };
  using enum PanMode;
  play();
  double worst = 0.0;
  PaintMixer was = paintMixer(*x.store.current(), a, {});
  for (const Place& to : {Place{Balance, 0.5f, 0.0f, true}, Place{ConstantPower, -0.4f, 0.0f, true}, Place{Linear, 0.3f, -4.0f, true}, Place{Balance, 0.0f, 0.0f, true},
                          Place{Balance, -1.0f, 0.0f, true}, Place{Balance, 0.2f, 0.0f, false}, Place{Stereo, 0.4f, 0.0f, false}, Place{Stereo, 0.4f, -6.0f, true}, Place{Stereo, 0.0f, 0.0f, false}}) {
    CAPTURE(panModeKey(to.law));
    CAPTURE(to.pan);
    x.dispatch(Batch{"There", {SetTrackPanMode{a, to.law}, SetTrackPan{a, to.pan}, SetTrackVolume{a, to.db}}});
    x.rest();
    const PaintMixer now = paintMixer(*x.store.current(), a, {});
    const views::VisualizerSource& s = x.source(a);
    const uint32_t printed = x.printedAt(a, kFrom + kCol);
    CHECK(views::outdatedPrint(printed, s.revision, s.still.get(), static_cast<double>(kFrom), static_cast<double>(kTo)) == !to.told);
    const Both told = sides(now.sides().without(was.comparable(now).sides()));
    play();
    const Both is = sides({});
    for (size_t i = 0; to.told && i < 3; ++i) {
      CAPTURE(i);
      const double loud = std::max(is[i].first, is[i].second);
      for (const auto& [x0, x1] : {Pair{told[i].first, is[i].first}, Pair{told[i].second, is[i].second}}) {
        CHECK(std::fabs(x0 - x1) < 0.12 * x1 + 0.006 * loud);  // (half a dB, and what a pan's byte cannot say)
        if (x1 > 0.06 * loud) worst = std::max(worst, std::fabs(10.0 * std::log10(x0 / x1)));
      }
    }
    was = now;
  }
  MESSAGE("a side that is not 12 dB under the other: at most " << worst << " dB off");
}

TEST_CASE("VS.34 costs: the compare for one step of a fader among 30 tracks (perf)" * doctest::test_suite("perf")) {
  Rig x;
  std::vector<TrackId> all;
  for (int i = 0; i < 30; ++i) {
    all.push_back(x.tone(static_cast<uint16_t>(i % kInputs), "T" + std::to_string(i)));
    (void)test_blocks::addModule(x.store, all.back(), "eq");
    (void)test_blocks::addModule(x.store, all.back(), "compressor");
  }
  (void)x.group({all[3], all[4], all[5]});
  app::RevisionTracker tracker;
  (void)tracker.changed(x.store.current());
  double us = 0.0;
  constexpr int kSteps = 200;
  for (int i = 1; i <= kSteps; ++i) {
    x.dispatch(SetTrackVolume{all[3], -0.05f * static_cast<float>(i)});
    const double t0 = test::threadCpuUs();
    const size_t n = tracker.changed(x.store.current()).size();
    us += test::threadCpuUs() - t0;
    CHECK(n == 2);  // the track and its group
    (void)tracker.takePaintOnly(), (void)tracker.takeFed(), (void)tracker.takeMaster();
  }
  std::printf("a step of a fader among 30 tracks: %.1f us of the worker\n", us / kSteps);
}
