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
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../support/blocks.h"
#include "../ui/thread_cpu.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/app/visualizer_service.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/engine/source_taps.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;
using pq::app::VisualizerService;

namespace {

constexpr uint32_t kBlock = 64, kInputs = 8;
constexpr double kSr = 48000.0, kBeat = 24000.0;  // 120 BPM
constexpr Ticks kBar = 4 * kPpq;

// Input channel c's tone: more than an octave from no other, on no other's harmonics.
constexpr double kHz[kInputs] = {200.0, 330.0, 520.0, 850.0, 1370.0, 2230.0, 3610.0, 5900.0};
constexpr double kAmp = 0.25;  // L = R: a² = −12 dB in the print

struct Rig {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  std::unique_ptr<ProjectLink> link;
  std::unique_ptr<VisualizerService> svc;
  ListenerId sub = 0;
  int64_t time = 0;
  std::function<double(uint32_t, int64_t)> level = [](uint32_t, int64_t) { return 1.0; };  // per channel, engine frame
  uint64_t changes = 0;
  std::function<void(LinkConfig&)> config;  // what a case wants otherwise (before start)
  std::function<void(VisualizerService::Options&)> options;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);

  Rig() { store.setDeviceLibrary(&playback_fixture::unitsLibrary()); }
  ~Rig() {
    if (link) store.unsubscribe(sub);
    svc.reset();
    link.reset();
  }
  void apply(const Result<ops::Edit>& e) { test_blocks::dispatchEdit(store, e); }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  // An audio track hearing input `ch`.
  TrackId tone(uint16_t ch, const std::string& name) {
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, name);
    REQUIRE(t.ok());
    dispatch(t->command);
    const TrackId id = t->tracks.at(0);
    dispatch(SetTrackAudioInput{id, AudioInput{ch, 1}});
    dispatch(SetTrackMonitor{id, MonitorMode::In});
    playback_fixture::wireSeries(store);
    return id;
  }
  // A MIDI track that plays a held note in each of the spans (a monitored input would keep the engine awake).
  TrackId notes(const std::vector<std::pair<Ticks, Ticks>>& spans) {
    const TrackId id = store.ids().track();
    const Batch made = playback_fixture::midiWithInstrument(store.ids(), id, "Notes");
    dispatch(made);
    playback_fixture::wireSeries(store);
    std::vector<Note> ns;
    for (const auto& [from, to] : spans) ns.push_back(playback_fixture::note(store.ids(), from, to - from, 0));
    dispatch(AddClip{id, playback_fixture::clip(store.ids(), 0, 4 * kBar, std::move(ns), "notes"), nullptr, {}});
    return id;
  }
  // Every grid column of [from, to) printed, and something in each but the first (an attack from nothing).
  void soundsAllThrough(TrackId t, Ticks from, Ticks to) {
    CHECK(count(t, from, to) == (to - from) / dsp::PrintStore::kColumnTicks);
    for (Ticks k = from + dsp::PrintStore::kColumnTicks; k < to; k += dsp::PrintStore::kColumnTicks) {
      CAPTURE(static_cast<double>(k) / kPpq);
      REQUIRE(all(t, k, k + dsp::PrintStore::kColumnTicks) > 0.0);
    }
  }
  TrackId group(const std::vector<TrackId>& members) {
    auto g = ops::groupTracks(*store.current(), store.ids(), members, "Group");
    apply(g);
    const TrackId id = g->tracks.at(0);
    playback_fixture::wireSeries(store);
    return id;
  }
  void start(float sleepAfterMs = 0.0f, bool thread = false) {
    LinkConfig c;
    c.compileThread = false;
    c.jit = false;
    c.sleepAfterMs = sleepAfterMs;
    if (config) config(c);
    auto made = ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    VisualizerService::Options o;
    o.thread = thread;
    if (options) options(o);
    svc = std::make_unique<VisualizerService>(*link, store.current(), o);
    svc->changed = [this] { ++changes; };
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    flush();
  }
  // Compiled, and the wavetables built: their thread runs in real time and below normal priority, the blocks here far
  // faster than that, and until everything has landed nothing is printed.
  void flush() {
    link->flush();
    REQUIRE(link->waitForMetaTables());
  }
  void block() {
    std::vector<float> in[kInputs];
    const float* ins[kInputs];
    for (uint32_t c = 0; c < kInputs; ++c) {
      in[c].resize(kBlock);
      for (uint32_t f = 0; f < kBlock; ++f)
        in[c][f] = static_cast<float>(kAmp * level(c, time + f) * std::sin(6.283185307179586 * kHz[c] / kSr * static_cast<double>(time + f)));
      ins[c] = in[c].data();
    }
    float* outs[2] = {l.data(), r.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{ins, kInputs, outs, 2, kBlock, time});
    }
    time += kBlock;
  }
  void run(uint32_t blocks) {
    for (uint32_t k = 0; k < blocks; ++k) {
      block();
      if ((k & 15) == 15) (void)svc->work();
      if ((k & 255) == 255) link->collect();
    }
    if ((blocks & 15) != 0) (void)svc->work();
  }
  void beats(double b) { run(static_cast<uint32_t>(std::lround(b * kBeat / kBlock))); }
  // The audio stands still: the tail is printed.
  void rest() {
    for (int i = 0; i < 4; ++i) (void)svc->work();
    link->collect();
  }
  // Something was edited while playing: compiled, and what plays has settled.
  void landed() {
    flush();
    beats(0.25);
    CHECK(link->editsLanded());
  }

  uint32_t slot(TrackId t) const { return link->sourceSlot(t); }
  const views::VisualizerSource& source(TrackId t) {
    for (const views::VisualizerSource& s : svc->sources())
      if (s.track == t) return s;
    FAIL("no such source");
    std::abort();
  }
  uint32_t revision(TrackId t) { return source(t).revision; }
  // The mean power of channel c's tone in [from, to) of a track's print; 1 = its own level.
  double at(TrackId t, uint32_t c, Ticks from, Ticks to) {
    const float row = dsp::sourceRowOf(static_cast<float>(kHz[c]));
    dsp::PrintStore::Region region;
    region.from = from;
    region.to = to;
    region.fLo = dsp::sourceRowHz(row - 6.0f);
    region.fHi = dsp::sourceRowHz(row + 6.0f);
    const auto v = svc->prints().view();
    return v.energy(slot(t), std::span(&region, 1)) / static_cast<double>(to - from) / (kAmp * kAmp);
  }
  double all(TrackId t, Ticks from, Ticks to) {
    dsp::PrintStore::Region region;
    region.from = from;
    region.to = to;
    const auto v = svc->prints().view();
    return v.energy(slot(t), std::span(&region, 1)) / static_cast<double>(to - from) / (kAmp * kAmp);
  }
  // Holds channel c's tone at its level in [from, to), and nothing else.
  void holds(TrackId t, uint32_t c, Ticks from, Ticks to, double power = 1.0) {
    CAPTURE(c);
    CAPTURE(static_cast<double>(from) / kPpq);
    CHECK(at(t, c, from, to) == doctest::Approx(power).epsilon(0.08));
    CHECK(all(t, from, to) == doctest::Approx(at(t, c, from, to)).epsilon(0.02));
  }
  uint32_t printedAt(TrackId t, Ticks tick) {
    const auto v = svc->prints().view();
    return v.revision(slot(t), tick / dsp::PrintStore::kColumnTicks);
  }
  // Grid columns printed in [from, to), and the first of them.
  int64_t count(TrackId t, Ticks from, Ticks to, int64_t* first = nullptr) {
    const auto v = svc->prints().view();
    int64_t n = 0;
    for (int64_t c = from / dsp::PrintStore::kColumnTicks; c < to / dsp::PrintStore::kColumnTicks; ++c)
      if (v.revision(slot(t), c) != 0) {
        if (n == 0 && first != nullptr) *first = c;
        ++n;
      }
    return n;
  }
  // The first grid column with more than half the tone's power.
  int64_t onset(TrackId t, uint32_t c, Ticks from, Ticks to) {
    for (Ticks k = from; k < to; k += dsp::PrintStore::kColumnTicks)
      if (at(t, c, k, k + dsp::PrintStore::kColumnTicks) > 0.5) return k / dsp::PrintStore::kColumnTicks;
    return -1;
  }
  // Every byte of a track's print, revisions included.
  std::vector<uint8_t> bytes(TrackId t, Ticks to = 8 * kBar) {
    std::vector<uint8_t> out;
    const auto v = svc->prints().view();
    v.blocks(slot(t), 0, to / dsp::PrintStore::kColumnTicks, 0, [&](const dsp::PrintStore::Block& b) {
      for (uint32_t i = 0; i < b.columns; ++i) out.push_back(static_cast<uint8_t>(b.revisions[i].load()));
      if (!b.cells) return;
      out.insert(out.end(), b.levels, b.levels + size_t{b.columns} * dsp::PrintStore::kRows);
      for (size_t i = 0; i < size_t{b.columns} * dsp::PrintStore::kRows; ++i) out.push_back(static_cast<uint8_t>(b.pans[i]));
      out.insert(out.end(), b.widths, b.widths + size_t{b.columns} * dsp::PrintStore::kWidthCells);
    });
    return out;
  }
};

}  // namespace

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
    // The first column of a note, from its start.
    auto begins = [&](TrackId t, Ticks note) {
      Ticks k = note - kPpq / 8;
      while (k < note + kPpq && x.all(t, k, k + dsp::PrintStore::kColumnTicks) < 1e-3) k += dsp::PrintStore::kColumnTicks;
      return (k - note) / dsp::PrintStore::kColumnTicks;
    };
    const int64_t first = begins(later, 8 * kPpq);
    CHECK(std::abs(first) <= 1);
    CHECK(std::abs(begins(twice, 10 * kPpq) - first) <= 1);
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
  auto soloed = [&](TrackId t, const std::vector<TrackId>& expected) {
    CAPTURE(t.value);
    x.dispatch(SetTrackSolo{t, true});
    x.beats(0.5);
    x.link->play(0);
    x.beats(2.0);
    x.dispatch(SetTrackSolo{t, false});  // while it plays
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
    CHECK(x.revision(b) > revs[1]);
    CHECK(x.revision(g) > revs[3]);
    CHECK(x.revision(ret) > revs[4]);
    CHECK(x.revision(a) == revs[0]);
    CHECK(x.revision(c) == revs[2]);
    song();
    CHECK(x.all(b, 0, 4 * kPpq) == 0.0);
    CHECK(x.printedAt(b, 2 * kPpq) == x.revision(b));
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
  CHECK(after(RenameClip{{m, clip->id}, "other"}) == "");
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
  const uint32_t r1 = x.revision(a);
  CHECK(r1 == r0 + 1);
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
  size_t old = 0, now = 0;
  for (Ticks k = kPpq / 4; k < 8 * kPpq - kPpq / 8; k += dsp::PrintStore::kColumnTicks) {
    const uint32_t r = x.printedAt(a, k);
    const double p = x.at(a, 3, k, k + dsp::PrintStore::kColumnTicks);
    CAPTURE(static_cast<double>(k) / kPpq);
    if (k < 2 * kPpq - kPpq / 12) REQUIRE(r == r0);
    if (r >= r1) {
      REQUIRE(p < 0.02);  // −20 dB: the edited sound, never the one before
      ++now;
    } else {
      REQUIRE(r == r0);
      ++old;
    }
  }
  CHECK(old >= 80);
  CHECK(old <= 48 * 2 + 12);
  CHECK(now > 48 * 5);
  CHECK(x.printedAt(b, 5 * kPpq) == b0);
  CHECK(x.printedAt(b, 7 * kPpq) == b1);
  // The device's edit was not one of A.
  CHECK(x.revision(a) == r1);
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
