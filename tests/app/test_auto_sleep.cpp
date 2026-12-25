// AF.3 (project_link_autosleep.cpp, sleep_policy.h): heavy tracks nobody touches fall asleep by themselves, through the
// playback link, with a clock of the test's own; and the folder their renders share.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/freeze_service.h"
#include "pq/app/project_link.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/parallel_test.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/main_path.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;
using Link = app::ProjectLink;
using State = Link::TrackSleepState;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kSr = 48000.0;
double gClock = 0.0;  // the policy's: song seconds played, plus what a test skips

struct Player {
  std::unique_ptr<Link> link;
  int64_t time = 0;
  uint64_t violations = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock), bus;
  TrackId track;
  void block(bool tick) {
    float* out[2] = {l.data(), r.data()};
    engine::AudioBlock b;
    b.out = out;
    b.numOut = 2;
    b.frames = kBlock;
    b.frameTime = time;
    const uint64_t before = alloc_trap::violationCount();
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(b);
    }
    violations += alloc_trap::violationCount() - before;
    time += kBlock;
    const float* x = link->engine().program()->bus(link->trackOutBus(track), 0);
    bus.insert(bus.end(), x, x + kBlock);
    if (tick) (void)link->playhead();
  }
};

struct Rig {
  playback_fixture::Fixture f;
  fs::path dir;
  Player a, b;  // a: may sleep; b: never
  ListenerId sub{};
  double load = 10.0;  // the CPU meter
  // `chord`: that many notes more on the lead, held for the whole loop, so that it costs something.
  explicit Rig(const std::string& name, int32_t chord = 0) : dir(fs::temp_directory_path() / ("pq_test_autosleep_" + name)) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    gClock = 0.0;
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    if (chord > 0) {
      std::vector<Note> notes;
      for (int32_t i = 0; i < chord; ++i) notes.push_back(playback_fixture::note(f.store.ids(), 0, 2 * kTicksPerWhole, 3 * i + 1, -1));
      REQUIRE(f.store.dispatch(AddNotes{ClipRef{f.lead, f.leadClip}, std::move(notes)}).ok());
    }
    for (Player* p : {&a, &b}) {
      app::LinkConfig c;
      c.compileThread = false;
      c.sleepAfterMs = 0.0f;
      c.jit = false;
      c.freeze = true;
      c.blockFrames = kBlock;
      c.projectDir = (dir / "song").string();
      c.sleepDir = (dir / "renders").string();
      c.policyClock = [] { return gClock; };
      auto made = Link::create(c, f.snap());
      REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
      p->link = std::move(made.value());
      p->link->setLoop({0, 2 * kTicksPerWhole, true});
      p->track = f.lead;
    }
    a.link->setEngineLoad([this] { return load; });
    sub = f.store.subscribe([this](const StoreEvent& e) {
      a.link->onDocumentChange(e);
      b.link->onDocumentChange(e);
    });
  }
  ~Rig() {
    f.store.unsubscribe(sub);
    a.link.reset();
    b.link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void on(float track, float project = 95.0f) {
    a.link->setAutoSleep({.on = true, .trackPercent = track, .projectPercent = project});
  }
  void edit(Command c) {
    const Status st = f.store.dispatch(playback_fixture::inUnits(f.store, std::move(c)));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    a.link->flush();
    b.link->flush();
  }
  // Whoever's it is: which track is the dearest, so the first, is measured, and the next one waits for its render.
  bool rendering() const {
    bool any = false;
    forEachTrack(*f.snap(), [&](const Track& t, const Track*) { any |= state(t.id) == State::Rendering; });
    return any;
  }
  // A render runs in wall time, the song does not: it is waited for.
  void run(double seconds) {
    for (uint32_t k = 0, n = static_cast<uint32_t>(seconds * kSr / kBlock) + 1; k < n; ++k) {
      gClock += kBlock / kSr;
      a.block(k % 8 == 7);
      b.block(k % 8 == 7);
      if (k % 8 == 7 && rendering()) REQUIRE(a.link->waitForFreeze(60.0));
    }
  }
  State state(TrackId t) const { return a.link->trackSleep(t).state; }
  bool until(TrackId t, State s, double seconds) {
    for (double at = 0.0; at < seconds && state(t) != s; at += 0.1) run(0.1);
    return state(t) == s;
  }
  double nullDb(size_t from) const {
    double peak = 0.0, diff = 0.0;
    for (size_t i = from; i < a.bus.size(); ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(b.bus[i])));
      diff = std::max(diff, std::fabs(static_cast<double>(a.bus[i]) - b.bus[i]));
    }
    REQUIRE(peak > 0.01);  // it sounds
    return 20.0 * std::log10(std::max(diff, 1e-30) / peak);
  }
  size_t files() const {
    size_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir / "renders", ec), end; !ec && it != end; it.increment(ec)) n += it->path().extension() == ".wav" ? 1u : 0u;
    return n;
  }
};

}  // namespace

TEST_CASE("AF.3 auto sleep: off, nothing sleeps; on, a heavy track nobody touches does, an edit wakes it (null)") {
  Rig r("song");
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  r.run(5.0);
  gClock += 1000.0;
  r.run(3.0);
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK(r.a.link->awakeLoad() < 0.0);
  // Any measured cost is over this threshold; the times are the real ones: 30 s (three laps of 4 s are paid back after 18).
  r.on(0.001f);
  r.run(6.0);
  gClock += 18.0;
  r.run(3.0);  // 27 s
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  const size_t from = r.a.bus.size();
  gClock += 5.0;
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 60.0), r.a.link->trackSleep(r.f.lead).why);
  r.run(5.0);
  CHECK(r.nullDb(from) <= -60.0);
  CHECK(fs::exists(r.dir / "renders"));
  CHECK_FALSE(fs::exists(r.dir / "song" / "cache" / "sleep"));
  r.run(3.0);
  CHECK(r.a.link->awakeLoad() >= r.load);  // the meter, and what the sleepers save
  // The mixer is no touch; a note is.
  r.edit(SetTrackVolume{r.f.lead, -3.0f});
  r.run(1.0);
  CHECK(r.state(r.f.lead) == State::Asleep);
  const Track* lead = findTrackPtr(*r.f.snap(), r.f.lead);
  r.edit(RemoveNotes{ClipRef{r.f.lead, r.f.leadClip}, {keyOf(*lead->clips.front().clip->notes.begin())}});
  CHECK(r.state(r.f.lead) != State::Asleep);
  r.run(2.0);
  CHECK(r.state(r.f.lead) == State::Live);
  const size_t awake = r.a.bus.size();
  r.run(5.0);
  CHECK(r.nullDb(awake) <= -60.0);
  // It may again, half a minute later and not before.
  gClock += 18.0;
  r.run(2.0);  // 27 s
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  gClock += 5.0;
  CHECK(r.until(r.f.lead, State::Asleep, 60.0));
  // An edit while it is live starts the time anew as well.
  r.a.link->setAutoSleep({});
  REQUIRE(r.until(r.f.lead, State::Live, 20.0));
  CHECK(r.a.link->awakeLoad() < 0.0);
  CHECK(r.a.violations == 0);
}

TEST_CASE("AF.3 auto sleep: an edit of a live track counts as a touch, the fader does not; none starts while exporting") {
  Rig r("touch");
  r.on(0.001f);
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  r.run(6.0);
  gClock += 15.0;
  r.run(2.0);  // 23 s
  r.edit(SetTempoMap{{TempoPoint{0, 100.0}}});  // (every track's render depends on it)
  r.run(2.0);
  r.edit(SetTrackVolume{r.f.lead, -3.0f});
  gClock += 18.0;
  r.run(3.0);  // 23 s after the tempo
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK(r.state(r.f.mos) == State::Live);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  CHECK_FALSE(r.a.link->trackSleep(r.f.mos).asked);
  // Shown (its circuit is open somewhere): from the moment it is not any more, half a minute.
  bool shown = true;
  r.a.link->setInsideShown([&](std::vector<TrackId>& v) {
    if (shown) v.push_back(r.f.lead);
  });
  r.run(2.0);
  shown = false;
  gClock += 22.0;
  r.run(3.0);
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  r.a.link->holdBackgroundRenders(true);
  gClock += 90.0;
  r.run(3.0);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  r.a.link->holdBackgroundRenders(false);
  CHECK(r.until(r.f.lead, State::Asleep, 60.0));
}

TEST_CASE("CP.11 auto sleep: only time that plays counts; another loop begins it anew, for what sleeps too; edits that wake it add up") {
  Rig r("played");
  r.a.link->setInsideShown([&](std::vector<TrackId>& v) {  // (the others stay awake)
    forEachTrack(*r.f.snap(), [&](const Track& t, const Track*) {
      if (t.id != r.f.lead) v.push_back(t.id);
    });
  });
  r.on(0.001f);
  const auto asked = [&] { return r.a.link->trackSleep(r.f.lead).asked; };
  const auto both = [&](auto&& what) {
    for (Player* p : {&r.a, &r.b}) what(*p->link);
  };
  both([](Link& l) { l.play(0); });
  r.run(6.0);
  both([](Link& l) { l.stop(); });
  r.run(2.0);
  gClock += 500.0;  // stopped
  r.run(3.0);
  both([](Link& l) { l.play(0); });
  r.run(3.0);
  CHECK_FALSE(asked());
  gClock += 25.0;
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 30.0), r.a.link->trackSleep(r.f.lead).why);
  // Half the loop: it plays live at once, and is not rendered before the new one has played for as long.
  both([](Link& l) { l.setLoop({0, kTicksPerWhole, true}), l.play(0); });
  r.run(5.0);
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK_FALSE(asked());
  gClock += 18.0;
  r.run(2.0);  // 25 s
  CHECK_FALSE(asked());
  gClock += 6.0;
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 30.0), r.a.link->trackSleep(r.f.lead).why);
  // Two edits, each soon after it fell asleep: 30 s after the first, 60 after the second.
  const auto edit = [&](float velocity) {
    const Track* lead = findTrackPtr(*r.f.snap(), r.f.lead);
    r.edit(SetNoteProperty{ClipRef{r.f.lead, r.f.leadClip}, {keyOf(*lead->clips.front().clip->notes.begin())}, NoteProperty::Velocity, velocity});
    r.run(2.0);
    CHECK(r.state(r.f.lead) == State::Live);
  };
  edit(70.0f);
  gClock += 30.0;
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 30.0), r.a.link->trackSleep(r.f.lead).why);
  edit(110.0f);
  gClock += 50.0;
  r.run(3.0);  // 55 s
  CHECK_FALSE(asked());
  gClock += 8.0;
  CHECK_MESSAGE(r.until(r.f.lead, State::Asleep, 30.0), r.a.link->trackSleep(r.f.lead).why);
  CHECK(r.a.violations == 0);
}

TEST_CASE("CP.11 auto sleep: where a loop stands that is off plays no part; one turned on after the whole song counts three laps") {
  Rig r("loop_off");
  r.a.link->setInsideShown([&](std::vector<TrackId>& v) {  // (the others stay awake)
    forEachTrack(*r.f.snap(), [&](const Track& t, const Track*) {
      if (t.id != r.f.lead) v.push_back(t.id);
    });
  });
  r.on(0.0001f);  // (after its last note the track idles)
  const auto asked = [&] { return r.a.link->trackSleep(r.f.lead).asked; };
  const auto loop = [&](Ticks end, bool on, bool start) {
    for (Player* p : {&r.a, &r.b}) {
      p->link->setLoop({0, end, on});
      if (start) p->link->play(0);
    }
  };
  loop(2 * kTicksPerWhole, false, true);
  r.run(5.0);
  gClock += 40.0;
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 30.0), r.a.link->trackSleep(r.f.lead).why);
  // The loop's end is dragged while it is off.
  loop(3 * kTicksPerWhole, false, false);
  r.run(3.0);
  CHECK(r.state(r.f.lead) == State::Asleep);
  CHECK(asked());
  // A loop of 16 s: 1.5 x three laps of it are 72 s. (The render of the whole song took one.)
  loop(8 * kTicksPerWhole, true, true);
  r.run(5.0);
  CHECK(r.state(r.f.lead) == State::Live);
  gClock += 55.0;
  r.run(3.0);  // 63 s
  CHECK_FALSE(asked());
  gClock += 12.0;
  r.run(3.0);
  CHECK(asked());
  CHECK(r.a.violations == 0);
}

TEST_CASE("CP.6 auto sleep: a muted track sleeps 3 s after its Mute; muted again it takes the render it has") {
  Rig r("muted", 6);
  r.a.link->setInsideShown([&](std::vector<TrackId>& v) {  // (the others are looked at: they stay awake however long this takes)
    forEachTrack(*r.f.snap(), [&](const Track& t, const Track*) {
      if (t.id != r.f.lead) v.push_back(t.id);
    });
  });
  // Chance: its render is not what it would play, so it may sleep only while nobody hears it.
  const Track* lead = findTrackPtr(*r.f.snap(), r.f.lead);
  r.edit(SetNoteProperty{ClipRef{r.f.lead, r.f.leadClip}, {keyOf(*lead->clips.front().clip->notes.begin())}, NoteProperty::VelocityRange, 20.0f});
  r.on(0.001f);
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  r.run(6.0);
  gClock += 30.0;  // left alone for long: that does not count for a mute
  r.run(2.0);
  CHECK(r.state(r.f.lead) == State::Live);
  r.edit(SetTrackMute{r.f.lead, true});
  r.run(2.0);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 20.0), r.a.link->trackSleep(r.f.lead).why);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).cached);
  CHECK(r.files() == 1);
  r.run(1.5);
  // Heard again, and muted again: the same file.
  r.edit(SetTrackMute{r.f.lead, false});
  CHECK(r.a.link->trackSleep(r.f.lead).why == "heard again");
  r.run(1.5);
  CHECK(r.state(r.f.lead) == State::Live);
  r.edit(SetTrackMute{r.f.lead, true});
  r.run(2.0);
  CHECK_FALSE(r.a.link->trackSleep(r.f.lead).asked);
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 10.0), r.a.link->trackSleep(r.f.lead).why);
  CHECK(r.a.link->trackSleep(r.f.lead).cached);
  CHECK(r.files() == 1);
  CHECK(r.a.violations == 0);
}

TEST_CASE("CP.6b auto sleep: 3 s after its group's Mute a member sleeps") {
  Rig r("group_mute");
  r.a.link->setInsideShown([&](std::vector<TrackId>& v) {  // (the others stay awake)
    forEachTrack(*r.f.snap(), [&](const Track& t, const Track*) {
      if (t.id != r.f.mos) v.push_back(t.id);
    });
  });
  r.on(0.001f);
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  r.run(6.0);
  CHECK(r.state(r.f.mos) == State::Live);
  r.edit(SetTrackMute{r.f.grp, true});
  r.run(2.0);
  CHECK_FALSE(r.a.link->trackSleep(r.f.mos).asked);
  r.run(4.0);  // (a second at most until it is noticed, and until the policy looks)
  CHECK(r.a.link->trackSleep(r.f.mos).asked);
  CHECK_MESSAGE(r.until(r.f.mos, State::Asleep, 12.0), r.a.link->trackSleep(r.f.mos).why);
  CHECK(r.a.violations == 0);
}

// BR25-C2 (instrument_groups.h "BEHIND A SWITCHED-OFF INSTRUMENT"): what sleeps is what is heard.
TEST_CASE("auto sleep: a track whose first instrument is off sleeps with the sound of the second; changed over it wakes") {
  Rig r("behind_off");
  const auto make = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(r.f.store.dispatch(e->command).ok());  // (made as the app makes it: not r.edit, whose values are in units)
    for (Player* q : {&r.a, &r.b}) q->link->flush();
    r.run(0.05);  // (a second change of the track's program waits until the first is taken)
    return e->devices;
  };
  const auto path = [&] { return mainPath(*r.f.snap(), *findTrackPtr(*r.f.snap(), r.f.lead)).blocks; };
  const DeviceId synth = path().at(0)->id;
  const DeviceId op = make(ops::addDevice(*r.f.snap(), r.f.store.ids(), r.f.lead, std::string(kModuleItemPrefix) + "operator", DeviceKind::Instrument, ops::kOffPath)).at(0);
  make(ops::insertOnPath(*r.f.snap(), r.f.store.ids(), op, 1));
  const auto active = [&](DeviceId d, bool on) { make(ops::setDevicesActive(*r.f.snap(), std::vector<DeviceId>{d}, on)); };
  active(synth, false);
  REQUIRE(path().size() == 2);
  r.on(0.001f);
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  r.run(6.0);
  gClock += 30.0;
  const size_t from = r.a.bus.size();
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 60.0), r.a.link->trackSleep(r.f.lead).why);
  r.run(5.0);
  CHECK(r.nullDb(from) <= -60.0);
  // The other way round, while the track sleeps: awake, with the first one's sound, as if it had never slept.
  active(op, false);
  CHECK(r.state(r.f.lead) != State::Asleep);
  active(synth, true);
  r.run(4.0);
  CHECK(r.state(r.f.lead) == State::Live);
  size_t awake = r.a.bus.size();
  r.run(4.0);
  CHECK(r.nullDb(awake) <= -60.0);
  // Both off: nothing plays, awake or not.
  active(synth, false);
  r.run(1.0);
  awake = r.a.bus.size();
  gClock += 40.0;
  r.run(4.0);
  double peak = 0.0;
  for (size_t i = awake; i < r.a.bus.size(); ++i) peak = std::max({peak, std::fabs(static_cast<double>(r.a.bus[i])), std::fabs(static_cast<double>(r.b.bus[i]))});
  CHECK(peak < 1e-5);
  CHECK(r.a.violations == 0);
}

TEST_CASE("AF.3 auto sleep: a busy song: 15 s, by the CPU meter; the setting off wakes them; Clear wakes them and empties the folder") {
  Rig r("busy", 6);
  r.on(50.0f, 5.0f);  // no track is heavy by itself
  r.load = 4.0;
  for (Player* p : {&r.a, &r.b}) p->link->play(0);
  r.run(6.0);
  gClock += 500.0;
  r.run(8.0);
  CHECK(r.state(r.f.lead) == State::Live);
  CHECK(r.state(r.f.mos) == State::Live);
  for (const auto& c : r.a.link->readTrackCosts())
    if (c.track == r.f.lead) REQUIRE(c.steady > 2.0f * app::SleepPolicy::kBusyLeast);
  r.load = 60.0;
  REQUIRE_MESSAGE(r.until(r.f.lead, State::Asleep, 90.0), r.a.link->trackSleep(r.f.lead).why << ", load " << r.a.link->awakeLoad());
  SUBCASE("off") {
    r.a.link->setAutoSleep({});
    CHECK(r.until(r.f.lead, State::Live, 20.0));
    CHECK(r.files() > 0);  // Clear is another button
  }
  SUBCASE("clear") {
    REQUIRE(r.files() > 0);
    r.a.link->clearSleepRenders();
    CHECK(r.until(r.f.lead, State::Live, 20.0));
    // (Clear works on a thread of its own: it counts what is left after the last file has gone.)
    for (int k = 0; k < 40 && (r.files() > 0 || r.a.link->sleepDiskBytes() != std::optional<uint64_t>(0)); ++k) {
      r.run(0.1);
      r.a.link->collect();
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(r.files() == 0);
    CHECK(r.a.link->sleepDiskBytes() == std::optional<uint64_t>(0));
  }
}

TEST_CASE("AF.3: what the tracks cost and what the CPU meter shows are one unit") {
  // One thread. The meter also has what no track owns (the master, the events, the copying: most of it in a song as light as
  // the fixture), so the difference between a light and a heavy track is compared: both must show it alike. The least of
  // several rounds, of each: another program can only add time.
  const ScopedParallelTestDefault serial(nullptr);  // (a pool's threads add up in the costs, not in the meter)
  auto measure = [](int32_t chord) {
    Rig r(chord == 0 ? "unit" : "unit_heavy", chord);
    Link& l = *r.a.link;
    l.play(0);
    double best = 1e9, sum = 1e9;
    for (int round = 0; round < 12; ++round) {
      constexpr int kBlocks = 1600, kRead = 16;
      double spent = 0.0, s = 0.0;
      engine::ProjectProgram::Costs c;
      for (int k = 0; k < kBlocks; k += kRead) {
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kRead; ++i) r.a.block(false);
        spent += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        l.engine().program()->readCosts(c);
        s += c.events;
        for (const float u : c.units) s += u;
      }
      const double meter = 100.0 * spent / (kBlocks * kBlock / kSr);
      best = std::min(best, meter), sum = std::min(sum, s * kRead / kBlocks);
    }
    MESSAGE(chord << " more notes: meter " << best << " %, sum of the costs " << sum << " %");
    return std::pair(best, sum);
  };
  const auto [meter0, sum0] = measure(0);
  const auto [meter1, sum1] = measure(16);
  const double share = (sum1 - sum0) / (meter1 - meter0);
  MESSAGE("of what the meter shows more, the costs show " << share);
  CHECK(share > 0.7);
  CHECK(share < 1.3);
}

TEST_CASE("TB.5 folder: two open projects share it: neither's Clear or limit takes a render the other plays; one writer per file") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const fs::path dir = fs::temp_directory_path() / "pq_test_sleep_shared";
  fs::remove_all(dir);
  app::FreezeService::Options o;
  o.jit = false;
  o.sleepUsers = std::make_shared<app::SleepFolderUsers>();
  {
    auto a = std::make_unique<app::FreezeService>(o), b = std::make_unique<app::FreezeService>(o);
    auto ask = [&](app::FreezeService& s, TrackId t) {
      app::FreezeService::SleepRequest rq;
      rq.track = t;
      rq.document = std::make_shared<const Project>(*app::freezeDocument(*f.snap(), t));
      rq.loop = true;
      rq.to = kTicksPerWhole;
      rq.dir = dir.string();
      s.requestSleepRender(std::move(rq));
    };
    auto take = [&](app::FreezeService& s) {
      REQUIRE(s.waitIdle(60.0));
      auto got = s.takeSleepResults();
      REQUIRE(got.size() == 1);
      return got.front();
    };
    auto tidy = [&](app::FreezeService& s, bool clear) {
      s.tidySleepRenders(dir.string(), clear);
      REQUIRE(s.waitIdle(60.0));
    };
    ask(*a, f.lead);
    const auto lead = take(*a);
    REQUIRE_MESSAGE(lead.ok, lead.error);
    ask(*b, f.mos);
    const auto mos = take(*b);
    REQUIRE(mos.ok);
    // B's limit, then its Clear: A's stays (and the other way round).
    b->setSleepLimit(1);
    tidy(*b, false);
    CHECK(fs::exists(lead.file.path));
    tidy(*b, true);
    CHECK(fs::exists(lead.file.path));
    tidy(*a, true);
    CHECK(fs::exists(mos.file.path));
    b->setSleepLimit(app::kSleepDiskBytes);
    // Copies of one project: B finds A's render, and it stays while either plays it.
    ask(*b, f.lead);
    const auto same = take(*b);
    CHECK(same.cached);
    CHECK(same.file.path == lead.file.path);
    a->dropSleepRender(f.lead);
    tidy(*a, true);
    CHECK(fs::exists(lead.file.path));
    // A project that closes holds nothing any more.
    b.reset();
    tidy(*a, true);
    CHECK_FALSE(fs::exists(lead.file.path));
    CHECK_FALSE(fs::exists(mos.file.path));
    // Both ask for the same render at once: one writes it; the other has it, or is told so and finds it when it asks again.
    b = std::make_unique<app::FreezeService>(o);
    ask(*a, f.lead);
    ask(*b, f.lead);
    const auto x = take(*a), y = take(*b);
    CHECK((x.ok || y.ok));
    for (const auto* r : {&x, &y})
      if (!r->ok) CHECK_MESSAGE(r->error.find("same render") != std::string::npos, r->error);
    if (!x.ok) {
      ask(*a, f.lead);
      CHECK(take(*a).cached);
    }
    if (!y.ok) {
      ask(*b, f.lead);
      CHECK(take(*b).cached);
    }
    CHECK(o.sleepUsers->writing.empty());
  }
  CHECK(o.sleepUsers->services.empty());
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("AF.3 folder: the least recently used renders go, never one that plays; a full disk or a small limit makes none") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const fs::path dir = fs::temp_directory_path() / "pq_test_sleep_folder";
  fs::remove_all(dir);
  uint64_t free = 100ull << 30;
  app::FreezeService::Options o;
  o.jit = false;
  o.freeBytes = [&](const fs::path&) { return free; };
  {
    app::FreezeService s(o);
    CHECK_FALSE(s.sleepBytes());
    auto render = [&](TrackId t, Ticks to) {
      app::FreezeService::SleepRequest rq;
      rq.track = t;
      rq.document = std::make_shared<const Project>(*app::freezeDocument(*f.snap(), t));
      rq.loop = true;
      rq.to = to;
      rq.dir = dir.string();
      s.requestSleepRender(std::move(rq));
      REQUIRE(s.waitIdle(60.0));
      auto got = s.takeSleepResults();
      REQUIRE(got.size() == 1);
      return got.front();
    };
    auto count = [&] {
      s.tidySleepRenders(dir.string(), false);
      REQUIRE(s.waitIdle(60.0));
      return *s.sleepBytes();
    };
    auto older = [&](const std::string& wav, int hours) {
      fs::last_write_time(fs::path(wav).replace_extension(".json"), fs::file_time_type::clock::now() - std::chrono::hours(hours));
    };
    const auto one = render(f.lead, kTicksPerWhole);
    REQUIRE_MESSAGE(one.ok, one.error);
    const auto two = render(f.lead, 2 * kTicksPerWhole);  // another loop: both stay
    REQUIRE(two.ok);
    const auto three = render(f.mos, kTicksPerWhole);
    REQUIRE(three.ok);
    CHECK(fs::exists(one.file.path));
    const uint64_t all = fs::file_size(one.file.path) + fs::file_size(two.file.path) + fs::file_size(three.file.path);
    CHECK(count() == all);
    older(one.file.path, 3), older(two.file.path, 2), older(three.file.path, 5);
    // Asked for again: found, and the newest now. (lead plays `one`, mos `three`.)
    const auto again = render(f.lead, kTicksPerWhole);
    CHECK(again.cached);
    s.setSleepLimit(all - 1);
    (void)count();
    CHECK(fs::exists(one.file.path));
    CHECK_FALSE(fs::exists(two.file.path));  // older than `one`, and unlike the oldest nobody plays it
    CHECK(fs::exists(three.file.path));
    // No room: what plays is not deleted for another render.
    s.setSleepLimit(fs::file_size(one.file.path) + fs::file_size(three.file.path));
    CHECK_FALSE(render(f.lead, 2 * kTicksPerWhole).ok);
    CHECK(fs::exists(three.file.path));
    // A disk that is nearly full.
    s.setSleepLimit(app::kSleepDiskBytes);
    free = app::kSleepLeastFree + 1000;
    const auto full = render(f.lead, 2 * kTicksPerWhole);
    CHECK_FALSE(full.ok);
    CHECK(full.error.find("nearly full") != std::string::npos);
    free = 100ull << 30;
    CHECK(render(f.lead, 2 * kTicksPerWhole).ok);
    // Clear: all but what plays, then the rest.
    s.tidySleepRenders(dir.string(), true);
    REQUIRE(s.waitIdle(60.0));
    CHECK_FALSE(fs::exists(one.file.path));
    CHECK(fs::exists(three.file.path));
    s.dropSleepRender(f.lead);
    s.dropSleepRender(f.mos);
    s.tidySleepRenders(dir.string(), true);
    REQUIRE(s.waitIdle(60.0));
    CHECK(*s.sleepBytes() == 0);
    CHECK(fs::is_empty(dir));
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}
