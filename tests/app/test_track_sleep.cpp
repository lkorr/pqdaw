// AF.2: tracks that sleep, through the playback link (project_link_sleep.cpp; docs/plans/AF.md). Two links play the same
// document in step: one whose tracks sleep and wake, one that never does; the track's `out` bus is compared.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/src/sleep_reasons.h"
#include "../document/groove_util.h"
#include "../support/blocks.h"
#include "../support/late_edits.h"
#include "../support/latent_lanes.h"
#include "../user_projects.h"
#include "playback_fixture.h"
#include "pq/app/freeze_service.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/document/serialize.h"
#include "pq/jit/compiler.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_brush.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;
using State = app::ProjectLink::TrackSleepState;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kSr = 48000.0;

fs::path freshDir(const std::string& name) {
  const fs::path d = fs::temp_directory_path() / ("pq_test_sleep_" + name);
  fs::remove_all(d);
  fs::create_directories(d);
  return d;
}

struct Player {  // a link and what an audio device would do
  std::unique_ptr<app::ProjectLink> link;
  int64_t time = 0;
  uint64_t violations = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  std::vector<float> bus;  // channel 0 of the track's out
  TrackId track;
  Player(const Snapshot& s, const fs::path& dir, TrackId t, bool jit, bool threaded = false, const std::function<void(app::LinkConfig&)>& tune = {}) : track(t) {
    app::LinkConfig c;
    c.compileThread = threaded;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.freeze = true;
    c.blockFrames = kBlock;
    c.projectDir = dir.string();
    if (tune) tune(c);
    auto made = app::ProjectLink::create(c, s);
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
  }
  void block(bool tick) {
    for (uint32_t f = 0; f < kBlock;) {
      // CP.10: where the engine would cut this block it ends here: a bus holds the frames of the last piece only.
      const uint32_t cut = link->engine().timeline().cutAhead(kBlock - f), n = cut != 0 ? cut : kBlock - f;
      float* out[2] = {l.data() + f, r.data() + f};
      engine::AudioBlock b;
      b.out = out;
      b.numOut = 2;
      b.frames = n;
      b.frameTime = time;
      const uint64_t before = alloc_trap::violationCount();
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(b);
      }
      violations += alloc_trap::violationCount() - before;
      time += n;
      f += n;
      const engine::ProjectProgram& p = *link->engine().program();
      const float* x = p.bus(link->trackOutBus(track), 0);
      bus.insert(bus.end(), x, x + n);
    }
    if (tick) (void)link->playhead();
  }
};

struct Rig {
  playback_fixture::Fixture f;
  fs::path dir;
  std::unique_ptr<Player> a, b;  // a: its tracks sleep; b: never
  ListenerId sub{};
  explicit Rig(const std::string& name, const std::function<void(playback_fixture::Fixture&)>& prepare = {}, bool jit = false, bool threaded = false,
               const std::function<void(app::LinkConfig&)>& tune = {}) : dir(freshDir(name)) {
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    if (prepare) prepare(f);
    a = std::make_unique<Player>(f.snap(), dir, f.lead, jit, threaded, tune);
    b = std::make_unique<Player>(f.snap(), dir, f.lead, jit, threaded, tune);
    sub = f.store.subscribe([this](const StoreEvent& e) {
      a->link->onDocumentChange(e);
      b->link->onDocumentChange(e);
    });
  }
  ~Rig() {
    f.store.unsubscribe(sub);
    a.reset();
    b.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void edit(Command c) {
    const Status st = f.store.dispatch(playback_fixture::inUnits(f.store, std::move(c)));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    a->link->flush();
    b->link->flush();
  }
  void both(const std::function<void(app::ProjectLink&)>& fn) {
    fn(*a->link);
    fn(*b->link);
  }
  void run(double seconds) {
    for (uint32_t k = 0, n = static_cast<uint32_t>(seconds * kSr / kBlock) + 1; k < n; ++k) {
      a->block(k % 8 == 7);
      b->block(k % 8 == 7);
    }
  }
  // In step with the clock (a streamed render: the disk thread needs its time).
  void paced(double seconds) {
    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t k = 0, n = static_cast<uint32_t>(seconds * kSr / kBlock) + 1; k < n; ++k) {
      a->block(k % 8 == 7);
      b->block(k % 8 == 7);
      if (k % 8 == 7) std::this_thread::sleep_until(t0 + std::chrono::duration<double>((k + 1) * kBlock / kSr));
    }
  }
  // The deepest hole in `a` against `b` from sample `from` on: the least level of a 10 ms window that sounds in b (dB).
  double holeDb(size_t from) const {
    constexpr size_t kW = 480;
    double worst = 0.0;
    bool sounded = false;
    for (size_t i = from; i + kW <= b->bus.size(); i += kW) {
      double x = 0.0, y = 0.0;
      for (size_t k = i; k < i + kW; ++k) x += static_cast<double>(a->bus[k]) * a->bus[k], y += static_cast<double>(b->bus[k]) * b->bus[k];
      if (y < 1e-4 * kW) continue;  // -40 dBFS
      sounded = true;
      worst = std::min(worst, 10.0 * std::log10(std::max(x, 1e-30) / y));
    }
    REQUIRE(sounded);
    return worst;
  }
  app::ProjectLink::TrackSleep sleep() const { return a->link->trackSleep(f.lead); }
  // Asks for sleep and renders (the transport stands still meanwhile: wall time is not song time here).
  void ready(TrackId t) {
    REQUIRE_MESSAGE(a->link->requestSleep(t), a->link->trackSleep(t).why);
    for (int k = 0; k < 200 && a->link->trackSleep(t).state != State::Ready; ++k) {
      REQUIRE(a->link->waitForFreeze(60.0));
      if (k > 5) std::this_thread::sleep_for(std::chrono::milliseconds(5));  // (the compile thread)
      a->block(true);
      b->block(true);
    }
    const auto s = a->link->trackSleep(t);
    REQUIRE_MESSAGE(s.state == State::Ready, s.why);
  }
  // Until a render that was asked for is there, loaded and built, or failed: each is wall time, and the next one begins at a tick.
  void settle() {
    for (int k = 0; k < 200 && sleep().state == State::Rendering; ++k) {
      REQUIRE(a->link->waitForFreeze(60.0));  // (and for the loads)
      run(0.02);
    }
  }
  void until(State s, double seconds) {
    for (double at = 0.0; at < seconds && sleep().state != s; at += 0.05) run(0.05);
    REQUIRE_MESSAGE(sleep().state == s, "state " << static_cast<int>(sleep().state) << " " << sleep().why << ", " << sleep().differenceDb << " dB");
  }
  // max |a − b| over the bus from sample `from` on, against the reference's peak (dB).
  double nullDb(size_t from) const {
    double peak = 0.0, diff = 0.0;
    for (size_t i = from; i < a->bus.size(); ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(b->bus[i])));
      diff = std::max(diff, std::fabs(static_cast<double>(a->bus[i]) - b->bus[i]));
    }
    REQUIRE(peak > 0.01);  // it sounds
    return 20.0 * std::log10(std::max(diff, 1e-30) / peak);
  }
};

// Echoes after the instrument, every 500 ms: a Delay Tap whose output comes back at `loud`.
DeviceId echoes(playback_fixture::Fixture& f, double loud) {
  const DeviceId tap = test_blocks::addModule(f.store, f.lead, "delay_tap");
  const DeviceId back = test_blocks::addModule(f.store, f.lead, "vca", ops::kOffPath);
  const DeviceId gain = test_blocks::member(*f.snap(), back, kVcaValueName);
  REQUIRE(f.store.dispatch(playback_fixture::inUnits(f.store, SetDeviceParam{gain, std::string(kValueParam), loud})).ok());
  Wire a, b;
  a.id = f.store.ids().wire();
  a.from = tap;
  a.to = back;
  b.id = f.store.ids().wire();
  b.from = back;
  b.to = tap;
  REQUIRE(f.store.dispatch(AddWire{a}).ok());
  REQUIRE(f.store.dispatch(AddWire{b}).ok());
  return tap;
}
DeviceId echo(playback_fixture::Fixture& f) { return echoes(f, 0.4); }

// CP.10: how far `a` is from `b`, below b's own sound and by energy (dB): over everything from sample `from` on, and in its worst 50 ms.
struct Apart {
  double whole = -300.0, worst = -300.0;
};
Apart apart(const Rig& r, size_t from) {
  const auto db = [](double e, double a) { return 10.0 * std::log10(std::max(e, 1e-30) / a); };
  constexpr size_t kW = 2400;
  double ee = 0.0, aa = 0.0;
  Apart x;
  for (size_t w = from; w + kW <= r.a->bus.size(); w += kW) {
    double e = 0.0, a = 0.0;
    for (size_t i = w; i < w + kW; ++i) {
      const double live = r.b->bus[i], d = static_cast<double>(r.a->bus[i]) - live;
      e += d * d;
      a += live * live;
    }
    ee += e;
    aa += a;
    if (e > 1e-11 * kW) x.worst = std::max(x.worst, db(e, std::max(a, 1e-11 * kW)));  // (the renders' own floor, -110 dBFS)
  }
  REQUIRE(aa > 0.0);
  x.whole = db(ee, aa);
  return x;
}

// VS.11: an EQ on Lead whose one band takes away as much as 18 dB when what it hears is loud: Lead itself, or `source`'s last block.
DeviceId dynamicBand(playback_fixture::Fixture& f, TrackId source = {}) {
  DocumentStore& s = f.store;
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(s.dispatch(e->command).ok());
    return *e;
  };
  const DeviceId eq = test_blocks::addModule(s, f.lead, "eq");
  const DeviceId band = run(ops::addBand(*s.current(), s.ids(), eq, 0, 4, 300.0, -18.0)).devices.at(0);
  run(ops::setBandDynamic(*s.current(), s.ids(), band, true, -50.0));
  if (source.valid()) {
    const DeviceId in = bandInfo(*s.current(), band)->sidechain;
    const std::vector<ops::CableSource> all = ops::cableSources(*s.current(), f.lead, in);
    const auto c = std::find_if(all.begin(), all.end(), [&](const ops::CableSource& x) { return x.track == source; });
    REQUIRE(c != all.end());
    run(ops::setCableSource(*s.current(), s.ids(), &playback_fixture::unitsLibrary(), in, std::string(kMainPort), c->ends));
  }
  return band;
}

}  // namespace

TEST_CASE("AF.2 sleep: a looped track falls asleep, plays its render and wakes; its bus never differs (null)") {
  for (const bool tail : {false, true}) {
    CAPTURE(tail);
    Rig r(tail ? "loop_tail" : "loop", tail ? std::function<void(playback_fixture::Fixture&)>(echo) : nullptr);
    r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
    r.run(0.1);
    CHECK(r.sleep().state == State::Live);  // nothing starts by itself
    r.ready(r.f.lead);
    MESSAGE("laps " << r.sleep().stats.laps << ", last two " << r.sleep().stats.differenceDb << " dB; render "
                    << r.sleep().renderSeconds * 1e3 << " ms for " << r.sleep().stats.seconds << " s of song, understudy "
                    << r.sleep().buildMs << " ms");
    CHECK(r.sleep().frames == 4 * 48000u);
    if (tail) CHECK(r.sleep().stats.laps > 2);  // echoes over the seam
    const size_t from = r.a->bus.size();
    r.both([](app::ProjectLink& l) { l.play(0); });
    r.until(State::Asleep, 40.0);
    r.run(9.0);  // over two seams
    CHECK(r.sleep().state == State::Asleep);
    const double asleep = r.nullDb(from);
    // Awake again, calmly.
    r.a->link->requestWake(r.f.lead, false);
    r.until(State::Live, 40.0);
    r.run(1.0);
    const double all = r.nullDb(from);
    MESSAGE("asleep vs live " << asleep << " dB, through the wake " << all << " dB");
    CHECK(asleep <= -60.0);
    CHECK(all <= -60.0);
    CHECK(r.a->violations == 0);
    CHECK(r.sleep().frames == 0);  // given back
    CHECK_FALSE(r.sleep().asked);
  }
}

TEST_CASE("VS.11 sleep: a track with a dynamic band falls asleep and wakes unheard, wherever the song was started") {
  for (const Ticks start : {Ticks{0}, Ticks{kPpq + kPpq / 7}, Ticks{3 * kPpq + kPpq / 11}}) {
    CAPTURE(start);
    DeviceId band;
    Rig r("dynamic", [&](playback_fixture::Fixture& f) { band = dynamicBand(f); });
    r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
    r.run(0.1 + 1e-6 * static_cast<double>(start));
    r.ready(r.f.lead);
    const size_t from = r.a->bus.size();
    r.both([&](app::ProjectLink& l) { l.play(start); });
    r.until(State::Asleep, 40.0);
    const double after = static_cast<double>(r.a->bus.size() - from) / kSr;
    r.run(9.0);  // over two seams
    CHECK(r.sleep().state == State::Asleep);
    const double asleep = r.nullDb(from);
    r.a->link->requestWake(r.f.lead, false);
    r.until(State::Live, 40.0);
    r.run(1.0);
    const double woken = r.nullDb(from);
    // The band is what is heard: switched off, the same lap is another.
    r.edit(ops::setBandDynamic(*r.f.snap(), r.f.store.ids(), band, false)->command);
    r.run(4.0);
    constexpr size_t kTwoLaps = 2 * 192000;
    double most = 0.0;
    for (size_t i = r.b->bus.size() - 96000; i < r.b->bus.size(); ++i) most = std::max(most, std::fabs(static_cast<double>(r.b->bus[i]) - r.b->bus[i - kTwoLaps]));
    MESSAGE("asleep after " << after << " s; asleep vs live " << asleep << " dB, through the wake " << woken << " dB; switched off it differs by " << most);
    CHECK(asleep <= -60.0);
    CHECK(woken <= -60.0);
    CHECK(most > 0.01);
    CHECK(r.a->violations == 0);
  }
}

TEST_CASE("VS.15 sleep: lanes behind a latent device wait for the sound in the render too; another latency, another render") {
  for (const bool shown : {false, true}) {  // (a scope of the automated knob)
    CAPTURE(shown);
    test_blocks::LatentLanes on;
    Rig r("latent_lanes", [&](playback_fixture::Fixture& f) { on = test_blocks::latentLanes(f.store, f.lead, 4800.0, shown); });
    r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
    r.run(0.1);
    for (const double frames : {4800.0, 9600.0}) {
      CAPTURE(frames);
      if (frames != 4800.0) {
        r.both([](app::ProjectLink& l) { l.stop(); });
        r.run(0.5);
        r.edit(test_blocks::setLatency(r.f.store, on.latent, frames));
      }
      r.ready(r.f.lead);
      CHECK_FALSE(r.sleep().cached);
      const size_t from = r.a->bus.size();
      r.both([](app::ProjectLink& l) { l.play(0); });
      r.until(State::Asleep, 40.0);
      r.run(9.0);  // over two seams
      CHECK(r.sleep().state == State::Asleep);
      const double asleep = r.nullDb(from);
      r.a->link->requestWake(r.f.lead, false);
      r.until(State::Live, 40.0);
      r.run(1.0);
      const double woken = r.nullDb(from);
      MESSAGE("asleep vs live " << asleep << " dB, through the wake " << woken << " dB");
      CHECK(asleep <= -60.0);
      CHECK(woken <= -60.0);
    }
    CHECK(r.a->violations == 0);
  }
}

TEST_CASE("CP.10 sleep: a heard track whose gain steps, in a loop that is no multiple of the block, falls asleep unheard, at the wrap too") {
  // 6 1/7 beats: 147429 samples, 37 frames past a block of 64. The gain falls inside the second note and inside the chord, and
  // is back at the wrap. Read once a block, its steps came late by another amount in every lap, and no two laps agreed.
  const Ticks end = 6 * kPpq + kPpq / 7;
  Rig r("steps", [&](playback_fixture::Fixture& f) {
    const DeviceId u = test_blocks::appendAfter(f.store, f.lead, std::string(kModuleItemPrefix) + "utility");
    const DeviceId g = test_blocks::member(*f.snap(), u, "Gain");
    REQUIRE(g.valid());
    auto l = std::make_shared<AutomationLane>();
    l->id = f.store.ids().lane();
    l->param = ParamRef::device(g, std::string(kValueParam));
    l->paramName = std::string(kValueParam);
    const Ticks one = kPpq + kPpq / 5, two = 4 * kPpq + kPpq / 11;
    for (const auto& [at, value] : {std::pair<Ticks, float>{0, 0.67f}, {one, 0.67f}, {one, 0.6f}, {two, 0.6f}, {two, 0.5f}})
      l->points.push_back({at, value, 0.0f, f.store.ids().breakpoint()});
    REQUIRE(f.store.dispatch(AddAutomationLane{f.lead, std::move(l)}).ok());
  });
  r.both([&](app::ProjectLink& l) { l.setLoop({0, end, true}); });
  r.run(0.1);
  r.ready(r.f.lead);
  MESSAGE("laps " << r.sleep().stats.laps << ", the last two " << r.sleep().stats.lapDb << " dB apart, " << r.sleep().stats.differenceDb << " dB at worst");
  CHECK(r.sleep().frames == 147429u);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 40.0);
  const double after = static_cast<double>(r.a->bus.size() - from) / kSr;
  r.run(10.0);  // over three wraps
  CHECK(r.sleep().state == State::Asleep);
  const Apart asleep = apart(r, from);
  r.a->link->requestWake(r.f.lead, false);
  r.until(State::Live, 40.0);
  r.run(1.0);
  const Apart woken = apart(r, from);
  MESSAGE("asleep after " << after << " s: " << asleep.whole << " dB from live, " << asleep.worst << " dB in its worst 50 ms; through the wake "
                          << woken.whole << " / " << woken.worst << " dB");
  for (const Apart& x : {asleep, woken}) {
    CHECK(x.whole <= app::kSleepAgreeDb);
    CHECK(x.worst <= app::kSleepAgreeWorstDb);
  }
  CHECK(r.a->violations == 0);
}

// As a cable into any other block: the track that is heard keeps its circuit, and so does the one that hears.
TEST_CASE("VS.11 sleep: a dynamic band moved by another track: neither of the two sleeps, so it moves with it") {
  Rig r("dynamic_side", [&](playback_fixture::Fixture& f) { (void)dynamicBand(f, f.mos); });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  CHECK_FALSE(r.a->link->requestSleep(r.f.mos));
  CHECK(r.a->link->trackSleep(r.f.mos).why == "sidechain to another track");
  if (r.a->link->requestSleep(r.f.lead)) REQUIRE(r.a->link->waitForFreeze(60.0));
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.run(6.0);
  CHECK(r.sleep().state == State::Live);
  MESSAGE("the one that hears stays live: " << r.sleep().why);
  CHECK(r.nullDb(from) <= -100.0);
  CHECK(r.a->violations == 0);
}

TEST_CASE("AF.2 sleep: the whole song without a loop; stop wakes it, a start is live first, then it sleeps again") {
  Rig r("song");
  r.ready(r.f.lead);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 3.5);
  r.run(0.3);
  CHECK(r.nullDb(from) <= -60.0);
  r.both([](app::ProjectLink& l) { l.stop(); });
  r.run(1.0);
  CHECK(r.sleep().state == State::Ready);  // live, the request stands
  CHECK(r.sleep().asked);
  const size_t again = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(kPpq); });
  r.run(0.2);
  CHECK(r.sleep().state == State::Ready);
  r.until(State::Asleep, 3.0);
  // Beyond the end of what was rendered both are silent.
  r.run(4.0);
  CHECK(r.nullDb(again) <= -60.0);
}

// BR25.C: the render went to the last clip's written end and stopped after a second of quiet: a note that the groove plays
// later than that was missing, asleep, frozen, bounced and exported.
TEST_CASE("BR25.C sleep: a note that the groove plays a bar late, past its clip's end, sounds on time while its track sleeps") {
  constexpr Ticks bar = kTicksPerWhole;
  Rig r("groove_late", [](playback_fixture::Fixture& f) {
    IdSource& ids = f.store.ids();
    std::vector<Note> notes;
    for (int k = 0; k < 4; ++k) notes.push_back(playback_fixture::note(ids, k * kPpq, kPpq, k));
    notes.push_back(playback_fixture::note(ids, 2 * bar, kPpq / 2, 5));  // bar 3
    REQUIRE(f.store.dispatch(RemoveClip{{f.lead, f.leadClip}}).ok());
    REQUIRE(f.store.dispatch(AddClip{f.lead, playback_fixture::clip(ids, 0, 2 * bar + kPpq, notes, "Late")}).ok());
    GrooveLayers late;  // two steps over 4 bars, the second a bar late: bar 3 plays at bar 4
    late.bar = grooveSwing(grooveDivide(4 * bar, 2), 0.5);
    groove_test::trackGroove(f.store, f.lead, {groove_test::section({0, 4 * bar}, late)});
  });
  const auto plan = app::planFreeze(*r.f.snap(), r.f.lead, kSr);
  REQUIRE(plan.ok());
  CHECK(plan->to == 3 * bar + kPpq / 2);
  r.ready(r.f.lead);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 3.5);
  r.run(7.0 - static_cast<double>(r.a->bus.size() - from) / kSr);  // to 7 s of the song, whenever it fell asleep
  CHECK(r.sleep().state == State::Asleep);
  // 120 BPM: the first four end at 3 s, this one sounds at 6 s; the render once stopped at 5.5 s.
  for (const Player* p : {r.a.get(), r.b.get()}) {
    CAPTURE(p == r.a.get());
    size_t at = from + static_cast<size_t>(5.0 * kSr);
    while (at < p->bus.size() && std::fabs(p->bus[at]) < 1e-3f) ++at;
    REQUIRE(at < p->bus.size());  // it sounds at all
    CHECK(static_cast<double>(at - from) / kSr == doctest::Approx(6.0).epsilon(0.005));
  }
  CHECK(r.nullDb(from) <= -60.0);
}

TEST_CASE("AF.2 sleep: an edit wakes the track before it is heard; it follows the edit; the mixer does not wake it") {
  Rig r("edit");
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  // Volume, pan, mute, solo of another: live on the sleeping track.
  size_t from = r.a->bus.size();
  r.edit(SetTrackVolume{r.f.lead, -9.0f});
  r.run(0.7);
  r.edit(SetTrackPan{r.f.lead, 0.4f});
  r.run(0.7);
  r.edit(SetTrackMute{r.f.lead, true});
  r.run(0.7);
  r.edit(SetTrackMute{r.f.lead, false});
  r.run(0.7);
  r.edit(SetTrackSolo{r.f.mos, true});
  r.run(0.5);
  r.edit(SetTrackSolo{r.f.mos, false});
  r.run(0.7);
  CHECK(r.sleep().state == State::Asleep);
  CHECK(r.nullDb(from) <= -60.0);
  // A note is deleted: awake.
  const Track* lead = findTrackPtr(*r.f.snap(), r.f.lead);
  const NoteKey key = keyOf(*lead->clips.front().clip->notes.begin());
  r.edit(RemoveNotes{ClipRef{r.f.lead, r.f.leadClip}, {key}});
  CHECK(r.sleep().state != State::Asleep);
  r.run(0.6);
  CHECK(r.sleep().state == State::Live);
  CHECK(r.sleep().why == "edited");
  CHECK_FALSE(r.sleep().asked);
  r.run(1.0);
  from = r.a->bus.size();
  r.run(5.0);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(r.a->violations == 0);
}

TEST_CASE("AF.2 sleep: a tempo change, a loop change and a locate out of it wake every sleeping track at once") {
  Rig r("many");
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  auto sleepAll = [&] {
    r.ready(r.f.lead);
    r.ready(r.f.mos);
    r.both([](app::ProjectLink& l) { l.play(0); });
    r.until(State::Asleep, 20.0);
    for (int k = 0; k < 100 && r.a->link->trackSleep(r.f.mos).state != State::Asleep; ++k) r.run(0.1);
    REQUIRE(r.a->link->trackSleep(r.f.mos).state == State::Asleep);
  };
  auto live = [&](double seconds) {
    r.run(seconds);
    const State x = r.sleep().state, y = r.a->link->trackSleep(r.f.mos).state;
    return x != State::Asleep && x != State::Waking && y != State::Asleep && y != State::Waking;
  };
  sleepAll();
  SUBCASE("tempo") {
    r.edit(SetTempoMap{{TempoPoint{0, 90.0}}});
    CHECK(live(0.6));
    CHECK(r.sleep().state == State::Live);
  }
  SUBCASE("loop") {
    r.both([](app::ProjectLink& l) { l.setLoop({0, kTicksPerWhole, true}); });
    CHECK(live(0.6));
    CHECK(r.sleep().asked);  // rendered again for the new loop
  }
  SUBCASE("locate") {
    r.both([](app::ProjectLink& l) { l.locate(3 * kTicksPerWhole); });
    CHECK(live(0.6));
  }
  r.run(4.5);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.locate(0); });
  r.run(3.0);
  CHECK(r.nullDb(from) <= -55.0);
  CHECK(r.a->violations == 0);
}

TEST_CASE("AF.2 sleep: another size of its tuning wakes a sleeping track, though its code stays what it was") {
  Rig r("tuning_size");
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  const uint64_t compiled = r.b->link->stats().unitCompiles;
  TuningDef def = findTuning(*r.f.snap(), r.f.t31)->def;
  def.system = tuning::Edo::make(22).value();
  r.edit(SetTuningDef{r.f.t31, def});
  CHECK(r.b->link->stats().unitCompiles == compiled);  // (the link whose tracks never sleep)
  CHECK(r.sleep().state != State::Asleep);
  r.run(0.6);
  CHECK(r.sleep().state == State::Live);
  CHECK(r.sleep().why == "edited");
  r.run(1.0);
  const size_t from = r.a->bus.size();
  r.run(5.0);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(r.a->violations == 0);
  CHECK(r.b->violations == 0);
}

TEST_CASE("AF.2 sleep: arming wakes; a muted track that may not sleep does while muted, its meter moving; unmuting wakes it") {
  Rig r("muted", [](playback_fixture::Fixture& f) {
    const Track* lead = findTrackPtr(*f.snap(), f.lead);
    const NoteKey key = keyOf(*lead->clips.front().clip->notes.begin());
    REQUIRE(f.store.dispatch(SetNoteProperty{ClipRef{f.lead, f.leadClip}, {key}, NoteProperty::VelocityRange, 20.0f}).ok());
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  CHECK_FALSE(r.a->link->requestSleep(r.f.lead));
  CHECK(r.sleep().why == "note chance");
  r.edit(SetTrackMute{r.f.lead, true});
  r.run(0.1);
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 3.0);
  float peak = 0.0f;
  for (int k = 0; k < 20; ++k) {
    r.run(0.1);
    const TrackId ids[1] = {r.f.lead};
    ui::MeterLevels m[1];
    r.a->link->read(ids, m);
    peak = std::max(peak, m[0].peakDb[0]);
  }
  CHECK(peak > -40.0f);
  CHECK(r.sleep().state == State::Asleep);
  r.edit(SetTrackMute{r.f.lead, false});
  CHECK(r.sleep().why == "heard again");
  r.run(0.6);
  CHECK(r.sleep().state == State::Live);
  // Armed: calm, before any key.
  r.ready(r.f.mos);
  for (int k = 0; k < 200 && r.a->link->trackSleep(r.f.mos).state != State::Asleep; ++k) r.run(0.1);
  REQUIRE(r.a->link->trackSleep(r.f.mos).state == State::Asleep);
  r.edit(SetTrackArm{r.f.mos, true});
  r.run(4.5);
  CHECK(r.a->link->trackSleep(r.f.mos).state == State::Live);
  CHECK(r.a->link->trackSleep(r.f.mos).why == "armed");
}

// CP.6a: an understudy's project lowers the other tracks with the options the running one was lowered with (ProjectLink::lowerOptions).
// The ring of a knob that a cable moves (AQ.8) was missing there: that knob's track came out as another one, "another track reads its
// circuit", and no other track of the song could sleep.
TEST_CASE("CP.6a sleep: a track falls asleep beside one with a knob that a cable moves") {
  DeviceId gain;
  Rig r("neighbour", [&](playback_fixture::Fixture& f) {
    const DeviceId lfo = test_blocks::addModule(f.store, f.mos, "lfo", ops::kOffPath);
    const DeviceId utility = test_blocks::appendAfter(f.store, f.mos, std::string(kModuleItemPrefix) + "utility");
    gain = test_blocks::member(*f.snap(), utility, "Gain");
    REQUIRE(gain.valid());
    REQUIRE(f.store.dispatch(AddWire{Wire{f.store.ids().wire(), lfo, "y", gain, std::string(kValueParam), 0.4, WireReducer::Sum, {}, WireLaw::Depth, true}}).ok());
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  // The knob has its ring.
  const views::ModTarget knob{gain, std::string(kValueParam)};
  views::ModSweep sweep;
  r.a->link->readModulation(std::span(&knob, 1), std::span(&sweep, 1));
  r.run(0.3);
  r.a->link->readModulation(std::span(&knob, 1), std::span(&sweep, 1));
  CHECK(sweep.known);
  r.ready(r.f.lead);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  r.run(5.0);  // over a seam
  CHECK(r.sleep().state == State::Asleep);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(r.a->violations == 0);
}

// CP.6a: what a track that nobody hears plays on two laps is nobody's business. Echoes that come back at 0.995 take minutes to be the
// same every lap: no full render of it settles.
TEST_CASE("CP.6a sleep: laps that do not settle keep a track live while it is heard, not while it is muted" * doctest::test_suite("slow")) {
  bool known = false;
  SUBCASE("muted from the start") {}
  SUBCASE("found out while it was heard") { known = true; }
  Rig r("unsettled", [](playback_fixture::Fixture& f) { echoes(f, 0.995); }, true);
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  if (known) {
    REQUIRE_MESSAGE(r.a->link->requestSleep(r.f.lead), r.sleep().why);
    r.settle();
    CHECK(r.sleep().state == State::Live);
    CHECK_FALSE(r.sleep().asked);
    CHECK_MESSAGE(r.sleep().why.find("different every time around") != std::string::npos, r.sleep().why);
    CHECK(r.sleep().stats.laps > 8);
  }
  r.edit(SetTrackMute{r.f.lead, true});
  r.run(0.1);
  r.ready(r.f.lead);
  CHECK(r.sleep().stats.laps == 2);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 3.0);
  // An edit while it is muted: two laps again, no full render first.
  const uint64_t renders = r.a->link->freezeService()->stats().started;
  const Track* lead = findTrackPtr(*r.f.snap(), r.f.lead);
  r.edit(RemoveNotes{ClipRef{r.f.lead, r.f.leadClip}, {keyOf(*lead->clips.front().clip->notes.begin())}});
  r.run(0.6);
  CHECK(r.sleep().state == State::Live);
  CHECK(r.sleep().why == "edited");
  r.both([](app::ProjectLink& l) { l.stop(); });
  r.run(0.1);
  r.ready(r.f.lead);
  CHECK(r.sleep().stats.laps == 2);
  CHECK(r.a->link->freezeService()->stats().started == renders + 1);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 3.0);
  // Heard again: live at once.
  r.edit(SetTrackMute{r.f.lead, false});
  CHECK(r.sleep().why == "heard again");
  r.run(0.6);
  CHECK(r.sleep().state == State::Live);
  CHECK(r.a->violations == 0);
}

// CP.6b: a muted group silences its members, unless something of them leaves before the mute. By the wires, not by a list of cases.
TEST_CASE("CP.6b sleep: a member of a muted group is not heard, unless a way leaves it before the mute") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  auto edit = [&](Command c) {
    const Status st = f.store.dispatch(playback_fixture::inUnits(f.store, std::move(c)));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  };
  using app::Unheard;
  auto why = [&](TrackId t) { return app::whyUnheard(*f.snap(), *findTrackPtr(*f.snap(), t), nullptr); };
  auto wire = [&](auto set) {
    Wire w;
    w.id = f.store.ids().wire();
    set(w);
    edit(AddWire{w});
  };
  CHECK(why(f.mos) == Unheard::No);
  CHECK(why(f.lead) == Unheard::No);
  edit(SetTrackMute{f.grp, true});
  CHECK(why(f.mos) == Unheard::Muted);
  CHECK(why(f.lead) == Unheard::No);
  SUBCASE("the group is heard again") {
    edit(SetTrackMute{f.grp, false});
    CHECK(why(f.mos) == Unheard::No);
  }
  SUBCASE("a lane moves the group's mute") {
    AutomationLane l;
    l.id = f.store.ids().lane();
    l.param = ParamRef::track(ParamKind::TrackMute, f.grp);
    l.points = {{0, 1.0f, 0.0f, f.store.ids().breakpoint()}, {4 * kPpq, 0.0f, 0.0f, f.store.ids().breakpoint()}};
    edit(AddAutomationLane{f.grp, std::make_shared<const AutomationLane>(std::move(l))});
    CHECK(why(f.mos) == Unheard::No);
  }
  SUBCASE("its own send") {
    edit(SetSendLevel{f.mos, f.echo, -30.0f});
    CHECK(why(f.mos) == Unheard::No);
    edit(SetTrackMute{f.echo, true});  // into a return that nobody hears either
    CHECK(why(f.mos) == Unheard::Muted);
    edit(SetTrackMute{f.echo, false});
    edit(SetSendLevel{f.mos, f.echo, kMinVolumeDb});
    CHECK(why(f.mos) == Unheard::Muted);
  }
  SUBCASE("a lane on its send") {
    AutomationLane l;
    l.id = f.store.ids().lane();
    l.param = ParamRef::track(ParamKind::TrackSend, f.mos, f.echo);
    l.points = {{0, kMinVolumeDb, 0.0f, f.store.ids().breakpoint()}, {4 * kPpq, -6.0f, 0.0f, f.store.ids().breakpoint()}};
    edit(AddAutomationLane{f.mos, std::make_shared<const AutomationLane>(std::move(l))});
    CHECK(why(f.mos) == Unheard::No);
  }
  SUBCASE("the group's send closes with its mute, a Send X block in the group does not") {
    edit(SetSendLevel{f.grp, f.echo, 0.0f});
    CHECK(why(f.mos) == Unheard::Muted);
    Device d = *makeDevice(f.store.ids().device(), std::string(kBusSendDevice), DeviceKind::AudioEffect);
    d.settings.push_back({std::string(kBusSetting), static_cast<double>(f.echo.value)});
    edit(AddDevice{f.grp, std::make_shared<const Device>(std::move(d)), kAppend});
    CHECK(why(f.mos) == Unheard::No);
  }
  SUBCASE("a cable out of the group's effect") {
    const DeviceId from = test_blocks::appendAfter(f.store, f.grp, std::string(kModuleItemPrefix) + "utility");
    const DeviceId to = test_blocks::appendAfter(f.store, f.lead, std::string(kModuleItemPrefix) + "utility");
    CHECK(why(f.mos) == Unheard::Muted);  // (its cables stay inside the group)
    wire([&](Wire& w) { w.from = from, w.to = to; });
    CHECK(why(f.mos) == Unheard::No);
  }
  SUBCASE("another track records it") {
    const TrackId take = f.store.ids().track();
    edit(AddTrack{playback_fixture::track(take, TrackKind::Audio, "Take"), {}, kAppend});
    wire([&](Wire& w) { w.mixerOut = f.mos, w.recordInput = take; });
    CHECK(why(f.mos) == Unheard::No);
  }
  SUBCASE("routed out of the group; into a group in the group") {
    edit(SetTrackOutput{f.mos, Output{OutputKind::Master, {}}});
    CHECK(why(f.mos) == Unheard::No);
    edit(SetTrackOutput{f.mos, Output{}});
    const TrackId inner = f.store.ids().track();
    edit(AddTrack{playback_fixture::track(inner, TrackKind::Group, "Inner"), f.grp, kAppend});
    edit(MoveTrack{f.mos, inner, kAppend});
    CHECK(why(f.mos) == Unheard::Muted);
    edit(SetSendLevel{inner, f.echo, 0.0f});  // (the inner group is not muted: its send is open)
    CHECK(why(f.mos) == Unheard::No);
  }
}

TEST_CASE("CP.6b sleep: a member of a muted group sleeps although it plays by chance; its send, and the group's mute, wake it") {
  Rig r("muted_group", [](playback_fixture::Fixture& f) {
    const NoteKey key = keyOf(*findTrackPtr(*f.snap(), f.mos)->clips.front().clip->notes.begin());
    REQUIRE(f.store.dispatch(SetNoteProperty{ClipRef{f.mos, f.mosClip}, {key}, NoteProperty::VelocityRange, 20.0f}).ok());
  });
  const auto mos = [&] { return r.a->link->trackSleep(r.f.mos); };
  const auto falls = [&] {
    r.both([](app::ProjectLink& l) { l.stop(); });
    r.run(0.1);
    r.ready(r.f.mos);
    r.both([](app::ProjectLink& l) { l.play(0); });
    for (int k = 0; k < 60 && mos().state != State::Asleep; ++k) r.run(0.05);
    REQUIRE_MESSAGE(mos().state == State::Asleep, mos().why);
  };
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  CHECK_FALSE(r.a->link->requestSleep(r.f.mos));
  CHECK(mos().why == "note chance");
  r.edit(SetTrackMute{r.f.grp, true});
  r.run(0.1);
  falls();
  r.edit(SetSendLevel{r.f.mos, r.f.echo, -6.0f});
  CHECK(mos().why == "heard again");
  r.run(0.6);
  CHECK(mos().state == State::Live);
  r.edit(SetSendLevel{r.f.mos, r.f.echo, kMinVolumeDb});
  falls();
  r.edit(SetTrackMute{r.f.grp, false});
  CHECK(mos().why == "heard again");
  r.run(0.6);
  CHECK(mos().state == State::Live);
  CHECK(r.a->violations == 0);
}

TEST_CASE("CP.6b sleep: who is heard is worked out once per edit, however many sleep") {
  Rig r("muted_group_cost", [](playback_fixture::Fixture& f) {
    REQUIRE(f.store.dispatch(SetSendLevel{f.lead, f.echo, kMinVolumeDb}).ok());
    REQUIRE(f.store.dispatch(MoveTrack{f.lead, f.grp, kAppend}).ok());
    REQUIRE(f.store.dispatch(SetTrackMute{f.grp, true}).ok());
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  const auto sleeps = [&](TrackId t) { return r.a->link->trackSleep(t).state == State::Asleep; };
  const auto falls = [&](TrackId t, TrackId too) {
    r.both([](app::ProjectLink& l) { l.stop(); });
    r.run(0.1);
    r.ready(t);
    r.both([](app::ProjectLink& l) { l.play(0); });
    for (int k = 0; k < 60 && !(sleeps(t) && sleeps(too)); ++k) r.run(0.05);
    REQUIRE_MESSAGE(sleeps(t), r.a->link->trackSleep(t).why);
    REQUIRE_MESSAGE(sleeps(too), r.a->link->trackSleep(too).why);
  };
  const auto walks = [&] { return r.a->link->unheardWalks(); };
  float db = -3.0f;
  const auto edit = [&] {  // of a track that neither sleeps nor plays into the group
    const uint64_t before = walks();
    r.edit(SetTrackVolume{r.f.muted, db -= 1.0f});
    r.paced(0.3);  // (the sleepers are looked at every 0.1 s of the clock)
    return walks() - before;
  };
  falls(r.f.mos, r.f.mos);
  const uint64_t one = edit();
  CHECK(one > 0);
  const uint64_t still = walks();
  r.paced(1.0);
  CHECK(walks() == still);
  falls(r.f.lead, r.f.mos);
  CHECK(edit() == one);
}

// VS.19: a solo that is only listened to (ViewContext::listen): whom it silences is no more to be put to sleep for that, whom it lets
// be heard is woken.
TEST_CASE("VS.19 sleep: who is only listened to: a track that sleeps because it is not heard is woken, one it silences goes on sleeping") {
  bool soloed = false;
  SUBCASE("nobody is soloed in the project") {}
  SUBCASE("another is: it may sleep only because of that") { soloed = true; }
  Rig r("listening", [&](playback_fixture::Fixture& f) {
    if (!soloed) return;
    REQUIRE(f.store.dispatch(SetTrackSolo{f.mos, true}).ok());
    const NoteKey key = keyOf(*findTrackPtr(*f.snap(), f.lead)->clips.front().clip->notes.begin());
    REQUIRE(f.store.dispatch(SetNoteProperty{ClipRef{f.lead, f.leadClip}, {key}, NoteProperty::VelocityRange, 20.0f}).ok());
  });
  views::ViewContext ctx(*r.a->link);
  ctx.store().reset(r.f.snap());
  r.a->link->attach(ctx);
  const std::vector<TrackId> mos{r.f.mos}, lead{r.f.lead};
  const auto unheard = [&](const std::vector<TrackId>* to) { return app::trackUnheard(*r.f.snap(), *findTrackPtr(*r.f.snap(), r.f.lead), to); };
  CHECK(unheard(nullptr) == soloed);
  CHECK(unheard(&mos) == soloed);
  CHECK_FALSE(unheard(&lead));
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  ctx.listen(mos);
  r.run(0.5);
  CHECK(r.sleep().state == State::Asleep);
  ctx.listen(lead);
  CHECK((r.sleep().why == "heard again") == soloed);
  r.run(0.6);
  CHECK(r.sleep().state == (soloed ? State::Live : State::Asleep));
  r.a->link->detach();
}

TEST_CASE("AF.2 sleep: a muted track with a Send X block does not sleep: its bus still gets the signal") {
  Rig r("muted_send", [](playback_fixture::Fixture& f) {
    Device d = *makeDevice(f.store.ids().device(), std::string(kBusSendDevice), DeviceKind::AudioEffect);
    d.settings.push_back({std::string(kBusSetting), static_cast<double>(f.echo.value)});
    REQUIRE(f.store.dispatch(AddDevice{f.lead, std::make_shared<const Device>(std::move(d)), kAppend}).ok());
    REQUIRE(f.store.dispatch(SetTrackMute{f.lead, true}).ok());
  });
  r.run(0.1);
  CHECK_FALSE(r.a->link->requestSleep(r.f.lead));
  CHECK(r.sleep().why.find(app::toText(app::StayLive::Cable)) != std::string::npos);
  // FZ.6: a solo elsewhere closes the block as well: still no sleep (the solo may end at any time).
  r.edit(SetTrackSolo{r.f.mos, true});
  r.run(0.5);
  CHECK_FALSE(r.a->link->requestSleep(r.f.lead));
}

// CP.6s: what a return hears of a sleeping track is its render through its own sends, as they stand now.
TEST_CASE("CP.6s sleep: a send fader moved while its track sleeps, and a lane on it, are heard in the return as live") {
  bool lane = false;
  SUBCASE("the fader") {}
  SUBCASE("a lane") { lane = true; }
  Rig r(lane ? "send_lane" : "send", [&](playback_fixture::Fixture& f) {
    if (!lane) return;
    AutomationLane l;
    l.id = f.store.ids().lane();
    l.param = ParamRef::track(ParamKind::TrackSend, f.lead, f.echo);
    l.points = {{0, -24.0f, 0.0f, f.store.ids().breakpoint()}, {2 * kPpq, 0.0f, 0.0f, f.store.ids().breakpoint()}, {6 * kPpq, -12.0f, 0.0f, f.store.ids().breakpoint()}};
    REQUIRE(f.store.dispatch(AddAutomationLane{f.lead, std::make_shared<const AutomationLane>(std::move(l))}).ok());
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  r.a->track = r.b->track = r.f.echo;  // (what is compared from here on: the return's own out)
  size_t from = r.a->bus.size();
  r.run(4.5);
  CHECK(r.nullDb(from) <= -60.0);
  if (!lane) {
    from = r.a->bus.size();
    r.edit(SetSendLevel{r.f.lead, r.f.echo, 0.0f});
    r.run(1.0);
    r.edit(SetSendLevel{r.f.lead, r.f.echo, -20.0f});
    r.run(3.5);
    CHECK(r.nullDb(from) <= -60.0);
  }
  CHECK(r.sleep().state == State::Asleep);
  CHECK(r.a->violations == 0);
}

// (AF.4: the one that hears used to be rendered first and refused after it, at every try.)
TEST_CASE("AF.4 sleep: a track that hears another by a cable, and the one it hears, are refused before anything is rendered") {
  bool band = false;
  SUBCASE("into any block") {}
  SUBCASE("into the sidechain of a dynamic EQ band") { band = true; }
  Rig r(band ? "reads_band" : "reads", [&](playback_fixture::Fixture& f) {
    if (band) return (void)dynamicBand(f, f.mos);
    Wire w;
    w.from = test_blocks::appendAfter(f.store, f.mos, "atom:tanh");
    w.to = test_blocks::appendAfter(f.store, f.lead, "atom:sub");
    w.param = "b";
    test_blocks::dispatchEdit(f.store, ops::connect(*f.snap(), f.store.ids(), w));
  });
  r.run(0.1);
  auto refused = [&](TrackId t, app::StayLive why) {
    CHECK_FALSE(r.a->link->requestSleep(t));
    CHECK(r.a->link->trackSleep(t).why == app::toText(why));
    REQUIRE(r.a->link->waitForFreeze(60.0));
    r.run(0.1);
    CHECK(r.a->link->trackSleep(t).state == State::Live);
  };
  refused(r.f.lead, app::StayLive::Reads);
  refused(r.f.mos, app::StayLive::Sidechain);
  r.edit(SetTrackMute{r.f.lead, true});  // muted as well
  r.run(0.1);
  refused(r.f.lead, app::StayLive::Reads);
  CHECK(r.a->link->freezeService()->stats().started == 0);
}

TEST_CASE("AF.2 sleep: no folder to write into, a render that vanished, an edit during the render: it stays live") {
  Rig r("faults");
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  SUBCASE("cannot write") {
    fs::create_directories(r.dir);
    std::ofstream(r.dir / "cache") << "a file where the folder should be";
    CHECK(r.a->link->requestSleep(r.f.lead));
    REQUIRE(r.a->link->waitForFreeze(60.0));
    r.run(0.1);
    CHECK(r.sleep().state == State::Live);
    CHECK_FALSE(r.sleep().asked);
    CHECK_FALSE(r.sleep().why.empty());
  }
  SUBCASE("an edit during the render") {
    CHECK(r.a->link->requestSleep(r.f.lead));
    CHECK(r.sleep().state == State::Rendering);
    r.edit(SetTempoMap{{TempoPoint{0, 100.0}}});
    CHECK(r.sleep().state == State::Live);
    REQUIRE(r.a->link->waitForFreeze(60.0));
    r.run(0.1);
    CHECK(r.sleep().state == State::Live);
    std::error_code ec;
    CHECK((!fs::exists(r.dir / "cache" / "sleep") || fs::is_empty(r.dir / "cache" / "sleep", ec)));
  }
  SUBCASE("found again, and its file gone") {
    r.ready(r.f.lead);
    CHECK_FALSE(r.sleep().cached);
    r.a->link->requestWake(r.f.lead, true);
    r.run(0.1);
    CHECK(r.sleep().state == State::Live);
    r.ready(r.f.lead);
    CHECK(r.sleep().cached);
    r.a->link->requestWake(r.f.lead, true);
    r.run(0.3);
    r.a->link->collect();
    for (const auto& e : fs::directory_iterator(r.dir / "cache" / "sleep"))
      if (e.path().extension() == ".wav") fs::resize_file(e.path(), 10);  // (a broken file)
    CHECK(r.a->link->requestSleep(r.f.lead));
    r.settle();
    CHECK(r.sleep().state == State::Live);
    CHECK_FALSE(r.sleep().why.empty());
  }
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.run(3.0);
  CHECK(r.nullDb(from) <= -100.0);
}

// Audit 12-24 app-4: nothing ends a hold while the project is behind another: the render, and the whole link it runs on, stayed.
TEST_CASE("app-4 sleep: a project that goes behind another keeps no half made render; shown again, the track sleeps") {
  Rig r("behind");
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.run(0.1);
  app::ProjectLink& link = *r.a->link;
  REQUIRE(link.requestSleep(r.f.lead));
  for (int k = 0; k < 20000 && link.freezeService()->stats().started == 0; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  link.holdBackgroundRenders(true);  // (a render that has ended by now keeps nothing either)
  link.park([&] { link.engine().audioOffline(); });
  bool still = false;
  for (int k = 0; k < 20000 && !still; ++k) {
    const auto s = link.freezeService()->stats();
    still = s.cancelled + s.finished + s.failed == s.started;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(still);
  link.unpark();
  link.engine().audioOnline();
  link.holdBackgroundRenders(false);
  r.settle();
  CHECK_MESSAGE(r.sleep().state == State::Ready, r.sleep().why);
}

TEST_CASE("AF.2 sleep: a view that shows its circuit wakes it calmly (no seam); an edit during that wait makes it urgent") {
  for (const bool edited : {false, true}) {
    CAPTURE(edited);
    Rig r(edited ? "shown_edit" : "shown", echo);
    bool shown = false;
    r.a->link->setInsideShown([&](std::vector<TrackId>& v) {
      if (shown) v.push_back(r.f.lead);
    });
    r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
    r.ready(r.f.lead);
    size_t from = r.a->bus.size();
    r.both([](app::ProjectLink& l) { l.play(0); });
    r.until(State::Asleep, 40.0);
    r.run(0.3);
    shown = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(120));  // (asked every 0.1 s of wall time)
    r.run(1.0);
    CHECK(r.sleep().state == State::Waking);  // hidden: it waits for its echoes
    if (edited) {
      r.edit(SetTempoMap{{TempoPoint{0, 90.0}}});
      r.run(0.6);
      CHECK(r.sleep().state == State::Live);
    } else {
      r.until(State::Live, 30.0);
      r.run(1.0);
      CHECK(r.nullDb(from) <= -60.0);
      CHECK(r.sleep().why == "on screen");
    }
    CHECK(r.a->violations == 0);
  }
}

// Twelve more tracks, every one asleep, then all touched at once, twice (an edit of the tempo and its undo).
TEST_CASE("AF.2 sleep: a whole project asleep: a tempo change and its undo wake all at once, no render meanwhile") {
  std::vector<TrackId> all;
  Rig r("whole", [&](playback_fixture::Fixture& f) {
    all = {f.lead, f.mos};
    for (int k = 0; k < 12; ++k) {
      const TrackId t = f.store.ids().track();
      REQUIRE(f.store.dispatch(playback_fixture::midiWithInstrument(f.store.ids(), t, "T" + std::to_string(k))).ok());
      std::vector<Note> n;
      for (int i = 0; i < 8; ++i) n.push_back(playback_fixture::note(f.store.ids(), i * kPpq, kPpq / 2, (i * 3 + k) % 12, 0, 90.0f));
      REQUIRE(f.store.dispatch(AddClip{t, playback_fixture::clip(f.store.ids(), 0, 2 * kTicksPerWhole, std::move(n), "c")}).ok());
      all.push_back(t);
    }
    playback_fixture::wireSeries(f.store);
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  auto in = [&](State s) { return std::count_if(all.begin(), all.end(), [&](TrackId t) { return r.a->link->trackSleep(t).state == s; }); };
  for (const TrackId t : all) r.ready(t);
  r.both([](app::ProjectLink& l) { l.play(0); });
  for (int k = 0; k < 200 && in(State::Asleep) < static_cast<int64_t>(all.size()); ++k) r.run(0.1);
  REQUIRE(in(State::Asleep) == static_cast<int64_t>(all.size()));
  r.run(0.5);
  r.edit(SetTempoMap{{TempoPoint{0, 90.0}}});
  for (const TrackId t : all) CHECK(r.a->link->requestSleep(t));  // asked again at once: rendered only when all are live
  r.run(0.1);
  CHECK(in(State::Waking) == static_cast<int64_t>(all.size()));
  CHECK(r.f.store.undo());
  r.a->link->flush();
  r.b->link->flush();
  r.run(0.7);
  CHECK(in(State::Asleep) + in(State::Waking) == 0);
  r.run(4.5);
  const size_t from = r.a->bus.size();
  r.run(3.0);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(r.a->violations == 0);
}

TEST_CASE("AF.2 sleep: with the compile thread, asleep and awake as without it") {
  Rig r("threaded", nullptr, false, true);
  REQUIRE(r.a->link->requestSleep(r.f.lead));  // (a refusal while the first compile runs is "ask again")
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  r.run(4.0);
  r.a->link->requestWake(r.f.lead, false);
  r.run(0.1);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  r.until(State::Live, 30.0);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(r.a->violations == 0);
}

namespace {
struct Gate {  // holds a worker thread where it stands
  std::mutex m;
  std::condition_variable cv;
  bool shut = false;
  static void wait(void* self) {
    auto* g = static_cast<Gate*>(self);
    std::unique_lock lock(g->m);
    g->cv.wait(lock, [&] { return !g->shut; });
  }
  void set(bool on) {
    {
      std::lock_guard lock(m);
      shut = on;
    }
    cv.notify_all();
  }
};
// The lap sounds to its end: a note held from 2.5 s over the last beat.
void held(playback_fixture::Fixture& f) {
  Note n = playback_fixture::note(f.store.ids(), 5 * kPpq, 3 * kPpq - kPpq / 16, 7);
  REQUIRE(f.store.dispatch(AddNotes{ClipRef{f.lead, f.leadClip}, {n}}).ok());
}
// Renders are played from the disk but for the first 1/12 s, up to 2 s of them (one channel) loaded ahead.
void fromDisk(app::LinkConfig& c) {
  c.pool.residentLimitBytes = 0;
  c.pool.headFrames = 4096;
  c.pool.ringFloats = 96000;
}
struct Reopen {  // (declared after what waits for the thread: a failed test must not wait for ever)
  Gate& g;
  ~Reopen() { g.set(false); }
};
}  // namespace

TEST_CASE("AF.2 sleep: the disk stops while a streamed render plays: awake before what is loaded ends, nothing missing" * doctest::test_suite("slow")) {
  // 4 s of loop from the disk but for the first 1/12 s, 2 s of it loaded ahead (its stream begins 0.5 s before the seam).
  for (const double stallAt : {0.4, 3.45}) {  // s of the lap: in the middle; right before the next lap's stream is claimed
    CAPTURE(stallAt);
    Gate disk;
    Rig r("starved", held, false, false, [&](app::LinkConfig& c) {
      fromDisk(c);
      c.pool.beforeDiskPass = &Gate::wait;
      c.pool.diskUser = &disk;
    });
    Reopen reopen{disk};
    r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
    r.ready(r.f.lead);
    REQUIRE(r.sleep().channels == 1);
    const size_t zero = r.a->bus.size();
    r.both([](app::ProjectLink& l) { l.play(0); });
    auto lap = [&] { return std::fmod(static_cast<double>(r.a->bus.size() - zero) / kSr, 4.0); };
    for (int k = 0; k < 80 && r.sleep().state != State::Asleep; ++k) r.paced(0.1);
    REQUIRE_MESSAGE(r.sleep().state == State::Asleep, r.sleep().why);
    // A whole lap from the disk: healthy, it sleeps on.
    r.paced(4.2);
    CHECK(r.sleep().state == State::Asleep);
    REQUIRE(r.a->link->samplePool().stats().diskReads > 0);
    while (std::fabs(lap() - stallAt) > 0.02) r.paced(0.01);
    const uint64_t before = r.a->link->diskUnderruns();
    CHECK(before == 0);
    const size_t from = r.a->bus.size();
    disk.set(true);
    double took = 0.0;
    for (; took < 6.0 && r.sleep().state != State::Live; took += 0.02) r.paced(0.02);
    MESSAGE("disk stopped at " << stallAt << " s of the lap: live after " << took << " s, deepest hole " << r.holeDb(from) << " dB");
    CHECK(r.sleep().state == State::Live);
    CHECK(r.sleep().why == "the disk is too slow");
    CHECK(r.a->link->diskUnderruns() == before);
    CHECK(r.holeDb(from) > -6.0);
    r.paced(1.0);
    CHECK(r.a->link->diskUnderruns() == before);
    disk.set(false);
    CHECK(r.a->violations == 0);
  }
}

// What is left: at a locate while it plays, past the head, nothing is loaded yet; the disk's first read fills it.
TEST_CASE("AF.2 sleep: a locate into the middle of a streamed render while it plays: it sleeps on after the disk's first read" * doctest::test_suite("slow")) {
  Rig r("locate_streamed", held, false, false, fromDisk);
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  for (int k = 0; k < 80 && r.sleep().state != State::Asleep; ++k) r.paced(0.1);
  REQUIRE_MESSAGE(r.sleep().state == State::Asleep, r.sleep().why);
  CHECK(r.a->link->diskUnderruns() == 0);
  for (const Ticks to : {5 * kPpq, 3 * kPpq, 6 * kPpq}) {
    const uint64_t before = r.a->link->diskUnderruns();
    r.both([&](app::ProjectLink& l) { l.locate(to); });
    r.paced(0.5);
    const double gap = static_cast<double>((r.a->link->diskUnderruns() - before) * kBlock) / kSr;
    MESSAGE("silence after the locate: " << gap * 1e3 << " ms");
    CHECK(gap < 0.1);
    CHECK(r.sleep().state == State::Asleep);
  }
}

TEST_CASE("AF.2 sleep: woken at the loop seam, urgently and calmly: no hole; from the next lap on as if it never slept") {
  for (const double before : {0.2, 0.02, 0.0}) {  // s before the seam
    for (const bool urgent : {true, false}) {
      CAPTURE(before);
      CAPTURE(urgent);
      Rig r("seam", held);
      r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
      r.ready(r.f.lead);
      const size_t zero = r.a->bus.size();
      r.both([](app::ProjectLink& l) { l.play(0); });
      r.until(State::Asleep, 3.0);
      const auto target = static_cast<size_t>((4.0 - before) * kSr);
      while (r.a->bus.size() - zero < target) r.run(0.0);
      const size_t from = r.a->bus.size();
      r.a->link->requestWake(r.f.lead, urgent);
      if (urgent) {
        r.run(0.5);
        CHECK(r.sleep().state == State::Live);
      } else {
        r.until(State::Live, 8.0);
      }
      while (r.a->bus.size() - zero < static_cast<size_t>(8.0 * kSr)) r.run(0.05);
      const size_t lap = r.a->bus.size();
      CHECK(r.holeDb(from) > -6.0);
      r.run(4.0);
      const double db = r.nullDb(urgent ? lap : from);
      MESSAGE(before << " s before the seam, " << std::string(urgent ? "urgent" : "calm") << ": " << db << " dB, hole " << r.holeDb(from) << " dB");
      CHECK(db <= -60.0);
      CHECK(r.a->violations == 0);
    }
  }
}

// AQ.23 / AQ.25: oversampled regions rest in silence and tell of their tails: the live side, cleared, runs hidden through
// the gaps of the song with its regions resting, unheard, and must come out of it as the side that never slept.
// While a track sleeps its note devices do not run: what they held when it fell asleep has ended since, its note-off unheard.
TEST_CASE("AF.4 sleep: woken in the middle of a note that a note device plays: it plays on, and nothing of an earlier lap") {
  bool held = true;
  SUBCASE("one note over the whole loop") {}
  SUBCASE("the notes that sounded when it fell asleep are over") { held = false; }
  Rig r(held ? "arp_held" : "arp_over", [&](playback_fixture::Fixture& f) {
    const auto& c = *findTrackPtr(*f.snap(), f.lead)->clips.front().clip;
    std::vector<NoteKey> all;
    for (const Note& n : c.notes) all.push_back(keyOf(n));
    REQUIRE(f.store.dispatch(RemoveNotes{ClipRef{f.lead, f.leadClip}, std::move(all)}).ok());
    std::vector<Note> n;
    if (held) n.push_back(playback_fixture::note(f.store.ids(), 0, 2 * kTicksPerWhole, 3, -1));
    else for (int32_t i = 0; i < 4; ++i) n.push_back(playback_fixture::note(f.store.ids(), i * kTicksPerWhole / 2, kTicksPerWhole / 2, 5 * i, -1));
    REQUIRE(f.store.dispatch(AddNotes{ClipRef{f.lead, f.leadClip}, std::move(n)}).ok());
    test_blocks::dispatchEdit(f.store, ops::addDevice(*f.snap(), f.store.ids(), f.lead, noteDevicePatch("arpeggiator"), DeviceKind::AudioEffect));
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  const size_t zero = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 30.0);
  // Over a seam at least, then into the middle of a note: 0.7 s of the loop.
  r.run(4.0);
  while (std::fabs(std::fmod(static_cast<double>(r.a->bus.size() - zero) / kSr, 4.0) - 0.7) > 0.005) r.run(0.0);
  r.edit(AddClip{r.f.lead, playback_fixture::clip(r.f.store.ids(), 100 * kTicksPerWhole, kTicksPerWhole,
                                                  {playback_fixture::note(r.f.store.ids(), 0, kPpq, 0)}, "far")});
  CHECK(r.sleep().state != State::Asleep);
  r.run(0.8);
  size_t from = r.a->bus.size();
  r.run(1.0);
  CHECK(r.nullDb(from) <= -60.0);
  r.run(1.0);
  from = r.a->bus.size();
  r.run(4.0);
  CHECK(r.nullDb(from) <= -60.0);
}

TEST_CASE("AF.2 sleep: an oversampled feedback loop, its regions resting while it wakes unheard: null asleep, calmly awake, and a lap after an urgent wake") {
  Rig r("oversampled", [](playback_fixture::Fixture& f) {
    const DeviceId tap = echo(f);
    REQUIRE(f.store.dispatch(SetDeviceSetting{tap, std::string(kGroupOversample), 2.0}).ok());  // 4x
    // One note at the start of the lap: the rest of it is the echoes and silence.
    const Track* lead = findTrackPtr(*f.snap(), f.lead);
    std::vector<NoteKey> keys;
    for (const Note& n : lead->clips.front().clip->notes)
      if (n.start != 0) keys.push_back(keyOf(n));
    REQUIRE(f.store.dispatch(RemoveNotes{ClipRef{f.lead, f.leadClip}, keys}).ok());
  });
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  r.run(4.0);
  r.a->link->requestWake(r.f.lead, false);
  r.until(State::Live, 12.0);
  CHECK(r.sleep().why == "asked to wake");
  r.run(4.0);
  CHECK(r.nullDb(from) <= -60.0);
  r.ready(r.f.lead);
  r.until(State::Asleep, 20.0);
  r.run(3.0);
  r.a->link->requestWake(r.f.lead, true);
  r.run(0.6);
  CHECK(r.sleep().state == State::Live);
  r.run(8.0);
  from = r.a->bus.size();
  r.run(4.0);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(r.a->violations == 0);
}

TEST_CASE("AF.2 sleep: a locate inside the loop: it sleeps on, no hole, and the next lap is the live one's") {
  Rig r("locate_inside");
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 3.0);
  const size_t from = r.a->bus.size();
  r.both([](app::ProjectLink& l) { l.locate(kPpq); });  // where a note starts
  r.run(1.0);
  CHECK(r.sleep().state == State::Asleep);
  CHECK(r.holeDb(from) > -6.0);
  r.run(3.0);
  const size_t lap = r.a->bus.size();
  r.run(4.0);
  CHECK(r.sleep().state == State::Asleep);
  CHECK(r.nullDb(lap) <= -60.0);
  CHECK(r.a->violations == 0);
}

TEST_CASE("AF.2 sleep: an edit wakes it while the edited circuit's compile is still running" * doctest::test_suite("slow")) {
  Gate jit;
  Rig r("jit_pending", nullptr, true, true, [&](app::LinkConfig& c) {
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = &jit;
  });
  Reopen reopen{jit};
  REQUIRE(r.a->link->waitForJit(120.0));
  REQUIRE(r.b->link->waitForJit(120.0));
  r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
  r.ready(r.f.lead);
  r.both([](app::ProjectLink& l) { l.play(0); });
  r.until(State::Asleep, 20.0);
  jit.set(true);
  const uint64_t built = r.a->link->jitStats().built;
  size_t from = r.a->bus.size();
  echo(r.f);  // (dispatched past edit(): several commands)
  r.a->link->flush();
  r.b->link->flush();
  for (int k = 0; k < 100 && r.sleep().state != State::Live; ++k) {
    r.run(0.02);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));  // (the clear runs on the compile thread)
  }
  CHECK(r.sleep().state == State::Live);
  CHECK(r.sleep().why == "edited");
  CHECK(r.a->link->jitStats().built == built);  // still held
  r.run(1.0);
  CHECK(r.holeDb(from) > -6.0);
  jit.set(false);
  REQUIRE(r.a->link->waitForJit(120.0));
  REQUIRE(r.b->link->waitForJit(120.0));
  r.run(12.0);  // (the echoes of both fade in the same way)
  from = r.a->bus.size();
  r.run(4.0);
  const double db = r.nullDb(from);
  MESSAGE("after the compile " << db << " dB");
  CHECK(db <= -60.0);
  CHECK(r.a->violations == 0);
}

// What a sleep request costs in the background and what it saves, on a real song: every track that may sleep of the song
// with the Delay Tap network (12-16_17-10-24; PQ_AF_ONLY=<part of a folder's name>: another), asleep all at once and
// compared with the same song live, then woken all at once by an edit. A copy of the project is played.
TEST_CASE("AF.2 song: a user's song with every eligible track asleep: null, cost, then all awake at once" * doctest::test_suite("slow")) {
  const char* only = std::getenv("PQ_AF_ONLY");
  std::string from;
  for (const std::string& d : pq::test::userProjectDirs())
    if (d.find(only != nullptr ? only : "2026-12-16_17-10-24") != std::string::npos) from = d;
  if (from.empty()) {
    MESSAGE("the song is not here: skipped");
    return;
  }
  const fs::path dir = freshDir("song_user");
  fs::copy(from, dir, fs::copy_options::recursive);
  auto loaded = loadProject(dir.string());
  REQUIRE(loaded.ok());
  DocumentStore store(loaded->project);
  const Project& p = *loaded->project;
  auto made = jit::Compiler::create({});
  REQUIRE(made.ok());
  auto link = [&] {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.freeze = true;
    c.jitBackend = compile::jitUnitBackend(made->get(), true);
    c.jitThreads = 2;
    c.projectDir = dir.string();
    auto l = app::ProjectLink::create(c, loaded->project);
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    REQUIRE((*l)->waitForJit(300.0));
    return std::move(l.value());
  };
  std::unique_ptr<app::ProjectLink> a = link(), b = link();
  const ListenerId sub = store.subscribe([&](const StoreEvent& e) {
    a->onDocumentChange(e);
    b->onDocumentChange(e);
  });
  // Eight bars where the most tracks play.
  Ticks at = 0;
  size_t most = 0;
  int64_t first = 0;
  for (int64_t bar = 0; bar < 400; ++bar) {
    size_t n = 0;
    const Ticks x = p.timeline->sigMap.barToTicks(bar);
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const ClipSlot& s : t.clips)
        n += s.start() <= x && x < s.end() && s.active() && (s.isAudio() || s.clip->notes.size() > 0) ? 1u : 0u;
    });
    if (n > most) most = n, at = x, first = bar;
  }
  const views::TransportLoop loop{at, p.timeline->sigMap.barToTicks(first + 8), true};
  std::vector<float> l(64), r(64);
  std::vector<TrackId> tracks;
  int64_t time = 0;
  struct Null {
    double peak = 0.0, diff = 0.0, own = 0.0, live = 0.0;  // (own, live: energies)
  };
  std::vector<Null> nulls;
  double cpu[2] = {0.0, 0.0};  // measured ticks of a's and b's blocks
  uint64_t slowest[2] = {0, 0};
  auto block = [&](app::ProjectLink& x, int k) {
    float* out[2] = {l.data(), r.data()};
    engine::AudioBlock ab;
    ab.out = out;
    ab.numOut = 2;
    ab.frames = 64;
    ab.frameTime = time;
    const auto t0 = std::chrono::steady_clock::now();
    {
      DenormalGuard dg;
      x.engine().process(ab);
    }
    const auto ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    cpu[k] += static_cast<double>(ns);
    slowest[k] = std::max(slowest[k], ns);
  };
  auto run = [&](double seconds) {
    for (uint32_t k = 0, n = static_cast<uint32_t>(seconds * kSr / 64.0); k < n; ++k, time += 64) {
      block(*a, 0);
      block(*b, 1);
      for (size_t t = 0; t < tracks.size(); ++t) {
        const float* x = a->engine().program()->bus(a->trackOutBus(tracks[t]), 0);
        const float* y = b->engine().program()->bus(b->trackOutBus(tracks[t]), 0);
        for (int f = 0; f < 64; ++f) {
          nulls[t].peak = std::max(nulls[t].peak, std::fabs(static_cast<double>(y[f])));
          nulls[t].diff = std::max(nulls[t].diff, std::fabs(static_cast<double>(x[f]) - y[f]));
          nulls[t].own += static_cast<double>(x[f]) * x[f];
          nulls[t].live += static_cast<double>(y[f]) * y[f];
        }
      }
      if (k % 8 == 0) {
        (void)a->playhead();
        (void)b->playhead();
      }
    }
  };
  a->setLoop(loop);
  b->setLoop(loop);
  run(0.1);
  std::vector<TrackId> may;
  for (const auto& t : a->readTrackAwake())
    if (t.may()) may.push_back(t.track);
  REQUIRE_FALSE(may.empty());
  for (const TrackId t : may) {
    if (!a->requestSleep(t)) {
      MESSAGE("track " << t.value << " refused: " << a->trackSleep(t).why);
      continue;
    }
    REQUIRE(a->waitForFreeze(900.0));
    for (int k = 0; k < 6 && a->trackSleep(t).state == State::Rendering; ++k) {
      REQUIRE(a->waitForFreeze(60.0));
      run(0.02);
    }
    const auto s = a->trackSleep(t);
    const double minute = static_cast<double>(s.frames) / kSr / 60.0;
    std::printf("SLEEP track %u: %s; %u laps (last two %.0f dB), %.1f s of song rendered in %.2f s; understudy %.1f ms; %.1f MB per minute of song%s%s\n",
                t.value, s.state == State::Ready ? "ready" : "refused", s.stats.laps, s.stats.differenceDb, s.stats.seconds, s.renderSeconds, s.buildMs,
                s.frames != 0 ? static_cast<double>(s.frames) * s.channels * 4.0 / 1e6 / minute : 0.0, s.why.empty() ? "" : ": ", s.why.c_str());
    if (s.state == State::Ready) tracks.push_back(t);
  }
  REQUIRE_FALSE(tracks.empty());
  nulls.assign(tracks.size(), {});
  a->play(at);
  b->play(at);
  auto count = [&](State s) { return static_cast<size_t>(std::count_if(tracks.begin(), tracks.end(), [&](TrackId t) { return a->trackSleep(t).state == s; })); };
  double played = 0.0;
  for (; played < 240.0 && count(State::Asleep) < tracks.size(); played += 1.0) run(1.0);
  std::printf("SLEEP %zu of %zu asleep after %.0f s of song\n", count(State::Asleep), tracks.size(), played);
  for (const TrackId t : tracks)
    std::printf("SLEEP track %u: state %d, %.1f dB, cleared in %.1f ms %s\n", t.value, static_cast<int>(a->trackSleep(t).state),
                static_cast<double>(a->trackSleep(t).differenceDb), a->trackSleep(t).clearMs, a->trackSleep(t).why.c_str());
  CHECK(count(State::Asleep) > 0);
  cpu[0] = cpu[1] = 0.0;
  run(8.0);
  std::printf("SLEEP cost asleep %.2f %% of a core, live %.2f %%\n", cpu[0] / 8e7, cpu[1] / 8e7);
  for (size_t t = 0; t < tracks.size(); ++t) {
    const double db = 20.0 * std::log10(std::max(nulls[t].diff, 1e-30) / std::max(nulls[t].peak, 1e-30));
    std::printf("SLEEP track %u: asleep vs live %.1f dB (peak %.3f)\n", tracks[t].value, db, nulls[t].peak);
    if (nulls[t].peak > 1e-3) CHECK(db <= -55.0);
  }
  // All awake at once: the peak is the project with everything live, plus the understudies.
  cpu[0] = cpu[1] = 0.0;
  slowest[0] = slowest[1] = 0;
  Batch edit{"a clip far beyond the loop: every track is edited, none sounds different", {}};
  for (const TrackId t : tracks) {
    REQUIRE(findTrackPtr(p, t)->kind == TrackKind::Midi);
    edit.commands.push_back(AddClip{t, playback_fixture::clip(store.ids(), p.timeline->sigMap.barToTicks(2000), kTicksPerWhole,
                                                              {playback_fixture::note(store.ids(), 0, kPpq, 0)}, "far")});
  }
  REQUIRE(store.dispatch(edit).ok());
  nulls.assign(tracks.size(), {});
  for (int k = 0; k < 8; ++k) {
    nulls.assign(tracks.size(), {});
    run(0.05);
    for (size_t t = 0; t < tracks.size(); ++t)
      std::printf("SLEEP fade, %d ms after the edit: track %u %.1f dB against live\n", 50 * k + 50, tracks[t].value,
                  10.0 * std::log10(std::max(nulls[t].own, 1e-30) / std::max(nulls[t].live, 1e-30)));
  }
  std::printf("SLEEP waking all: %.2f %% of a core (live %.2f %%), slowest block %.2f ms (live %.2f ms)\n", cpu[0] / 4e6, cpu[1] / 4e6,
              static_cast<double>(slowest[0]) * 1e-6, static_cast<double>(slowest[1]) * 1e-6);
  CHECK(count(State::Asleep) + count(State::Waking) == 0);
  // Its tails come back: the sound and the cost of the project that never slept. (An urgent wake has only what was played
  // since: what a long echo or reverb is still missing is the level below the live one's here.)
  for (int k = 0; k < 16; ++k) {
    for (size_t t = 0; t < tracks.size(); ++t)
      std::printf("SLEEP %.1f s after the edit: track %u %.1f dB against live\n", 0.4 + 0.5 * k, tracks[t].value,
                  10.0 * std::log10(std::max(nulls[t].own, 1e-30) / std::max(nulls[t].live, 1e-30)));
    nulls.assign(tracks.size(), {});
    run(0.5);
  }
  for (int k = 0; k < 8; ++k) {
    cpu[0] = cpu[1] = 0.0;
    nulls.assign(tracks.size(), {});
    run(4.0);
    std::printf("SLEEP awake %2d s: %.2f %% of a core, live %.2f %%", 4 * k + 4, cpu[0] / 4e7, cpu[1] / 4e7);
    for (size_t t = 0; t < tracks.size(); ++t) std::printf("; track %u %.1f dB (peak %.3f)", tracks[t].value, 20.0 * std::log10(std::max(nulls[t].diff, 1e-30) / std::max(nulls[t].peak, 1e-30)), nulls[t].peak);
    std::printf("\n");
  }
  CHECK(cpu[0] > 0.7 * cpu[1]);
  for (const Null& n : nulls)
    if (n.peak > 1e-3) CHECK(n.diff < 3e-3 * n.peak);
  std::fflush(stdout);
  store.unsubscribe(sub);
  a.reset();
  b.reset();
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A stroke of the Visualizer's EQ brush is in the document only when its fit is found (doc::LateEdits): the track may have fallen
// asleep since it was painted.
TEST_CASE("FZ.5 sleep: a late EQ stroke that is finished while its track sleeps wakes it and is heard; its render is a new one") {
  for (const bool painted : {false, true}) {  // the first stroke of the track (it brings the EQ), one more into the same band
    CAPTURE(painted);
    auto stroke = [](playback_fixture::Fixture& f, double beat, double db) {
      BrushMask m(EqBrush{static_cast<double>(kPpq), 1.0, 1.0, db});
      m.moveTo(beat * static_cast<double>(kPpq), 400.0);
      auto e = ops::paintStroke(*f.snap(), f.store.ids(), f.lead, fitBrush(m));
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      return e->command;
    };
    Rig r(painted ? "late_more" : "late_first", [&](playback_fixture::Fixture& f) {
      if (painted) REQUIRE(f.store.dispatch(stroke(f, 1.5, -12.0)).ok());
    });
    r.both([](app::ProjectLink& l) { l.setLoop({0, 2 * kTicksPerWhole, true}); });
    r.ready(r.f.lead);
    r.both([](app::ProjectLink& l) { l.play(0); });
    r.run(0.1);
    const size_t plain = r.b->bus.size();
    r.until(State::Asleep, 20.0);
    r.run(4.5);
    test_support::FakeLateEdits late(r.f.store);
    late.add(stroke(r.f, 4.5, 12.0));
    r.run(0.5);
    CHECK(r.sleep().state == State::Asleep);  // it is not in the document yet
    const Snapshot before = r.f.snap();
    const size_t stroked = r.b->bus.size();
    (void)r.f.store.settled();
    REQUIRE(late.finished == 1);
    REQUIRE(r.f.snap() != before);
    r.both([](app::ProjectLink& l) { l.flush(); });
    CHECK(r.sleep().state != State::Asleep);
    r.run(0.6);
    CHECK(r.sleep().state == State::Live);
    CHECK(r.sleep().why == "edited");
    CHECK_FALSE(r.sleep().asked);
    r.run(4.0);  // (a lap: what the EQ held is gone)
    size_t from = r.a->bus.size();
    r.run(4.5);
    CHECK(r.nullDb(from) <= -60.0);
    // Asleep again: the render has the stroke in it.
    r.ready(r.f.lead);
    r.until(State::Asleep, 20.0);
    from = r.a->bus.size();
    r.run(4.5);
    CHECK(r.sleep().state == State::Asleep);
    CHECK(r.nullDb(from) <= -60.0);
    // ... which is heard: the bus is another than it was at the same places of the loop.
    constexpr size_t kLap = 4 * 48000;
    const size_t last = r.b->bus.size() - kLap, first = last - (last - plain) / kLap * kLap;  // (`plain`: 0.1 s in; whole laps before `last`)
    REQUIRE(first + kLap <= stroked);
    double diff = 0.0, peak = 0.0;
    for (size_t i = 0; i < kLap; ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(r.b->bus[first + i])));
      diff = std::max(diff, std::fabs(static_cast<double>(r.b->bus[first + i]) - r.b->bus[last + i]));
    }
    MESSAGE("the stroke: " << 20.0 * std::log10(diff / peak) << " dB of what was there");
    CHECK(diff > 0.05 * peak);
    CHECK(r.a->violations == 0);
  }
}
