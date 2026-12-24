// AF.1: why a track must stay live (ProjectLink::readTrackAwake; docs/plans/AF.md), on the playback fixture: both answers
// for each reason the document or the link knows (tests/graph/test_song_position.cpp has the signal graph's), what the
// mixer does not change, what an edit costs; slow: the survey over the user's projects (cost and reasons per track).
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/src/note_starts.h"
#include "../support/blocks.h"
#include "../user_projects.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/compile/compile.h"
#include "pq/core/tap_ring.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/serialize.h"
#include "pq/jit/compiler.h"

using namespace pq;
using namespace pq::doc;
using app::StayLive;

namespace {

constexpr uint32_t bit(StayLive s) { return 1u << static_cast<uint32_t>(s); }

std::string words(uint32_t why) {
  std::string s;
  for (uint32_t i = 0; i < static_cast<uint32_t>(StayLive::Count); ++i)
    if ((why >> i & 1u) != 0) s += (s.empty() ? "" : ", ") + std::string(app::toText(static_cast<StayLive>(i)));
  return s;
}

struct Rig {
  playback_fixture::Fixture f;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub{};
  Rig() {
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.freeze = false;
    auto l = app::ProjectLink::create(c, f.snap());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(l.value());
    sub = f.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  ~Rig() { f.store.unsubscribe(sub); }
  void run(Command c) {
    const Status st = f.store.dispatch(std::move(c));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    link->flush();
  }
  uint32_t why(TrackId t) {
    std::vector<float> l(256), r(256);  // (the audio thread takes what was published)
    float* out[2] = {l.data(), r.data()};
    for (int round = 0; round < 20; ++round) {  // (none told: a compile's topology waits for the audio thread; ask again)
      for (int i = 0; i < 8; ++i) {
        engine::AudioBlock b;
        b.out = out;
        b.numOut = 2;
        b.frames = 256;
        const DenormalGuard dg;
        link->engine().process(b);
      }
      if (!link->readTrackAwake().empty()) break;
      link->flush();
    }
    for (const app::ProjectLink::TrackAwake& a : link->readTrackAwake())
      if (a.track == t) return a.why;
    FAIL("the track is not told");
    return ~0u;
  }
  DeviceId atom(TrackId t, const std::string& name) {
    const DeviceId id = f.store.ids().device();
    run(AddDevice{t, makeDevice(id, std::string(kAtomDevicePrefix) + name, DeviceKind::AudioEffect), kAppend});
    return id;
  }
  WireId wire(DeviceId from, DeviceId to, TrackId mixer = {}) {
    Wire w;
    w.id = f.store.ids().wire();
    w.from = from;
    w.to = to;
    w.mixer = mixer;
    run(AddWire{w});
    return w.id;
  }
};

}  // namespace

TEST_CASE("AF.1 awake: notes through an instrument may sleep, muted, automated in the mixer and in a group too") {
  Rig r;
  for (const TrackId t : {r.f.lead, r.f.mos, r.f.muted}) {
    INFO(words(r.why(t)));
    CHECK(r.why(t) == 0u);
  }
  const auto all = r.link->readTrackAwake();
  CHECK(all.size() == 3);  // no group, return or master
}

TEST_CASE("AF.1 awake: what the signal graph refuses, on the track and on the ones it feeds; a mute hides nothing") {
  Rig r;
  const DeviceId noise = r.atom(r.f.lead, "noise");
  CHECK(r.why(r.f.lead) == 0u);  // (not wired: nothing of it reaches the output)
  const WireId w = r.wire(noise, {}, r.f.lead);
  CHECK((r.why(r.f.lead) & bit(StayLive::Noise)) != 0);
  CHECK(r.why(r.f.mos) == 0u);
  r.run(SetTrackMute{r.f.lead, true});
  CHECK((r.why(r.f.lead) & bit(StayLive::Noise)) != 0);
  // Into another track's block: that track is fed by one that fails.
  const Track* mos = findTrackPtr(*r.f.snap(), r.f.mos);
  const WireId into = r.wire(noise, mos->devices.back()->id);
  const uint32_t fed = r.why(r.f.mos);
  INFO(words(fed));
  CHECK((fed & (bit(StayLive::Upstream) | bit(StayLive::Noise))) != 0);
  CHECK((r.why(r.f.lead) & (bit(StayLive::Cable) | bit(StayLive::Sidechain))) != 0);
  r.run(RemoveWire{into});
  CHECK(r.why(r.f.mos) == 0u);
  r.run(RemoveWire{w});
  CHECK(r.why(r.f.lead) == 0u);
}

TEST_CASE("AF.1 awake: armed, monitored, frozen by hand, on screen, a watched display") {
  Rig r;
  r.run(SetTrackArm{r.f.lead, true});
  CHECK((r.why(r.f.lead) & bit(StayLive::Armed)) != 0);
  CHECK(r.why(r.f.mos) == 0u);
  r.run(SetTrackArm{r.f.lead, false});
  CHECK(r.why(r.f.lead) == 0u);
  r.run(SetTrackMonitor{r.f.lead, MonitorMode::In});
  CHECK((r.why(r.f.lead) & bit(StayLive::Monitored)) != 0);
  r.run(SetTrackMonitor{r.f.lead, MonitorMode::Auto});
  r.link->setAutoArm(r.f.lead.value);  // the computer keyboard plays it
  CHECK((r.why(r.f.lead) & bit(StayLive::Armed)) != 0);
  r.link->setAutoArm(0);
  CHECK(r.why(r.f.lead) == 0u);
  r.link->setInsideShown([&](std::vector<TrackId>& v) { v.push_back(r.f.mos); });
  CHECK(r.why(r.f.mos) == bit(StayLive::Shown));
  CHECK(r.why(r.f.lead) == 0u);
  r.link->setInsideShown({});
  CHECK(r.why(r.f.mos) == 0u);
  r.run(SetTrackFrozen{r.f.muted, true});
  CHECK((r.why(r.f.muted) & bit(StayLive::Frozen)) != 0);
}

// FZ.5: a Send X feeds another track (muted too: it adds to its bus before the mixer); what a Return X or a heard Audio In
// brings is in the render, so they say nothing of their own.
TEST_CASE("AF.2 awake: a Send X, a Return X, an Audio In that is heard") {
  for (const bool send : {true, false}) {
    CAPTURE(send);
    Rig r;
    Device d = *makeDevice(r.f.store.ids().device(), std::string(send ? kBusSendDevice : kBusReturnDevice), DeviceKind::AudioEffect);
    d.settings.push_back({std::string(kBusSetting), static_cast<double>(r.f.echo.value)});
    r.run(AddDevice{r.f.lead, std::make_shared<const Device>(std::move(d)), kAppend});
    MESSAGE((send ? "Send X: " : "Return X: ") << words(r.why(r.f.lead)));
    CHECK(((r.why(r.f.lead) & bit(StayLive::Cable)) != 0) == send);
    CHECK((r.why(r.f.mos) & bit(StayLive::Cable)) == 0);
    // AF.4: a Return X shares its return's program, so the track never sleeps: its render would hold every track's sends
    // while a solo closes them (FZ.6).
    if (!send) CHECK((r.why(r.f.lead) & bit(StayLive::Merged)) != 0);
    r.run(SetTrackMute{r.f.lead, true});
    CHECK(((r.why(r.f.lead) & bit(StayLive::Cable)) != 0) == send);
  }
  Rig r;
  auto e = ops::createTrack(*r.f.snap(), r.f.store.ids(), TrackKind::Audio, {}, "In");
  REQUIRE(e.ok());
  const TrackId in = e->tracks.front();
  r.run(e->command);
  Wire w;
  w.id = r.f.store.ids().wire();
  w.mixerOut = r.f.lead;
  w.recordInput = in;
  r.run(AddWire{w});
  CHECK((r.why(in) & bit(StayLive::Monitored)) == 0);  // monitoring Auto, not armed: its clips only
  r.run(SetTrackMonitor{in, MonitorMode::In});
  CHECK((r.why(in) & bit(StayLive::Monitored)) != 0);
  r.run(SetTrackMute{in, true});
  CHECK((r.why(in) & bit(StayLive::Monitored)) != 0);
  CHECK(r.why(r.f.lead) == 0);  // heard at its mixer: asleep that is the same
}

TEST_CASE("AF.1 awake: a note that plays by chance") {
  Rig r;
  const Track* lead = findTrackPtr(*r.f.snap(), r.f.lead);
  const NoteKey key = keyOf(*lead->clips.front().clip->notes.begin());
  const ClipRef clip{r.f.lead, r.f.leadClip};
  r.run(SetNoteProperty{clip, {key}, NoteProperty::Chance, 0.5f});
  CHECK(r.why(r.f.lead) == bit(StayLive::NoteChance));
  r.run(SetNoteProperty{clip, {key}, NoteProperty::Chance, 1.0f});
  CHECK(r.why(r.f.lead) == 0u);
  r.run(SetNoteProperty{clip, {key}, NoteProperty::VelocityRange, 20.0f});
  CHECK(r.why(r.f.lead) == bit(StayLive::NoteChance));
}

// BR25.C: what resets a track's state in every lap is a note HEARD in it.
TEST_CASE("BR25.C awake: a note resets the lap it is heard in, however far the groove moves it") {
  constexpr Ticks bar = kTicksPerWhole;
  engine::TrackSequenceDesc d;
  engine::ClipDesc c;
  c.length = 4 * bar;
  engine::NoteDesc n;
  n.start = 2 * bar;  // bar 3
  c.notes = {n};
  d.clips = {c};
  CHECK(app::noteStarts(d, TimeWarp(), 2 * bar, 3 * bar));  // on the lap's first tick
  CHECK_FALSE(app::noteStarts(d, TimeWarp(), 3 * bar, 4 * bar));
  WarpPool pool;
  const WarpNode late[] = {{2 * bar, 3 * bar}};  // bar 3 plays at bar 4
  const WarpPiece piece{pool.addCycle(4 * bar, late), 0, 4 * bar, 0};
  const WarpRange r = pool.addWarp(std::span<const WarpPiece>(&piece, 1));
  CHECK_FALSE(app::noteStarts(d, pool.view(r), 2 * bar, 3 * bar));
  CHECK(app::noteStarts(d, pool.view(r), 3 * bar, 4 * bar));
}

TEST_CASE("AF.1 awake: an edit walks the changed track's unit only") {
  Rig r;
  (void)r.why(r.f.lead);
  const uint64_t before = r.link->awakeWalks();
  (void)r.why(r.f.lead);
  CHECK(r.link->awakeWalks() == before);
  r.run(SetTrackVolume{r.f.lead, -9.0f});
  (void)r.why(r.f.lead);
  CHECK(r.link->awakeWalks() == before);  // the mixer decides nothing
  (void)test_blocks::addModule(r.f.store, r.f.lead, "saturator");
  r.link->flush();
  (void)r.why(r.f.lead);
  CHECK(r.link->awakeWalks() == before + 1);
}

namespace {

constexpr uint32_t kNow = bit(StayLive::Armed) | bit(StayLive::Monitored) | bit(StayLive::Frozen) | bit(StayLive::Watched) | bit(StayLive::Shown);
struct Seen {
  std::string project, name;
  double cost = 0.0, weight = 1.0;
  uint32_t why = 0;  // what the track is; what it is only at the moment (armed, on screen, …) apart
  bool muted = false;
  uint32_t now = 0;
  std::string details;
};

}  // namespace

// What the analysis claims, by rendering: the second lap of a loop of 8 bars from `at` on the track's bus, on two links
// that played something of another length before; as 20·log10(max |a − b| / max |a|); NaN: silent there.
double repeatDb(const std::string& dir, const Snapshot& snap, Ticks at, const app::ProjectLink::TrackAwake& t, double& lapDb) {
  struct Collect final : engine::AudioSink {
    std::vector<std::vector<float>> ch;
    Status begin(uint32_t n, uint32_t, uint64_t) override {
      ch.assign(n, {});
      return Ok{};
    }
    Status write(const float* const* x, uint32_t frames) override {
      for (size_t c = 0; c < ch.size(); ++c) ch[c].insert(ch[c].end(), x[c], x[c] + frames);
      return Ok{};
    }
    Status end() override { return Ok{}; }
  };
  const Project& p = *snap;
  const TimeSigMap& sig = p.timeline->sigMap;
  const int64_t bar = sig.ticksToBarBeat(at).bar;
  Collect run[2];
  for (int k = 0; k < 2; ++k) {
    auto l = app::makeOfflineLink(snap, 48000.0, dir);
    REQUIRE(l.ok());
    const uint32_t bus = (*l)->trackOutBus(t.track);
    Collect before;
    app::PassSpec spec;
    spec.from = at;
    spec.to = sig.barToTicks(bar + 1) + (k == 0 ? 0 : 1234567 * kPpq / 1000000);
    spec.targets.push_back(app::PassTarget{bus, &before});
    REQUIRE(app::renderPass(**l, p, spec).ok());
    for (int rest = 0; rest < static_cast<int>(std::min(t.settle, 40.0) / 2.0); ++rest)  // (each pass first lets it ring out)
      REQUIRE((*l)->settleOffline(at, 2.0, 2.0).ok());
    spec.to = sig.barToTicks(bar + 8);
    spec.loop = true;
    spec.targets[0].sink = &run[k];
    REQUIRE(app::renderPass(**l, p, spec).ok());
  }
  // What a render of the second lap leaves out: the tails of the laps before it, by the eighth lap.
  {
    auto l = app::makeOfflineLink(snap, 48000.0, dir);
    REQUIRE(l.ok());
    const Ticks end = sig.barToTicks(bar + 4);
    (*l)->setLoop(views::TransportLoop{at, end, true});
    REQUIRE((*l)->settleOffline(at, 0.05, 30.0).ok());
    const auto lap = static_cast<uint64_t>(p.timeline->tempoMap.ticksToSamples(end, 48000.0) - p.timeline->tempoMap.ticksToSamples(at, 48000.0));
    Collect master, bus;
    engine::BusCapture capture;
    capture.buses = {(*l)->trackOutBus(t.track)};
    capture.sinks = {&bus};
    REQUIRE((*l)->renderOffline(at, lap * 8 + 4800, master, 0, &capture).ok());
    double peak = 0.0, diff = 0.0;
    for (const auto& x : bus.ch)
      for (size_t i = 0; i < lap; ++i) {
        const double b = x[lap * 7 + 4800 + i], a = x[lap + 4800 + i];
        peak = std::max(peak, std::fabs(b));
        diff = std::max(diff, std::fabs(a - b));
      }
    lapDb = peak > 1e-4 ? 20.0 * std::log10(std::max(diff, 1e-12) / peak) : std::numeric_limits<double>::quiet_NaN();
  }
  double peak = 0.0, diff = 0.0;
  for (size_t c = 0; c < run[0].ch.size(); ++c) {
    const auto &a = run[0].ch[c], &b = run[1].ch[c];
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(a[i])));
      diff = std::max(diff, std::fabs(static_cast<double>(a[i]) - b[i]));
    }
  }
  return peak > 1e-4 ? 20.0 * std::log10(std::max(diff, 1e-12) / peak) : std::numeric_limits<double>::quiet_NaN();
}

// The survey behind AF.2 (docs/plans/AF.md "What AF.1 decides and found"): every user project that loads plays its own
// song offline over bars with notes; per track its cost, every reason, and whether what may sleep really repeats. The
// tickets hold many states of the same song: the newest of each counts (two are the same song when half of their clips
// are); one that plays nothing is left out. As a test the 3 newest songs run; PQ_AF_SURVEY=1 runs every song,
// PQ_AF_ONLY=<substring> the folders that hold it; PQ_AF_TRACK=<name> only the tracks of that name.
TEST_CASE("AF.1 survey: which tracks of the user's projects may sleep, by cost and reason" * doctest::test_suite("slow")) {
  const std::vector<std::string> dirs = pq::test::userProjectDirs();
  if (dirs.empty()) {
    MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
    return;
  }
  auto made = jit::Compiler::create({});
  REQUIRE(made.ok());
  const char* only = std::getenv("PQ_AF_ONLY");
  const char* onlyTrack = std::getenv("PQ_AF_TRACK");
  const bool every = std::getenv("PQ_AF_SURVEY") != nullptr || only != nullptr;
  auto folder = [](const std::string& d) { return std::filesystem::path(d).filename().string(); };
  std::vector<std::string> newest = dirs;
  std::stable_sort(newest.begin(), newest.end(), [&](const std::string& a, const std::string& b) { return folder(a) > folder(b); });
  std::vector<std::vector<std::string>> songs;
  std::vector<Seen> seen;
  uint32_t loadedCount = 0, silent = 0, older = 0;
  for (const std::string& dir : newest) {
    if (only != nullptr && dir.find(only) == std::string::npos) continue;
    if (!every && loadedCount >= 3) break;
    auto loaded = loadProject(dir);
    if (!loaded.ok()) continue;
    std::vector<std::string> song;
    forEachTrack(*loaded->project, [&](const Track& t, const Track*) {
      for (const ClipSlot& s : t.clips)
        song.push_back(std::to_string(t.id.value) + "/" + std::to_string(s.start()) + "/" + std::to_string(s.length()) + "/" +
                       std::to_string(s.isAudio() ? 0 : s.clip->notes.size()) + s.name());
    });
    if (song.empty()) continue;
    std::sort(song.begin(), song.end());
    const bool known = std::any_of(songs.begin(), songs.end(), [&](const std::vector<std::string>& s) {
      std::vector<std::string> both;
      std::set_intersection(s.begin(), s.end(), song.begin(), song.end(), std::back_inserter(both));
      return 2 * both.size() >= std::max(s.size(), song.size());
    });
    if (known) {
      ++older;
      continue;
    }
    songs.push_back(std::move(song));
    ++loadedCount;
    const std::string name = folder(dir);
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.freeze = false;
    c.jitBackend = compile::jitUnitBackend(made->get(), true);
    c.jitThreads = 2;
    c.projectDir = dir;
    auto l = app::ProjectLink::create(c, loaded->project);
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForJit(300.0));
    // Where most tracks have clips: the bar (of the first 400) the most active clips cover.
    const Project& p = *loaded->project;
    Ticks from = 0;
    size_t most = 0;
    for (int64_t bar = 0; bar < 400; ++bar) {
      const Ticks at = p.timeline->sigMap.barToTicks(bar);
      size_t n = 0;
      forEachTrack(p, [&](const Track& t, const Track*) {
        for (const ClipSlot& s : t.clips)
          n += s.start() <= at && at < s.end() && s.active() && (s.isAudio() || s.clip->notes.size() > 0) ? 1u : 0u;
      });
      if (n > most) most = n, from = at;
    }
    link.play(from);
    std::vector<float> lb(256), rb(256);
    float* out[2] = {lb.data(), rb.data()};
    double sum = 0.0;
    int64_t time = 0;
    const auto start = std::chrono::steady_clock::now();
    // 8 s of the song per pass (a pass starts where the notes are) until the smoothing has settled.
    for (int64_t i = 0; std::chrono::steady_clock::now() - start < std::chrono::seconds(6); ++i, time += 256) {
      if (i % 1500 == 1499) link.play(from);
      engine::AudioBlock b;
      b.out = out;
      b.numOut = 2;
      b.frames = 256;
      b.frameTime = time;
      // As on an audio thread: without it decaying delays compute subnormals (4 to 5 x the cost: AF.1's first survey).
      const DenormalGuard dg;
      link.engine().process(b);
      for (const float x : lb) sum += static_cast<double>(x) * x;
      if (i % 16 == 0) (void)link.readTrackCosts();
    }
    const double rms = std::sqrt(sum / static_cast<double>(std::max<int64_t>(time, 1)));
    if (!(rms > 1e-4)) {  // nothing measured counts
      ++silent;
      std::printf("SILENT %s\n", name.c_str());
      continue;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const auto awake = link.readTrackAwake();
    const double firstMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::vector<app::ProjectLink::TrackAwake> tracks(awake.begin(), awake.end());
    const auto t1 = std::chrono::steady_clock::now();
    (void)link.readTrackAwake();
    const double againMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    CHECK_FALSE(tracks.empty());
    double total = 0.0, all = 0.0;
    std::map<uint32_t, double> cost;
    for (const auto& t : link.readTrackCosts()) cost[t.track.value] = t.percent, all += t.percent;
    for (const auto& t : tracks) {
      const Track* d = findTrackPtr(p, t.track);
      if (onlyTrack != nullptr && (d == nullptr || d->name != onlyTrack)) continue;
      total += cost[t.track.value];
      // The folders are named by date: the user's songs of the last week count double in the weighted column.
      const double weight = name >= "2026-12-16" ? 2.0 : 1.0;
      seen.push_back({name, d != nullptr ? d->name : "?", cost[t.track.value], weight, t.why & ~kNow, d != nullptr && d->mixer.mute, t.why & kNow, {}});
      std::map<std::string, int> times;
      for (const std::string& s : link.awakeDetails(t.track)) ++times[s];
      double lapDb = 0.0;
      const double db = repeatDb(dir, loaded->project, from, t, lapDb);
      char text[120];
      std::snprintf(text, sizeof text, "\n      repeats to %.1f dB, lap 2 to lap 8 %.1f dB, settles in %.2f s", db, lapDb, t.settle);
      seen.back().details += text;
      if ((t.why & ~kNow) == 0 && !std::isnan(db)) CHECK_MESSAGE(db < -60.0, name << " / " << seen.back().name << ": " << db << " dB");
      for (const auto& [s, n] : times) seen.back().details += "\n      " + s + (n > 1 ? " x" + std::to_string(n) : std::string());
    }
    std::printf("PROJECT %s rms %.1f dB, %zu tracks, tracks %.2f %%, everything %.2f %%, analysis %.2f ms first, %.3f ms again\n",
                name.c_str(), 20.0 * std::log10(std::max(rms, 1e-9)), tracks.size(), total, all, firstMs, againMs);
    for (const Seen& s : seen)
      if (s.project == name) std::printf("  TRACK %6.2f %% %s%s | %s%s%s%s\n", s.cost, s.name.c_str(), s.muted ? " (muted)" : "", words(s.why).c_str(),
                                            s.now != 0 ? " | now: " : "", words(s.now).c_str(), s.details.c_str());
    std::fflush(stdout);
  }
  CHECK(loadedCount > 0);
  double all = 0.0, may = 0.0, wAll = 0.0, wMay = 0.0, mutedFail = 0.0;
  size_t mayN = 0, mutedN = 0;
  std::array<double, static_cast<size_t>(StayLive::Count)> soleCost{}, anyCost{};
  std::array<size_t, static_cast<size_t>(StayLive::Count)> soleN{}, anyN{};
  for (const Seen& s : seen) {
    all += s.cost, wAll += s.cost * s.weight;
    if (s.why == 0) ++mayN, may += s.cost, wMay += s.cost * s.weight;
    if (s.why != 0 && s.muted) ++mutedN, mutedFail += s.cost;
    for (size_t k = 0; k < soleN.size(); ++k) {
      if ((s.why >> k & 1u) == 0) continue;
      ++anyN[k], anyCost[k] += s.cost;
      if (s.why == (1u << k)) ++soleN[k], soleCost[k] += s.cost;
    }
  }
  const double pc = 100.0 / std::max(all, 1e-9);
  std::printf("SUM %u songs (%u silent, %u older states left out), %zu tracks, %.1f %% CPU; may sleep: %zu tracks, %.1f %% of the cost (recent songs double: %.1f %%); "
              "muted and refused: %zu tracks, %.1f %%\n",
              loadedCount, silent, older, seen.size(), all, mayN, may * pc, 100.0 * wMay / std::max(wAll, 1e-9), mutedN, mutedFail * pc);
  for (size_t k = 0; k < soleN.size(); ++k)
    if (anyN[k] != 0)
      std::printf("  %-36s any %3zu tracks %5.1f %%, only obstacle %3zu tracks %5.1f %%\n", std::string(app::toText(static_cast<StayLive>(k))).c_str(),
                  anyN[k], anyCost[k] * pc, soleN[k], soleCost[k] * pc);
  std::stable_sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.cost > b.cost; });
  for (size_t i = 0; i < std::min<size_t>(seen.size(), 25); ++i)
    std::printf("  TOP %6.2f %% %s / %s%s | %s\n", seen[i].cost, seen[i].project.c_str(), seen[i].name.c_str(), seen[i].muted ? " (muted)" : "",
                seen[i].why == 0 ? "may sleep" : words(seen[i].why).c_str());
  std::fflush(stdout);
}
