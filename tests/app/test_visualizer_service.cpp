// VS.1: the Visualizer's service (pq/app/visualizer_service.h) on the playback link: what each track's `out` is, printed
// on the song. Audio tracks hear the device's input channels (Monitor In), one steady tone each, so whose sound a print
// holds, how loud it is and at which tick it began are known. The worker's turns are run by the test (no thread) but for
// the last case. Every engine block runs under RtScope.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../support/blocks.h"
#include "../ui/thread_cpu.h"
#include "playback_fixture.h"
#include "visualizer_rig.h"
#include "pq/app/project_link.h"
#include "pq/app/visualizer_service.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/engine/source_taps.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;
using pq::app::VisualizerService;
using namespace visualizer_rig;

TEST_CASE("VS.1 service: three tracks and a group: each tone in its own print, at its ticks and level") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C");
  const TrackId g = x.group({b, c});
  x.start();
  // The default project's own tracks are there too; ours in the project's order, the group before its members.
  std::vector<TrackId> order;
  for (const views::VisualizerSource& s : x.svc->sources())
    if (s.track == a || s.track == b || s.track == c || s.track == g) order.push_back(s.track);
  CHECK(order == std::vector<TrackId>{a, g, b, c});
  CHECK(x.source(b).parent == g);
  CHECK_FALSE(x.source(g).parent.valid());
  CHECK(x.source(g).group);
  x.svc->look(true);
  x.beats(1.0);  // stopped: the inputs sound, nothing is printed
  CHECK(x.count(a, 0, 8 * kBar) == 0);
  x.link->play(2 * kPpq);
  x.beats(6.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  x.holds(a, 0, 2 * kPpq + kPpq / 4, 8 * kPpq - kPpq / 8);
  x.holds(b, 1, 2 * kPpq + kPpq / 4, 8 * kPpq - kPpq / 8);
  x.holds(c, 2, 2 * kPpq + kPpq / 4, 8 * kPpq - kPpq / 8);
  CHECK(x.at(g, 1, 3 * kPpq, 7 * kPpq) == doctest::Approx(1.0).epsilon(0.08));
  CHECK(x.at(g, 2, 3 * kPpq, 7 * kPpq) == doctest::Approx(1.0).epsilon(0.08));
  CHECK(x.all(g, 3 * kPpq, 7 * kPpq) == doctest::Approx(2.0).epsilon(0.08));
  for (const TrackId t : {a, b, c, g}) {  // all of what played, and nothing before or after
    CHECK(x.count(t, 0, 2 * kPpq) == 0);
    CHECK(x.count(t, 2 * kPpq, 8 * kPpq) == 6 * 48);
    CHECK(x.count(t, 8 * kPpq + kPpq / 24, 8 * kBar) == 0);
  }
  CHECK(x.svc->stats().lost == 0);
  CHECK(x.changes > 0);
}

TEST_CASE("VS.1 service: a track behind a latent device lines up with one without, and a Track Delay shows where it is heard") {
  Rig x;
  const TrackId a = x.tone(5, "A"), b = x.tone(5, "B"), late = x.tone(5, "Late"), early = x.tone(5, "Early");
  const DeviceId lat = test_blocks::appendAfter(x.store, a, "atom:latency");
  x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 4800.0));  // 38 columns
  x.dispatch(SetTrackDelay{late, 100.0f});
  x.dispatch(SetTrackDelay{early, -100.0f});
  x.start();
  CHECK(x.link->sourceLatency(x.slot(a)) - x.link->sourceLatency(x.slot(b)) == doctest::Approx(4800.0));
  int64_t from = INT64_MAX;
  x.level = [&](uint32_t, int64_t n) { return n >= from ? 1.0 : 0.0; };
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(0);
  from = x.time + 2 * static_cast<int64_t>(kBeat);  // beat 2 as the device hears it
  x.beats(6.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  const int64_t at = x.onset(b, 5, kPpq, 5 * kPpq);
  CHECK(std::abs(at - 2 * 48) <= 1);
  CHECK(std::abs(x.onset(a, 5, kPpq, 5 * kPpq) - at) <= 1);
  CHECK(std::abs(x.onset(late, 5, kPpq, 5 * kPpq) - at - 9.6) <= 1.1);  // 100 ms at 120 BPM: 9.6 columns
  CHECK(std::abs(x.onset(early, 5, kPpq, 5 * kPpq) - at + 9.6) <= 1.1);
}

TEST_CASE("VS.1 service: a loop prints over itself, a jump goes on where it lands, a tempo change stays on the ticks") {
  Rig x;
  const TrackId a = x.tone(3, "A");
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  SUBCASE("loop") {
    int64_t change = INT64_MAX;
    x.level = [&](uint32_t, int64_t n) { return n >= change ? 0.5 : 1.0; };
    x.link->setLoop({kPpq, 3 * kPpq, true});
    x.link->play(kPpq);
    change = x.time + 2 * static_cast<int64_t>(kBeat);  // the second pass is half as loud
    x.beats(3.0);
    x.rest();
    x.holds(a, 3, kPpq + kPpq / 4, 2 * kPpq - kPpq / 4, 0.25);  // heard again
    x.holds(a, 3, 2 * kPpq + kPpq / 4, 3 * kPpq - kPpq / 8, 1.0);  // not yet
    CHECK(x.count(a, 0, kPpq) == 0);
    CHECK(x.count(a, kPpq, 3 * kPpq) == 2 * 48);
    CHECK(x.count(a, 3 * kPpq, 8 * kBar) == 0);
  }
  SUBCASE("jump") {
    x.link->play(0);
    x.beats(2.0);
    x.link->play(8 * kPpq);
    x.beats(2.0);
    x.link->stop();
    x.beats(0.5);
    x.rest();
    x.holds(a, 3, kPpq / 4, 2 * kPpq - kPpq / 8);
    x.holds(a, 3, 8 * kPpq + kPpq / 8, 10 * kPpq - kPpq / 8);
    CHECK(x.count(a, 0, 8 * kPpq) <= 2 * 48 + 1);
    CHECK(x.count(a, 8 * kPpq, 8 * kBar) <= 2 * 48 + 1);
  }
  SUBCASE("tempo") {
    int64_t from = INT64_MAX;
    x.level = [&](uint32_t, int64_t n) { return n >= from ? 1.0 : 0.0; };
    x.link->play(0);
    x.beats(2.0);
    std::vector<TempoPoint> map = x.store.current()->timeline->tempo;
    map.at(0).bpm = 60.0;
    x.dispatch(SetTempoMap{map});
    const int64_t half = 2 * static_cast<int64_t>(kBeat);  // a beat now
    from = x.time + half;
    x.run(static_cast<uint32_t>(3 * half / kBlock));
    x.link->stop();
    x.beats(0.5);
    x.rest();
    CHECK(std::abs(x.onset(a, 3, kPpq / 2, 8 * kPpq) - 3 * 48) <= 2);
    x.holds(a, 3, 3 * kPpq + kPpq / 4, 5 * kPpq - kPpq / 8);
    CHECK(x.count(a, 0, 5 * kPpq) == 5 * 48);
    CHECK(x.count(a, 5 * kPpq + kPpq / 24, 8 * kBar) == 0);
  }
}

TEST_CASE("VS.1 service: the tail is printed when the engine falls asleep, and the first column when it plays after a long pause") {
  Rig x;
  const TrackId a = x.notes({{0, 2 * kPpq}, {4 * kPpq, 6 * kPpq}});
  x.start(5.0f);
  x.svc->look(true);
  x.beats(1.0);
  x.link->play(0);
  x.beats(2.0);
  x.link->stop();
  uint32_t blocks = 0;
  while (!x.link->engine().asleep() && ++blocks < 20000) x.block();  // nobody turns the worker meanwhile but at the end
  REQUIRE(x.link->engine().asleep());
  REQUIRE(blocks * kBlock < 0.5 * kSr);
  x.rest();
  x.soundsAllThrough(a, 0, 2 * kPpq);
  CHECK(x.count(a, 2 * kPpq + kPpq / 24, 4 * kBar) == 0);
  const uint64_t columns = x.svc->stats().columns;
  x.beats(40.0);  // a long pause: the engine sleeps through it, taps and clock with it
  CHECK(x.link->engine().asleep());
  CHECK(x.svc->stats().columns == columns);
  x.link->play(4 * kPpq);
  x.beats(2.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  x.soundsAllThrough(a, 4 * kPpq, 6 * kPpq);
  CHECK(x.svc->stats().lost == 0);
}

TEST_CASE("VS.3 service: a track asleep prints silence, from the start or after it sounded; when it sounds again it is at its place") {
  // One track sounds all the time, so the engine is awake and the units sleep one by one (AQ.8). Everything as it is
  // printed with units that never sleep.
  std::vector<uint8_t> prints[2][2];
  for (const bool sleeps : {true, false}) {
    CAPTURE(sleeps);
    Rig x;
    const TrackId on = x.tone(5, "On");
    const TrackId twice = x.notes({{0, 2 * kPpq}, {10 * kPpq, 12 * kPpq}});
    const TrackId later = x.notes({{8 * kPpq, 10 * kPpq}});  // (silent from the first block on)
    x.config = [&](LinkConfig& c) { c.idleUnits = sleeps; };
    x.start(5.0f);
    x.svc->look(true);
    const engine::ProjectProgram& units = *x.link->engine().program();
    // Units that slept in at least nine of ten blocks of the next `beats`.
    auto asleep = [&](double beats) {
      std::vector<uint64_t> was;
      for (uint32_t u = 0; u < units.numUnits(); ++u) was.push_back(units.unitStats(u).idleBlocks);
      x.beats(beats);
      int n = 0;
      for (uint32_t u = 0; u < units.numUnits(); ++u) n += static_cast<double>(units.unitStats(u).idleBlocks - was[u]) > 0.9 * beats * kBeat / kBlock ? 1 : 0;
      return n;
    };
    x.beats(1.0);
    x.link->play(0);
    x.beats(5.0);
    const int both = asleep(2.5);
    x.beats(1.0);
    const int one = asleep(1.25);  // `later` sounds
    x.beats(4.25);
    x.link->stop();
    x.beats(1.0);
    x.rest();
    if (sleeps) CHECK(both == one + 1);
    CHECK((one > 0) == sleeps);
    for (const TrackId t : {on, twice, later}) CHECK(x.count(t, 0, 14 * kPpq) == 14 * 48);
    x.soundsAllThrough(twice, 0, 2 * kPpq);
    x.soundsAllThrough(twice, 10 * kPpq, 12 * kPpq);
    x.soundsAllThrough(later, 8 * kPpq, 10 * kPpq);
    // (The lows' window hears an attack up to 64 ms early: 6.2 columns.)
    constexpr Ticks kEarly = 7 * dsp::PrintStore::kColumnTicks;
    CHECK(x.all(twice, 5 * kPpq, 10 * kPpq - kEarly) == 0.0);
    CHECK(x.all(later, 0, 8 * kPpq - kEarly) == 0.0);
    // Where a note has half its power, in columns from its start. (Not its first trace: the windows lie on one grid for all tracks, VS.12,
    // so how much of a note the two columns before it hold is as that falls, 0 ... 2 % and 5 ... 17 %. Its half does not move by 0.3 of one.)
    auto begins = [&](TrackId t, Ticks note) {
      constexpr Ticks kColumn = dsp::PrintStore::kColumnTicks;
      const double half = 0.5 * x.all(t, note + kPpq / 2, note + kPpq);
      double before = 0.0;
      for (Ticks k = note - kPpq / 8; k < note + kPpq / 2; k += kColumn) {
        const double here = x.all(t, k, k + kColumn);
        if (here >= half) return static_cast<double>(k - note) / static_cast<double>(kColumn) + 0.5 - (here - half) / (here - before);
        before = here;
      }
      return 1e9;
    };
    // (and the trace begins there: what is earlier is nothing)
    auto trace = [&](TrackId t, Ticks note) {
      double most = 0.0;
      for (int k = 3; k < 7; ++k) most = std::max(most, x.all(t, note - k * dsp::PrintStore::kColumnTicks, note - (k - 1) * dsp::PrintStore::kColumnTicks));
      return most;
    };
    CHECK(trace(later, 8 * kPpq) < 1e-3);
    CHECK(trace(twice, 10 * kPpq) < 1e-3);
    const double first = begins(later, 8 * kPpq);
    CHECK(first > -0.5);
    CHECK(first < 2.5);
    CHECK(std::fabs(begins(twice, 10 * kPpq) - first) < 0.35);
    CHECK(x.svc->stats().lost == 0);
    prints[sleeps ? 1 : 0][0] = x.bytes(twice);
    prints[sleeps ? 1 : 0][1] = x.bytes(later);
  }
  CHECK(prints[1][0] == prints[0][0]);
  CHECK(prints[1][1] == prints[0][1]);
}

TEST_CASE("VS.1 service: a print never holds another track's sound while tracks come, go and are regrouped as it plays") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C"), d = x.tone(3, "D");
  x.start();
  x.svc->look(true);
  x.link->play(0);
  x.beats(2.0);
  const uint32_t gone = x.slot(b);
  x.apply(ops::deleteTracks(*x.store.current(), std::vector<TrackId>{b}));
  const TrackId e = x.tone(4, "E");  // at once: B still sounds
  CHECK(x.slot(b) == engine::kNoSourceSlot);
  CHECK(x.slot(e) != gone);
  x.landed();
  x.beats(1.0);
  const TrackId g = x.group({c, d});  // everything before has landed: B's number is free again, and empty
  CHECK(x.slot(g) == gone);
  x.landed();
  CHECK(x.count(g, 0, 3 * kPpq) == 0);
  x.beats(1.0);
  x.apply(ops::moveTracks(*x.store.current(), std::vector<TrackId>{a}, g, d));
  x.landed();
  x.beats(1.0);
  const TrackId f = x.tone(5, "F");
  x.landed();
  x.beats(2.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  const std::pair<TrackId, uint32_t> own[] = {{a, 0}, {c, 2}, {d, 3}, {e, 4}, {f, 5}};
  for (const auto& [t, ch] : own) {
    CAPTURE(ch);
    const Ticks song = 9 * kPpq;
    CHECK(x.count(t, 0, song) > 48);
    CHECK(x.at(t, ch, 0, song) > 0.1);
    CHECK(x.all(t, 0, song) == doctest::Approx(x.at(t, ch, 0, song)).epsilon(0.03));
  }
  CHECK(x.count(f, 0, 6 * kPpq) == 0);
  // The group: its members' tones, never E's or F's.
  CHECK(x.at(g, 0, 0, 9 * kPpq) > 0.1);
  CHECK(x.at(g, 4, 0, 9 * kPpq) < 1e-4);
  CHECK(x.at(g, 5, 0, 9 * kPpq) < 1e-4);
}

TEST_CASE("VS.1 service: closed and opened while it plays, another sample rate, another project") {
  Rig x;
  const TrackId a = x.tone(3, "A");
  x.start();
  x.link->play(0);
  x.beats(1.0);  // nobody looks
  x.svc->look(true);
  x.beats(2.0);
  x.svc->look(false);
  x.beats(2.0);
  x.svc->look(true);
  x.beats(2.0);
  int64_t first = 0;
  CHECK(x.count(a, 0, kPpq, &first) == 0);
  CHECK(x.count(a, kPpq, 3 * kPpq) > 48);
  CHECK(x.count(a, 3 * kPpq + kPpq / 24, 5 * kPpq) == 0);
  CHECK(x.count(a, 5 * kPpq, 7 * kPpq) > 48);
  // The print stays while another rate is chosen; what plays then goes on at its own ticks.
  const std::vector<uint8_t> before = x.bytes(a, 6 * kPpq);
  x.link->stop();
  x.beats(0.5);
  REQUIRE(x.link->setSampleRate(96000.0).ok());
  CHECK(x.bytes(a, 6 * kPpq) == before);
  x.run(400);
  x.link->play(8 * kPpq);
  x.run(static_cast<uint32_t>(4 * kBeat / kBlock));  // two beats at 96 kHz (the tone an octave up)
  x.link->stop();
  x.run(1500);
  x.rest();
  CHECK(x.count(a, 8 * kPpq, 10 * kPpq) == 2 * 48);
  const float row = dsp::sourceRowOf(static_cast<float>(2.0 * kHz[3]));
  dsp::PrintStore::Region region;
  region.from = 8 * kPpq + kPpq / 4;
  region.to = 10 * kPpq - kPpq / 4;
  region.fLo = dsp::sourceRowHz(row - 6.0f);
  region.fHi = dsp::sourceRowHz(row + 6.0f);
  {
    const auto v = x.svc->prints().view();
    CHECK(v.energy(x.slot(a), std::span(&region, 1)) / static_cast<double>(region.to - region.from) / (kAmp * kAmp) ==
          doctest::Approx(1.0).epsilon(0.08));
  }
  // Another project: its tracks may have the same ids; none of them has a print.
  const uint32_t old = x.slot(a);
  x.store.reset(playback_fixture::unwiredDefaultProject());
  x.flush();
  x.run(200);
  for (const views::VisualizerSource& s : x.svc->sources()) {
    const auto v = x.svc->prints().view();
    for (int64_t c = 0; c < 48 * 12; ++c) REQUIRE(v.revision(s.source, c) == 0);
  }
  const auto v = x.svc->prints().view();
  for (int64_t c = 0; c < 48 * 12; ++c) REQUIRE(v.revision(old, c) == 0);
}

TEST_CASE("VS.1 service: while another project is shown, the prints take less room, none of the song is lost, and it goes on after it") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(2, "B");
  constexpr size_t kParked = 700000;
  x.options = [](VisualizerService::Options& o) { o.parkedBytes = kParked; };
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(0);
  x.beats(16.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  const auto rights = [&](double epsilon) {
    CHECK(x.count(a, 0, 4 * kBar - kPpq / 4) == 16 * 48 - 12);
    CHECK(x.count(b, 0, 4 * kBar - kPpq / 4) == 16 * 48 - 12);
    CHECK(x.at(a, 0, kPpq, 15 * kPpq) == doctest::Approx(1.0).epsilon(epsilon));
    CHECK(x.at(b, 2, kPpq, 15 * kPpq) == doctest::Approx(1.0).epsilon(epsilon));
  };
  rights(0.08);
  for (int i = 0; i < 4; ++i) (void)x.svc->prints().view();  // (looked at, at nothing: what is there was seen long ago)
  REQUIRE(x.svc->prints().bytes() > 2 * kParked);
  x.svc->park();
  CHECK_FALSE(x.svc->looking());
  (void)x.svc->work();
  CHECK(x.svc->prints().bytes() <= kParked);
  rights(0.15);
  // Shown again: it prints as before, beside what there is.
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(4 * kBar);
  x.beats(4.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  x.holds(a, 0, 4 * kBar + kPpq / 2, 5 * kBar - kPpq / 2);
  CHECK(x.svc->prints().bytes() > kParked);
  rights(0.15);
}

TEST_CASE("OPT C2: long after it was closed the prints take less room, none of the song is lost; opened again before that they are as they were") {
  static constexpr size_t kParked = 700000;
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(2, "B");
  double after = 0.0;
  SUBCASE("at once") { after = 0.0; }
  SUBCASE("much later") { after = 1e6; }
  x.options = [after](VisualizerService::Options& o) { o.parkedBytes = kParked, o.closedSeconds = after; };
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(0);
  x.beats(16.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  for (int i = 0; i < 4; ++i) (void)x.svc->prints().view();  // (looked at, at nothing: what is there was seen long ago)
  const size_t was = x.svc->prints().bytes();
  REQUIRE(was > 2 * kParked);
  x.svc->look(false);
  x.svc->look(true);  // (before the worker had a turn)
  (void)x.svc->work();
  CHECK(x.svc->prints().bytes() >= was);
  for (int i = 0; i < 4; ++i) (void)x.svc->prints().view();
  x.svc->look(false);
  (void)x.svc->work();
  (void)x.svc->work();
  if (after > 0.0) CHECK(x.svc->prints().bytes() >= was);
  else CHECK(x.svc->prints().bytes() <= kParked);
  CHECK(x.count(a, 0, 4 * kBar - kPpq / 4) == 16 * 48 - 12);
  CHECK(x.count(b, 0, 4 * kBar - kPpq / 4) == 16 * 48 - 12);
  CHECK(x.at(a, 0, kPpq, 15 * kPpq) == doctest::Approx(1.0).epsilon(0.15));
}

TEST_CASE("OPT C2: the worker's thread wakes by itself once after it was closed, for that, and then waits without a timeout") {
  static constexpr size_t kParked = 700000;
  Rig x;
  const TrackId a = x.tone(0, "A");
  x.options = [](VisualizerService::Options& o) { o.parkedBytes = kParked, o.closedSeconds = 0.3; };
  x.start(5.0f, true);
  auto until = [&](const std::function<bool()>& f) {
    for (int i = 0; i < 1000 && !f(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return f();
  };
  REQUIRE(until([&] { return x.svc->stats().parked; }));
  dsp::PrintStore& store = x.svc->prints();  // (nothing plays: the worker writes nothing to it)
  dsp::SourceColumn c;
  for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) c.power[r] = 1e-3f / static_cast<float>(1 + r % 7);
  c.frames = 512.0, c.silent = false;
  for (double beat = 0.0; beat < 64.0; beat += 1.0) store.write(x.slot(a), beat * kPpq, (beat + 1.0) * kPpq, 1, c);
  store.flush(x.slot(a));
  for (int i = 0; i < 4; ++i) (void)store.view();
  REQUIRE(store.bytes() > 2 * kParked);
  x.svc->look(true);
  x.svc->look(false);
  REQUIRE(until([&] { return store.bytes() <= kParked; }));
  REQUIRE(until([&] { return x.svc->stats().parked; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const uint64_t w = x.svc->stats().wakeups;
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  CHECK(x.svc->stats().wakeups == w);
}

namespace {

// OPT C3: one track of two notes that goes round beats 0 … 4; `tail`: Options::tailSeconds.
struct Round : Rig {
  static constexpr Ticks kLoop = 4 * kPpq;
  TrackId a;
  uint64_t transforms() const { return svc->stats().transforms; }
  void begin(double tail, const std::function<void()>& edit = {}) {
    a = notes({{0, kPpq}, {2 * kPpq, 3 * kPpq}});
    std::vector<TrackId> others;
    for (const TrackPtr& t : store.current()->tracks)
      if (t->id != a) others.push_back(t->id);
    for (const TrackId t : others) dispatch(RemoveTrack{t});
    if (edit) edit();
    options = [tail](VisualizerService::Options& o) { o.tailSeconds = tail; };
    start();
    svc->look(true);
    link->setLoop({0, kLoop, true});
    beats(0.5);
    link->play(0);
  }
  uint32_t why() {
    for (const ProjectLink::TrackAwake& t : link->readTrackAwake())
      if (t.track == a) return t.why;
    FAIL("the track is not told");
    return ~0u;
  }
};

}  // namespace

TEST_CASE("OPT C3: a loop that is proven to sound the same is analysed twice: passes 3 and 4 analyse nothing, and the picture stays that of pass 2") {
  Round x;
  x.begin(0.0);
  x.beats(4.0 + 3.75);
  REQUIRE(x.why() == 0u);
  const double second[] = {x.all(x.a, kPpq / 4, kPpq * 3 / 4), x.all(x.a, 9 * kPpq / 4, 11 * kPpq / 4)};
  REQUIRE(second[0] > 0.0);
  REQUIRE(second[1] > 0.0);
  x.beats(1.25);  // (into pass 3: the last windows of pass 2 are through)
  CHECK(x.svc->stats().standing >= 1);
  const uint64_t was = x.transforms(), columns = x.svc->stats().columns;
  const uint32_t stamp = x.svc->prints().stamp();
  const std::vector<uint8_t> bytes = x.bytes(x.a);
  for (int i = 0; i < 24; ++i) {  // pass 3 and 4
    x.beats(0.25);
    // Where the song is: what lies behind it counts as heard, as if it were printed.
    const double at = static_cast<double>(x.svc->prints().view(false).head(x.slot(x.a))) / 48.0, now = std::fmod(1.0 + 0.25 * (i + 1), 4.0);
    CAPTURE(i);
    CHECK(std::fabs(std::remainder(now - at, 4.0)) < 0.5);
  }
  CHECK(x.transforms() == was);
  CHECK(x.svc->stats().columns == columns);
  CHECK(x.svc->prints().stamp() == stamp);  // (a picture has nothing to take over)
  CHECK(x.bytes(x.a) == bytes);
  CHECK(x.all(x.a, kPpq / 4, kPpq * 3 / 4) == doctest::Approx(second[0]).epsilon(0.05));
  CHECK(x.all(x.a, 9 * kPpq / 4, 11 * kPpq / 4) == doctest::Approx(second[1]).epsilon(0.05));
  // Somebody looks at its newest column: it is analysed again.
  (void)x.svc->newest(x.slot(x.a));
  x.beats(1.0);
  (void)x.svc->newest(x.slot(x.a));
  x.beats(0.5);  // (in the first note)
  CHECK(x.transforms() > was);
  CHECK(x.svc->newest(x.slot(x.a)) != nullptr);
}

TEST_CASE("OPT C3: what is analysed again when the loop is left, moved, or the song is played from elsewhere") {
  Round x;
  x.begin(0.0);
  x.beats(4.0 + 4.0 + 1.0);
  REQUIRE(x.svc->stats().standing >= 1);
  const uint64_t was = x.transforms();
  SUBCASE("left") { x.link->setLoop({0, Round::kLoop, false}); }
  SUBCASE("another end") { x.link->setLoop({0, 3 * kPpq, true}); }
  SUBCASE("a jump in it") { x.link->play(2 * kPpq); }
  x.beats(2.0);
  CHECK(x.svc->stats().standing == 0);
  CHECK(x.transforms() > was);
}

TEST_CASE("OPT C3: a loop with noise in it is analysed and printed in every pass") {
  Round x;
  x.begin(0.0, [&] {
    const DeviceId noise = x.store.ids().device();
    x.dispatch(AddDevice{x.a, makeDevice(noise, "atom:noise", DeviceKind::AudioEffect), kAppend});
    Wire w;
    w.id = x.store.ids().wire();
    w.from = noise;
    w.mixer = x.a;
    x.dispatch(AddWire{w});
  });
  x.beats(4.0 + 4.0 + 1.0);
  REQUIRE((x.why() & (1u << static_cast<uint32_t>(app::StayLive::Noise))) != 0);
  uint64_t was = x.transforms();
  std::vector<uint8_t> bytes = x.bytes(x.a);
  uint64_t least = UINT64_MAX;
  for (int pass = 3; pass < 7; ++pass) {
    CAPTURE(pass);
    x.beats(4.0);
    CHECK(x.svc->stats().standing == 0);
    least = std::min(least, x.transforms() - was);
    was = x.transforms();
    std::vector<uint8_t> now = x.bytes(x.a);
    CHECK(now != bytes);
    bytes = std::move(now);
  }
  CHECK(least > 180);  // (two seconds of it, 94 columns a second)
}

TEST_CASE("OPT C3: an edit in pass 4 is seen in pass 4, and once two whole passes of it are printed they stand") {
  Round x;
  x.begin(0.0);
  x.beats(3.0 * 4.0 + 0.5);
  REQUIRE(x.svc->stats().standing >= 1);
  const double before = x.all(x.a, 9 * kPpq / 4, 11 * kPpq / 4);
  REQUIRE(before > 0.0);
  x.dispatch(SetTrackVolume{x.a, -12.0f});
  x.landed();
  x.beats(3.0);  // beat 3.75 of pass 4
  CHECK(x.svc->stats().standing == 0);
  CHECK(x.printedAt(x.a, 5 * kPpq / 2) >= x.revision(x.a));
  CHECK(x.all(x.a, 9 * kPpq / 4, 11 * kPpq / 4) / before == doctest::Approx(0.063).epsilon(0.1));
  x.beats(0.25 + 4.0 + 3.5);  // pass 6
  CHECK(x.svc->stats().standing == 0);
  x.beats(0.5 + 1.0);  // pass 7
  CHECK(x.svc->stats().standing >= 1);
  CHECK(x.svc->prints().view().printed(x.slot(x.a), 0, Round::kLoop, x.revision(x.a)));
}

TEST_CASE("OPT C3: no pass stands before what rang on had the time to fade") {
  Round x;
  x.begin(5.0);  // a pass is 2 s: the first one that begins later than that is the fourth
  x.beats(4.0 * 4.0 - 0.25);
  CHECK(x.svc->stats().standing == 0);
  x.beats(0.25 + 1.0);
  CHECK(x.svc->stats().standing >= 1);
}

TEST_CASE("VS.1 service: closed while it plays, what was printed there before stays whole") {
  Rig x;
  const TrackId a = x.tone(0, "A");
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(0);
  x.beats(4.0);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  auto whole = [&] {
    for (Ticks k = kPpq / 4; k < 4 * kPpq - kPpq / 8; k += dsp::PrintStore::kColumnTicks) {
      CAPTURE(static_cast<double>(k) / kPpq);
      CHECK(x.at(a, 0, k, k + dsp::PrintStore::kColumnTicks) == doctest::Approx(1.0).epsilon(0.1));
    }
  };
  whole();
  x.link->play(0);
  x.beats(2.0);
  x.block();  // (not read yet: without its thread the worker takes a turn without news for the end)
  SUBCASE("the window") {
    x.svc->look(false);
  }
  SUBCASE("the window, and opened again at once") {
    x.svc->look(false);
    x.svc->look(true);
  }
  x.beats(0.01);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  whole();
}

TEST_CASE("VS.1 service: solo changes no other print; a mute prints silence") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C");
  const TrackId g = x.group({b, c});
  auto rt = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Return, {}, "R");
  x.apply(rt);
  const TrackId ret = rt->tracks.at(0);
  playback_fixture::wireSeries(x.store);
  x.dispatch(SetSendLevel{a, ret, 0.0f});
  x.dispatch(SetSendLevel{b, ret, 0.0f});
  x.start();
  CHECK(x.source(ret).sounds);
  x.svc->look(true);
  x.beats(0.5);
  auto song = [&] {
    x.link->play(0);
    x.beats(4.0);
    x.link->stop();
    x.beats(1.0);
    x.rest();
  };
  song();
  x.holds(a, 0, kPpq / 4, 4 * kPpq - kPpq / 8);
  CHECK(x.at(ret, 0, kPpq, 3 * kPpq) > 0.1);
  const std::vector<TrackId> every = {a, b, c, g, ret};
  auto prints = [&] {
    std::vector<std::vector<uint8_t>> out;
    for (const TrackId t : every) out.push_back(x.bytes(t));
    return out;
  };
  auto revisions = [&] {
    std::vector<uint32_t> out;
    for (const TrackId t : every) out.push_back(x.revision(t));
    return out;
  };
  const auto printed = prints();
  const auto revs = revisions();
  // The inputs are half as loud now: whatever is printed shows.
  x.level = [](uint32_t, int64_t) { return 0.5; };
  std::unique_ptr<views::ViewContext> ctx;  // VS.19: with one the track is only listened to
  auto soloed = [&](TrackId t, const std::vector<TrackId>& expected) {
    CAPTURE(t.value);
    const auto solo = [&](bool on) {
      if (ctx != nullptr) ctx->listen(on ? std::optional(std::vector<TrackId>{t}) : std::nullopt);
      else x.dispatch(SetTrackSolo{t, on});
    };
    solo(true);
    x.beats(0.5);
    x.link->play(0);
    x.beats(2.0);
    solo(false);  // while it plays
    x.link->stop();
    x.beats(1.0);
    x.rest();
    const auto now = prints();
    for (size_t i = 0; i < every.size(); ++i) {
      const bool may = std::find(expected.begin(), expected.end(), every[i]) != expected.end();
      CAPTURE(i);
      CHECK((now[i] != printed[i]) == may);
    }
    CHECK(revisions() == revs);
    // Back to the first print.
    x.level = [](uint32_t, int64_t) { return 1.0; };
    x.beats(0.5);
    song();
    x.level = [](uint32_t, int64_t) { return 0.5; };
    x.beats(0.5);
  };
  SUBCASE("a track") {
    soloed(a, {a});
    CHECK(x.at(a, 0, kPpq, 2 * kPpq) == doctest::Approx(1.0).epsilon(0.08));
  }
  SUBCASE("a member of a group") { soloed(b, {b}); }
  SUBCASE("a group") { soloed(g, {g, b, c}); }
  SUBCASE("a return") { soloed(ret, {ret}); }
  const auto listened = [&](TrackId t, const std::vector<TrackId>& expected) {
    ctx = std::make_unique<views::ViewContext>(*x.link);
    ctx->store().reset(x.store.current());
    x.link->attach(*ctx);
    soloed(t, expected);
    x.link->detach();
  };
  SUBCASE("a track that is only listened to") { listened(a, {a}); }
  SUBCASE("a group that is only listened to") { listened(g, {g, b, c}); }
  SUBCASE("toggled while it plays: a few columns less, none of them silent") {
    x.level = [](uint32_t, int64_t) { return 1.0; };
    x.link->play(8 * kPpq);
    x.beats(2.0);
    x.dispatch(SetTrackSolo{a, true});
    x.beats(2.0);
    x.dispatch(SetTrackSolo{a, false});
    x.beats(2.0);
    x.link->stop();
    x.beats(1.0);
    x.rest();
    CHECK(x.count(a, 8 * kPpq, 14 * kPpq) == 6 * 48);
    const int64_t n = x.count(c, 8 * kPpq, 14 * kPpq);
    CHECK(n < 4 * 48);
    CHECK(n > 3 * 48);
    for (Ticks k = 8 * kPpq; k < 14 * kPpq; k += dsp::PrintStore::kColumnTicks)
      if (k > 8 * kPpq + kPpq / 8 && k < 14 * kPpq - kPpq / 8 && x.printedAt(c, k) != 0)
        REQUIRE(x.at(c, 2, k, k + dsp::PrintStore::kColumnTicks) > 0.8);
  }
  SUBCASE("a mute is a decision: silence, at a new revision") {
    x.dispatch(SetTrackMute{b, true});
    x.beats(0.5);
    const uint32_t muted = x.source(b).paint->back().revision;
    CHECK(muted > revs[1]);
    CHECK(x.revision(b) == revs[1]);  // (VS.34: turned down to nothing, what was printed is right)
    CHECK(x.revision(g) > revs[3]);
    CHECK(x.revision(ret) > revs[4]);
    CHECK(x.revision(a) == revs[0]);
    CHECK(x.revision(c) == revs[2]);
    song();
    CHECK(x.all(b, 0, 4 * kPpq) == 0.0);
    CHECK(x.printedAt(b, 2 * kPpq) == muted);
    CHECK(x.at(c, 2, kPpq, 3 * kPpq) == doctest::Approx(0.25).epsilon(0.08));
  }
}

TEST_CASE("VS.2 service: what the worker comes too late for keeps its old print, and is printed again after it") {
  Rig x;
  const TrackId a = x.tone(3, "A");
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  auto song = [&](bool late) {
    x.link->play(0);
    x.beats(2.0);
    if (late)  // 1.5 s without a turn: more than twice what a ring holds
      for (uint32_t k = 0; k < static_cast<uint32_t>(3.0 * kBeat / kBlock); ++k) x.block();
    x.beats(late ? 3.0 : 6.0);
    x.link->stop();
    x.beats(1.0);
    x.rest();
  };
  song(false);
  REQUIRE(x.svc->stats().lost == 0);
  const uint32_t revision = x.printedAt(a, 3 * kPpq);
  CHECK(revision == x.revision(a));
  x.level = [](uint32_t, int64_t) { return 0.5; };  // whatever is printed anew shows
  x.beats(0.5);
  song(true);
  const double lost = static_cast<double>(x.svc->stats().lost) / kBeat;  // beats
  CHECK(lost > 1.0);
  CHECK(lost < 2.0);
  CHECK(x.count(a, 0, 8 * kPpq) == 8 * 48);
  // Every column is whole: the first pass's or the second's, never one with a part of the gap in it.
  int64_t kept = 0, first = -1, last = -1;
  for (int64_t c = 2; c < 8 * 48 - 2; ++c) {
    CAPTURE(c);
    const Ticks k = c * dsp::PrintStore::kColumnTicks;
    const double power = x.at(a, 3, k, k + dsp::PrintStore::kColumnTicks);
    REQUIRE(x.printedAt(a, k) == revision);
    if (power < 0.5) {
      REQUIRE(power == doctest::Approx(0.25).epsilon(0.1));
      continue;
    }
    REQUIRE(power == doctest::Approx(1.0).epsilon(0.1));
    if (first < 0) first = c;
    last = c;
    ++kept;
  }
  // One stretch: the lost frames and a window's reach (64 ms: 6 columns) on both sides.
  CHECK(last - first + 1 == kept);
  CHECK(std::abs(static_cast<double>(kept) - (lost * 48.0 + 12.4)) < 4.0);
  CHECK(std::abs(static_cast<double>(first) - (2.0 * 48.0 - 6.2)) < 4.0);
  CHECK(x.revision(a) == revision);
}

TEST_CASE("VS.2 service: the newest column is what sounds now, silence is none, and what was there before a pause is not new") {
  Rig x;
  const TrackId a = x.tone(3, "A");
  x.start();
  const uint32_t slot = x.slot(a);
  CHECK(x.svc->newest(slot) == nullptr);  // nobody looks
  x.svc->look(true);
  x.link->play(0);
  x.beats(0.5);
  CHECK(x.svc->newest(slot) == nullptr);  // it was not asked for until now
  auto power = [&](const dsp::SourceColumn& c) {
    double sum = 0.0;
    for (const float p : c.power) sum += static_cast<double>(p);
    return sum / (kAmp * kAmp);
  };
  x.beats(0.1);
  const dsp::SourceColumn* c = x.svc->newest(slot);
  REQUIRE(c != nullptr);
  CHECK(power(*c) == doctest::Approx(1.0).epsilon(0.1));
  const double centre = c->centre;
  x.beats(0.1);
  c = x.svc->newest(slot);
  REQUIRE(c != nullptr);
  CHECK(c->centre > centre);
  CHECK(x.svc->newest(slot + 1000) == nullptr);
  x.level = [](uint32_t, int64_t) { return 0.0; };
  x.beats(0.5);
  CHECK(x.svc->newest(slot) == nullptr);
  x.level = [](uint32_t, int64_t) { return 1.0; };
  x.beats(0.5);
  REQUIRE(x.svc->newest(slot) != nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(1050));  // the pane was hidden
  x.beats(0.5);
  CHECK(x.svc->newest(slot) == nullptr);
  x.beats(0.1);
  CHECK(x.svc->newest(slot) != nullptr);
}

TEST_CASE("VS.1 service: the worker's thread waits without a timeout while nothing plays") {
  Rig x;
  const TrackId a = x.notes({{0, 2 * kPpq}});
  x.start(5.0f, true);
  auto nap = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
  auto until = [&](const std::function<bool()>& f) {
    for (int i = 0; i < 400 && !f(); ++i) {
      (void)x.link->playhead();
      nap(5);
    }
    return f();
  };
  // `b` beats in real time ÷ 4: the worker keeps up with the rings.
  auto play = [&](double b) {
    const auto n = static_cast<uint32_t>(std::lround(b * kBeat / kBlock));
    for (uint32_t k = 0; k < n; ++k) {
      x.block();
      if (k % 12 == 11) {
        (void)x.link->playhead();
        nap(4);
      }
    }
  };
  auto still = [&] {
    for (int k = 0; k < 10; ++k) {  // (what the last edit or stop left to do)
      const bool parked = until([&] { return x.svc->stats().parked; });
      CAPTURE(k);
      CAPTURE(x.link->editsLanded());
      CAPTURE(x.link->engine().asleep());
      CAPTURE(x.link->engine().program()->topologyPending());
      CAPTURE(x.link->engine().program()->queued(0));
      CAPTURE(x.svc->stats().wakeups);
      CAPTURE(x.svc->stats().compared);
      REQUIRE(parked);
      nap(10);
    }
    const uint64_t w = x.svc->stats().wakeups;
    for (int k = 0; k < 20; ++k) {
      nap(20);
      (void)x.link->playhead();
    }
    CHECK(x.svc->stats().wakeups == w);
  };
  still();  // closed
  x.svc->look(true);
  play(1.0);
  REQUIRE(x.link->engine().asleep());
  still();  // open, stopped
  x.link->play(0);
  play(2.0);
  x.link->stop();
  play(1.0);
  REQUIRE(x.link->engine().asleep());
  still();
  x.soundsAllThrough(a, 0, 2 * kPpq);
  CHECK(x.svc->stats().lost == 0);
  x.svc->look(false);
  still();
}

TEST_CASE("VS.1 revisions: an edit outdates the tracks that sound different at their out, and no others") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C");
  const TrackId g = x.group({b, c});
  auto rt = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Return, {}, "R");
  x.apply(rt);
  const TrackId ret = rt->tracks.at(0);
  const TrackId m = x.store.ids().track(), quiet = x.store.ids().track();
  for (const auto& [id, name] : {std::pair{m, "M"}, std::pair{quiet, "Q"}}) {
    const Batch made = playback_fixture::midiWithInstrument(x.store.ids(), id, name);
    x.dispatch(made);
  }
  playback_fixture::wireSeries(x.store);
  x.dispatch(SetSendLevel{a, ret, 0.0f});
  x.dispatch(SetSendLevel{b, ret, -6.0f});
  const ClipPtr clip = playback_fixture::clip(x.store.ids(), 0, 4 * kPpq, {playback_fixture::note(x.store.ids(), 0, kPpq, 4)}, "riff");
  x.dispatch(AddClip{m, clip, nullptr, {}});
  const DeviceId onA = test_blocks::appendAfter(x.store, a, "atom:latency");
  const DeviceId onG = test_blocks::appendAfter(x.store, g, "atom:latency");
  const DeviceId onRet = test_blocks::appendAfter(x.store, ret, "atom:latency");
  const DeviceId onC = test_blocks::appendAfter(x.store, c, "atom:sub");

  app::RevisionTracker tracker;
  CHECK(tracker.changed(x.store.current()).empty());
  const std::pair<TrackId, const char*> names[] = {{a, "a"}, {b, "b"}, {c, "c"}, {g, "g"}, {ret, "ret"}, {m, "m"}, {quiet, "quiet"}};
  auto outdated = [&](std::span<const DeviceId> plugins = {}) {
    std::string s;
    for (const uint32_t id : tracker.changed(x.store.current(), plugins))
      for (const auto& [t, n] : names)
        if (t.value == id) s += std::string(s.empty() ? "" : " ") + n;
    return s;
  };
  auto after = [&](const Command& cmd) {
    x.dispatch(cmd);
    return outdated();
  };
  // Nothing anybody hears.
  CHECK(after(RenameTrack{a, "Another"}) == "");
  CHECK(after(SetTrackColour{b, Colour{0x112233}}) == "");
  CHECK(after(RenameTrack{g, "Bus"}) == "");
  CHECK(after(SetTrackSolo{a, true}) == "");
  CHECK(after(SetTrackSolo{a, false}) == "");
  CHECK(after(SetLoop{LoopRegion{0, 4 * kPpq, true}}) == "");
  // Mixers.
  CHECK(after(SetTrackVolume{m, -6.0f}) == "m");
  CHECK(after(SetTrackVolume{a, -6.0f}) == "a ret");
  CHECK(after(SetTrackPan{c, 0.5f}) == "c g");
  CHECK(after(SetTrackVolume{b, -3.0f}) == "b g ret");
  CHECK(after(SetTrackVolume{g, -3.0f}) == "g");
  CHECK(after(SetTrackMute{b, true}) == "b g ret");
  CHECK(after(SetTrackMute{b, false}) == "b g ret");
  CHECK(after(SetTrackVolume{ret, -1.0f}) == "ret");
  CHECK(after(SetTrackDelay{quiet, 10.0f}) == "quiet");
  // A send: what the return hears, not the track.
  CHECK(after(SetSendLevel{a, ret, -12.0f}) == "ret");
  // Blocks: a track's, a group's, a return's.
  CHECK(after(SetDeviceSetting{onA, "frames", 100.0}) == "a ret");
  CHECK(after(SetDeviceSetting{onG, "frames", 100.0}) == "g");
  CHECK(after(SetDeviceSetting{onRet, "frames", 100.0}) == "ret");
  // Notes, clips, lanes.
  CHECK(after(AddNotes{{m, clip->id}, {playback_fixture::note(x.store.ids(), kPpq, kPpq, 7)}}) == "m");
  auto lane = std::make_shared<AutomationLane>();
  lane->id = x.store.ids().lane();
  lane->param = ParamRef::track(ParamKind::TrackVolume, c);
  CHECK(after(AddAutomationLane{c, lane}) == "c g");
  // A cable: A is heard by a block of C from now on, then every edit of A's blocks is C's (and its group's), A's fader
  // is not (a cable carries what is before it).
  Wire w;
  w.id = x.store.ids().wire();
  w.from = onA;
  w.to = onC;
  w.param = "b";
  CHECK(after(AddWire{w}) == "c g");
  CHECK(after(SetDeviceSetting{onA, "frames", 50.0}) == "a c g ret");
  CHECK(after(SetTrackVolume{a, 0.0f}) == "a ret");
  // A plugin's own state, which the document does not show.
  CHECK(outdated(std::vector<DeviceId>{onA}) == "a c g ret");
  CHECK(outdated() == "");
  // Routing: B leaves the group.
  x.apply(ops::moveTracks(*x.store.current(), std::vector<TrackId>{b}, {}, {}));
  CHECK(outdated() == "g");
  CHECK(after(SetTrackVolume{b, 0.0f}) == "b ret");
  // Grouping a track changes nothing it plays; what the group does, it does to the group.
  const TrackId h = x.group({m});
  CHECK(outdated() == "");
  CHECK(after(SetTrackMute{h, true}) == "");
  CHECK(after(SetTrackActive{h, false}) == "m");
  CHECK(after(SetTrackActive{h, true}) == "m");
  // The steps of a drag that nobody compared: one change.
  for (int i = 0; i < 20; ++i) x.dispatch(SetTrackVolume{b, -0.1f * static_cast<float>(i + 1)});
  CHECK(outdated() == "b ret");
  // The tempo: everything that plays falls on other ticks.
  std::vector<TempoPoint> map = x.store.current()->timeline->tempo;
  map.at(0).bpm = 90.0;
  CHECK(after(SetTempoMap{map}) == "a b c g ret m quiet");
}

TEST_CASE("VS.14 revisions: who hears a track is outdated when the cable goes or comes, also one that a Send X or Return X stands for") {
  Rig x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C");
  auto made = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Audio, {}, "S");
  x.apply(made);
  const TrackId s = made->tracks.at(0);  // (hears nobody yet)
  TrackId rets[2];
  for (TrackId& r : rets) {
    auto rt = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Return, {}, "R");
    x.apply(rt);
    r = rt->tracks.at(0);
  }
  playback_fixture::wireSeries(x.store);
  x.dispatch(SetTrackMonitor{s, MonitorMode::In});
  const DeviceId onA = test_blocks::appendAfter(x.store, a, "atom:latency");
  auto bus = [&](TrackId t, std::string_view patch, TrackId r) {
    const DeviceId d = test_blocks::appendAfter(x.store, t, std::string(patch));
    x.dispatch(SetDeviceSetting{d, std::string(kBusSetting), static_cast<double>(r.value)});
    return d;
  };
  app::RevisionTracker tracker;
  auto outdated = [&] {
    std::string out;
    const std::pair<TrackId, const char*> names[] = {{a, "a"}, {b, "b"}, {c, "c"}, {s, "s"}, {rets[0], "r1"}, {rets[1], "r2"}};
    for (const uint32_t id : tracker.changed(x.store.current()))
      for (const auto& [t, n] : names)
        if (t.value == id) out += std::string(out.empty() ? "" : " ") + n;
    return out;
  };
  auto after = [&](const Command& cmd) {
    x.dispatch(cmd);
    return outdated();
  };
  SUBCASE("Send X") {
    const DeviceId send = bus(a, kBusSendDevice, rets[0]);
    CHECK(outdated() == "");  // (the first call)
    CHECK(after(SetDeviceSetting{onA, "frames", 100.0}) == "a r1");
    CHECK(after(SetTrackVolume{a, -6.0f}) == "a");  // (it is before the mixer)
    CHECK(after(SetDeviceSetting{send, std::string(kBusSetting), static_cast<double>(rets[1].value)}) == "a r1 r2");
    CHECK(after(SetDeviceActive{send, false}) == "a r2");
    CHECK(after(SetDeviceSetting{onA, "frames", 50.0}) == "a");
    CHECK(after(SetDeviceActive{send, true}) == "a r2");
    // One more on another track; each goes.
    (void)bus(b, kBusSendDevice, rets[1]);
    CHECK(outdated() == "b r2");
    x.apply(ops::deleteDevices(*x.store.current(), std::vector<DeviceId>{send}));
    CHECK(outdated() == "a r2");
    CHECK(after(RemoveTrack{b}) == "r2");
  }
  SUBCASE("Return X") {
    (void)bus(a, kBusSendDevice, rets[0]);
    (void)bus(b, kBusReturnDevice, rets[0]);
    (void)outdated();
    CHECK(after(SetDeviceSetting{onA, "frames", 100.0}) == "a b r1");
    CHECK(after(SetTrackActive{rets[0], false}) == "b r1");
    CHECK(after(SetTrackActive{rets[0], true}) == "b r1");
    CHECK(after(RemoveTrack{rets[0]}) == "b");
  }
  SUBCASE("Audio In") {
    (void)bus(s, kBusSendDevice, rets[0]);
    (void)outdated();
    Wire w;
    w.id = x.store.ids().wire();
    w.mixerOut = a;
    w.recordInput = s;
    CHECK(after(AddWire{w}) == "s r1");
    CHECK(after(SetTrackVolume{a, -6.0f}) == "a s r1");
    CHECK(after(SetTrackMonitor{s, MonitorMode::Off}) == "s r1");
    CHECK(after(SetTrackVolume{a, 0.0f}) == "a");  // (S only records it)
    CHECK(after(RemoveWire{w.id}) == "");
    CHECK(after(AddWire{w}) == "");
    CHECK(after(SetTrackMonitor{s, MonitorMode::In}) == "s r1");
    CHECK(after(RemoveWire{w.id}) == "s r1");
  }
}

TEST_CASE("VS.14 service: a soloed track that hears another one after its mixer keeps its print") {
  Rig x;
  const TrackId a = x.tone(0, "A");
  auto made = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Audio, {}, "S");
  x.apply(made);
  const TrackId s = made->tracks.at(0);
  playback_fixture::wireSeries(x.store);
  x.dispatch(SetTrackMonitor{s, MonitorMode::In});
  Wire w;
  w.id = x.store.ids().wire();
  w.mixerOut = a;
  w.recordInput = s;
  x.dispatch(AddWire{w});
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  auto play = [&] {
    x.link->play(0);
    x.beats(2.0);
    x.link->stop();
    x.beats(1.0);
    x.rest();
  };
  play();
  CHECK(x.at(s, 0, kPpq / 4, 2 * kPpq - kPpq / 8) > 0.5);
  const auto printed = x.bytes(s);
  x.dispatch(SetTrackSolo{s, true});  // A is silent for it now
  x.beats(0.5);
  play();
  CHECK(x.bytes(s) == printed);
}

TEST_CASE("VS.1 service: a column carries the revision of what played, not of what the document already says") {
  Rig x;
  const TrackId a = x.tone(3, "A"), b = x.tone(4, "B");
  const DeviceId lat = test_blocks::appendAfter(x.store, b, "atom:latency");
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  const uint32_t r0 = x.revision(a), b0 = x.revision(b);
  x.link->play(0);
  x.beats(2.0);
  x.dispatch(SetTrackVolume{a, -20.0f});
  x.beats(0.5);
  const uint32_t r1 = x.source(a).paint->back().revision;
  CHECK(r1 == r0 + 1);
  CHECK(x.revision(a) == r0);  // (VS.34: what was printed louder is right all the same, turned down)
  CHECK(x.revision(b) == b0);
  x.beats(1.5);
  // A compile that has not happened yet: B plays as before, printed as before.
  x.dispatch(SetDeviceSetting{lat, "frames", 480.0});
  CHECK_FALSE(x.link->editsLanded());
  x.beats(2.0);
  const uint32_t b1 = x.revision(b);
  CHECK(b1 == b0 + 1);
  x.flush();
  x.beats(2.0);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  // VS.34: while the fader glides, what is heard is neither the one nor the other, nor is a column whose window reaches into that: loose,
  // from a window before the edit to a window after it is known to play (a few turns of the worker, and what a glide may take).
  const dsp::SourceKernel kernel(kSr);
  const auto ticks = [](double frames) { return static_cast<Ticks>(std::ceil(frames / kBeat * static_cast<double>(kPpq))); };
  const double window = kernel.newestDelayFrames() + kernel.hopFrames();
  const Ticks from = 2 * kPpq - ticks(window), to = 2 * kPpq + ticks(3.0 * 16.0 * kBlock + VisualizerService::kSettleSeconds * kSr + window);
  size_t old = 0, loose = 0, now = 0;
  for (Ticks k = kPpq / 4; k < 8 * kPpq - kPpq / 8; k += dsp::PrintStore::kColumnTicks) {
    const uint32_t r = x.printedAt(a, k);
    const double p = x.at(a, 3, k, k + dsp::PrintStore::kColumnTicks);
    CAPTURE(static_cast<double>(k) / kPpq);
    if (r == VisualizerService::kLooseRevision) {
      REQUIRE(k >= from);
      REQUIRE(k < to);
      REQUIRE(now == 0u);
      ++loose;
    } else if (r == r0) {
      REQUIRE(loose + now == 0u);
      REQUIRE(p > 0.8);  // the sound before the edit, all of it
      ++old;
    } else {
      REQUIRE(r == r1);
      REQUIRE(p < 0.02);  // −20 dB: the edited sound, never the one before
      ++now;
    }
  }
  // Of these before the edit: the window reaches 3102 frames (64.6 ms) ahead and a column is half a hop wide on either side, 3358 frames in
  // all, of which 500 are a grid column here: 6.7. So 6 or 7 of them hold some of the edit, by where the hops lie.
  const size_t before = 2 * 48 - 12 - old;  // (the first one looked at is number 12; there is none that is neither)
  MESSAGE(old << " columns from before the edit, " << loose << " loose ones, " << before << " of them before it, " << now << " from after it");
  CHECK(before >= 6);
  CHECK(before <= 7);
  CHECK(loose > 0u);
  CHECK(now > 48 * 5);
  CHECK(x.printedAt(b, 5 * kPpq) == b0);
  CHECK(x.printedAt(b, 7 * kPpq) == b1);
  // The device's edit was not one of A.
  CHECK(x.source(a).paint->back().revision == r1);
}

TEST_CASE("VS.1 service: an edit that waits for its JIT image is printed as before until it plays") {
  struct Gate {  // JIT builds wait here while it is shut
    std::mutex m;
    std::condition_variable cv;
    bool open = true;
    static void wait(void* self) {
      Gate& g = *static_cast<Gate*>(self);
      std::unique_lock lock(g.m);
      g.cv.wait(lock, [&] { return g.open; });
    }
    void set(bool on) {
      {
        std::lock_guard lock(m);
        open = on;
      }
      cv.notify_all();
    }
  };
  Gate gate;  // (outlives the link)
  Rig x;
  x.config = [&](LinkConfig& c) {
    c.jit = true;
    c.interpretBudget = 1e-9f;  // every unit counts as heavy: an edit keeps the old JIT image playing until its own is built
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = &gate;
  };
  const TrackId a = x.tone(3, "A");
  const DeviceId lat = test_blocks::appendAfter(x.store, a, "atom:latency");
  x.start();
  x.svc->look(true);
  REQUIRE(x.link->waitForJit(120.0));
  x.beats(0.5);
  const uint32_t r0 = x.revision(a);
  x.link->play(0);
  x.beats(1.0);
  gate.set(false);
  const uint64_t held = x.link->stats().heldForJit;
  x.dispatch(SetDeviceSetting{lat, "frames", 480.0});
  x.flush();
  const bool waits = x.link->stats().heldForJit > held;
  x.beats(4.0);  // the sound from before the edit
  const bool landed = x.link->editsLanded();
  const uint32_t r1 = x.revision(a);
  gate.set(true);  // (before a check can end the case: the link waits for its JIT thread)
  REQUIRE(waits);
  CHECK_FALSE(landed);
  CHECK(r1 > r0);
  REQUIRE(x.link->waitForJit(120.0));
  x.beats(3.0);
  CHECK(x.link->editsLanded());
  x.link->stop();
  x.beats(0.5);
  x.rest();
  CHECK(x.printedAt(a, 2 * kPpq) == r0);
  CHECK(x.printedAt(a, 4 * kPpq + kPpq / 2) == r0);
  CHECK(x.printedAt(a, 7 * kPpq) == r1);
}

TEST_CASE("VS.2 service: an edit whose JIT image takes long lands without another edit, with nothing playing") {
  struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool open = true;
    static void wait(void* self) {
      Gate& g = *static_cast<Gate*>(self);
      std::unique_lock lock(g.m);
      g.cv.wait(lock, [&] { return g.open; });
    }
    void set(bool on) {
      {
        std::lock_guard lock(m);
        open = on;
      }
      cv.notify_all();
    }
  };
  Gate gate;  // (outlives the link)
  std::mutex mutex;
  std::vector<std::function<void()>> posted;  // for this thread, the UI's
  std::atomic<uint32_t> posts{0};
  Rig x;
  x.config = [&](LinkConfig& c) {
    c.jit = true;
    c.interpretBudget = 1e-9f;
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = &gate;
  };
  x.options = [&](VisualizerService::Options& o) {
    o.landSeconds = 0.3;
    o.post = [&](std::function<void()> f) {
      std::lock_guard lock(mutex);
      posted.push_back(std::move(f));
      ++posts;
    };
  };
  const TrackId a = x.notes({{0, kPpq}});
  const DeviceId lat = test_blocks::appendAfter(x.store, a, "atom:latency");
  x.start(5.0f, true);
  // The app's loop for a while: what was posted, and the audio (asleep most of the time). Nobody reads the playhead.
  auto idle = [&](int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
      std::vector<std::function<void()>> now;
      {
        std::lock_guard lock(mutex);
        now.swap(posted);
      }
      for (const auto& f : now) f();
      x.block();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  x.svc->look(true);
  const bool ready = x.link->waitForJit(120.0);
  idle(400);
  gate.set(false);
  const uint64_t held = x.link->stats().heldForJit;
  x.dispatch(SetDeviceSetting{lat, "frames", 480.0});
  x.flush();
  const bool waits = x.link->stats().heldForJit > held;
  idle(500);  // past the time it is asked after at every turn
  const bool early = x.link->editsLanded();
  const uint32_t before = posts;
  idle(500);
  const uint32_t slow = posts - before;
  gate.set(true);  // (before a check can end the case: the link waits for its JIT thread)
  REQUIRE(ready);
  REQUIRE(waits);
  CHECK_FALSE(early);
  CHECK(slow >= 3);  // still asked after …
  CHECK(slow <= 12);  // … ten times a second, not sixty
  REQUIRE(x.link->waitForJit(120.0));
  idle(500);
  CHECK(x.link->engine().asleep());
  CHECK(x.link->editsLanded());
  const uint32_t after = posts;
  idle(500);
  CHECK(posts == after);  // it landed: nobody asks any more
}

TEST_CASE("VS.2 service: a live input is not analysed while the song stands still; Play has all of its first sound") {
  // Stopped for less than the tail in the windows, about as long, and far longer.
  for (const double rest : {0.2, 0.5, 0.55, 0.7, 8.0}) {
    CAPTURE(rest);
    Rig x;
    const TrackId a = x.tone(1, "A"), late = x.tone(2, "Late"), early = x.tone(3, "Early");
    x.dispatch(SetTrackDelay{late, 40.0f});
    x.dispatch(SetTrackDelay{early, -30.0f});
    x.start();
    x.svc->look(true);
    x.beats(1.0);
    x.link->play(0);
    x.beats(1.0);
    x.link->stop();
    x.beats(rest);
    if (rest > 1.0) {
      const uint64_t t = x.svc->stats().transforms;
      x.beats(4.0);
      CHECK(x.svc->stats().transforms == t);
      CHECK(x.svc->stats().lost == 0);
    }
    x.link->play(4 * kPpq);
    x.beats(2.0);
    x.link->stop();
    x.beats(1.0);
    CHECK(x.svc->stats().lost == 0);
    for (const auto& [t, c] : {std::pair{a, 1u}, std::pair{late, 2u}, std::pair{early, 3u}}) {
      // The tail of the first stretch, and the second one from its first column on.
      x.holds(t, c, kPpq / 8, kPpq - kPpq / 8);
      for (Ticks k = 4 * kPpq; k < 6 * kPpq - kPpq / 8; k += dsp::PrintStore::kColumnTicks) {
        CAPTURE(static_cast<double>(k) / kPpq);
        CHECK(x.at(t, c, k, k + dsp::PrintStore::kColumnTicks) == doctest::Approx(1.0).epsilon(0.1));
      }
    }
  }
}

TEST_CASE("VS.1 perf: what the worker costs per source, playing, silent and closed" * doctest::test_suite("perf")) {
  Rig x;
  for (uint16_t k = 0; k < 16; ++k) (void)x.tone(k % kInputs, "T" + std::to_string(k));
  bool on = true;
  x.level = [&](uint32_t, int64_t) { return on ? 1.0 : 0.0; };
  x.start();
  x.svc->look(true);
  x.beats(1.0);
  auto cost = [&](const char* what) {
    double us = 0.0;
    constexpr uint32_t kTurns = 600;  // of 1/62.5 s
    for (uint32_t k = 0; k < kTurns; ++k) {
      for (int b = 0; b < 12; ++b) x.block();
      const double t0 = test::threadCpuUs();
      (void)x.svc->work();
      us += test::threadCpuUs() - t0;
    }
    const double percent = us / (kTurns * 12.0 * kBlock / kSr * 1e6) * 100.0;
    std::printf("visualizer worker, 16 sources, %s: %.2f %% of a core, %.3f %% a source\n", what, percent, percent / 16.0);
    return percent / 16.0;
  };
  x.link->play(0);
  CHECK(cost("printing") < 0.6);
  x.link->stop();
  (void)cost("stopped, sounding");
  on = false;
  x.beats(2.0);
  CHECK(cost("silent") < 0.05);
  std::printf("  revisions: %llu documents compared, the longest %.2f ms\n", static_cast<unsigned long long>(x.svc->stats().compared),
              x.svc->stats().compareMs);
}

TEST_CASE("VS.21 perf: what the worker costs with 40 tracks, the print store empty and full" * doctest::test_suite("perf")) {
  constexpr uint32_t kTracks = 40;
  constexpr double kSong = 720.0;  // beats: six minutes
  const auto steadyMs = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  Rig x;
  std::vector<TrackId> tracks;
  for (uint32_t k = 0; k < kTracks; ++k) tracks.push_back(x.tone(static_cast<uint16_t>(k % kInputs), "T" + std::to_string(k)));
  x.start();
  x.svc->look(true);
  x.beats(1.0);
  dsp::PrintStore& store = x.svc->prints();
  auto cost = [&](const char* what, double from) {
    x.link->play(static_cast<Ticks>(from * kPpq));
    x.beats(1.0);
    double us = 0.0, most = 0.0;
    constexpr uint32_t kTurns = 600;  // of 1/62.5 s
    for (uint32_t k = 0; k < kTurns; ++k) {
      for (int b = 0; b < 12; ++b) x.block();
      const double t0 = test::threadCpuUs(), w0 = steadyMs();
      (void)x.svc->work();
      us += test::threadCpuUs() - t0;
      most = std::max(most, steadyMs() - w0);
    }
    x.link->stop();
    x.beats(1.0);
    const double percent = us / (kTurns * 12.0 * kBlock / kSr * 1e6) * 100.0;
    std::printf("visualizer worker, %u tracks, %s: %.2f %% of a core, the longest turn %.1f ms; the prints %.0f MB\n", kTracks, what, percent, most,
                static_cast<double>(store.bytes()) / 1e6);
    return percent;
  };
  const double empty = cost("the store empty", 0.0);
  // As a song of six minutes leaves it: every track sounds in every column. (This thread is the worker.)
  dsp::SourceColumn c;
  for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) c.power[r] = 1e-3f / static_cast<float>(1 + r % 7);
  c.frames = 512.0, c.silent = false;
  const double t0 = steadyMs();
  for (double beat = 40.0; beat < kSong; beat += 1.0)
    for (const TrackId t : tracks) store.write(x.slot(t), beat * kPpq, (beat + 1.0) * kPpq, 1, c);
  for (const TrackId t : tracks) store.flush(x.slot(t));
  int64_t known = 0;
  for (const TrackId t : tracks)
    for (int64_t k = 40 * 48; k < static_cast<int64_t>(kSong) * 48; k += 48) known += store.view().revision(x.slot(t), k) != 0 ? 1 : 0;
  std::printf("  the song filled in within %.0f ms; %.0f %% of it is known\n", steadyMs() - t0, 100.0 * static_cast<double>(known) / (kTracks * (kSong - 40.0)));
  const double on = cost("the store full, on past the song's end", kSong + 4.0);
  const double again = cost("the store full, its first bars again", 40.0);
  CHECK(on < empty + 1.0);
  CHECK(again < empty + 1.5);
}
