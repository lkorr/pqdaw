// AF.1: why a track must stay live (ProjectLink::readTrackAwake; docs/plans/AF.md), on the playback fixture: both answers
// for each reason the document or the link knows (tests/graph/test_song_position.cpp has the signal graph's), what the
// mixer does not change, what an edit costs; slow: that what may sleep repeats, on songs built here. By hand only: the survey
// over the user's projects (cost and reasons per track).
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
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/src/note_starts.h"
#include "../document/groove_util.h"
#include "../support/blocks.h"
#include "../user_projects.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/compile/compile.h"
#include "pq/core/tap_ring.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/groove.h"
#include "pq/document/main_path.h"
#include "pq/document/note_devices.h"
#include "pq/document/serialize.h"
#include "pq/jit/compiler.h"
#include "pq/media/wav_file.h"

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

// How far two recordings of the same sound are apart, as a sleeping track's render is judged (freeze_service.h kSleepAgreeDb): the
// energy of the difference against the sound's, over all of it and in the worst 50 ms. NaN: silent.
struct Apart {
  double whole = std::numeric_limits<double>::quiet_NaN(), worst = whole;
  bool sounds() const { return !std::isnan(whole); }
  bool agree() const { return whole <= app::kSleepAgreeDb && worst <= app::kSleepAgreeWorstDb; }
};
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
Apart apart(const Collect& x, size_t fromX, const Collect& y, size_t fromY, size_t frames) {
  constexpr size_t kW = 2400;
  constexpr double kFloor = 1e-11;  // -110 dBFS
  const auto db = [](double e, double a) { return 10.0 * std::log10(std::max(e, 1e-30) / a); };
  REQUIRE(x.ch.size() == y.ch.size());
  double ee = 0.0, aa = 0.0, worst = -300.0;
  for (size_t w = 0; w < frames; w += kW) {
    const size_t n = std::min(kW, frames - w);
    double e = 0.0, a = 0.0;
    for (size_t c = 0; c < x.ch.size(); ++c)
      for (size_t i = w; i < w + n; ++i) {
        const double v = y.ch[c].at(fromY + i), d = x.ch[c].at(fromX + i) - v;
        e += d * d, a += v * v;
      }
    ee += e, aa += a;
    const double least = kFloor * static_cast<double>(n);
    if (e > least) worst = std::max(worst, db(e, std::max(a, least)));
  }
  if (aa < 1e-9 * static_cast<double>(frames)) return {};
  return {db(ee, aa), worst};
}

// What the analysis claims, by rendering.
struct Repeats {
  Apart links;  // the second lap of the loop [at, end) on the track's bus, on two links that played something of another length before
  Apart laps;   // what a render of the second lap of [at, lapEnd) leaves out: the tails of the laps before it, by the eighth lap
};
Repeats repeats(const std::string& dir, const Snapshot& snap, Ticks at, Ticks end, Ticks lapEnd, const app::ProjectLink::TrackAwake& t) {
  const Project& p = *snap;
  const TimeSigMap& sig = p.timeline->sigMap;
  const Ticks bar = sig.barToTicks(sig.ticksToBarBeat(at).bar + 1);
  Repeats out;
  Collect run[2];
  for (int k = 0; k < 2; ++k) {
    auto l = app::makeOfflineLink(snap, 48000.0, dir);
    REQUIRE(l.ok());
    const uint32_t bus = (*l)->trackOutBus(t.track);
    Collect before;
    app::PassSpec spec;
    spec.from = at;
    spec.to = bar + (k == 0 ? 0 : 1234567 * kPpq / 1000000);
    spec.targets.push_back(app::PassTarget{bus, &before});
    REQUIRE(app::renderPass(**l, p, spec).ok());
    for (int rest = 0; rest < static_cast<int>(std::min(t.settle, 40.0) / 2.0); ++rest)  // (each pass first lets it ring out)
      REQUIRE((*l)->settleOffline(at, 2.0, 2.0).ok());
    spec.to = end;
    spec.loop = true;
    spec.targets[0].sink = &run[k];
    REQUIRE(app::renderPass(**l, p, spec).ok());
  }
  REQUIRE(run[0].ch.at(0).size() == run[1].ch.at(0).size());
  out.links = apart(run[1], 0, run[0], 0, run[0].ch.at(0).size());
  auto l = app::makeOfflineLink(snap, 48000.0, dir);
  REQUIRE(l.ok());
  (*l)->setLoop(views::TransportLoop{at, lapEnd, true});
  REQUIRE((*l)->settleOffline(at, 0.05, 30.0).ok());
  const TempoMap& tempo = p.timeline->tempoMap;
  const auto lap = static_cast<uint64_t>(tempo.ticksToSamples(lapEnd, 48000.0) - tempo.ticksToSamples(at, 48000.0));
  Collect master, bus;
  engine::BusCapture capture;
  capture.buses = {(*l)->trackOutBus(t.track)};
  capture.sinks = {&bus};
  REQUIRE((*l)->renderOffline(at, lap * 8 + 4800, master, 0, &capture).ok());
  out.laps = apart(bus, lap + 4800, bus, lap * 7 + 4800, lap);
  return out;
}

// ---- Songs built here: one track each --------------------------------------------------------------------------------

constexpr Ticks kBar = 4 * kPpq;

struct Song {
  DocumentStore store;
  std::filesystem::path dir;
  TrackId track;
  Song(const std::string& name, TrackKind kind) : dir(std::filesystem::temp_directory_path() / ("pq_test_awake_" + name)) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    track = edit(ops::createTrack(doc(), store.ids(), kind)).tracks.at(0);
  }
  ~Song() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    must(e->command);
    return *e;
  }
  void must(Command c) {
    const Status st = store.dispatch(std::move(c));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  // Three bars: a run and a chord held over the loop's seam.
  void notes() {
    IdSource& ids = store.ids();
    std::vector<Note> n;
    for (int i = 0; i < 8; ++i) n.push_back(playback_fixture::note(ids, i * kPpq + (i % 3) * kPpq / 5, kPpq / 2, (5 * i) % 12, i % 2));
    n.push_back(playback_fixture::note(ids, 7 * kPpq, 3 * kPpq, 4, -1));
    must(AddClip{track, playback_fixture::clip(ids, 0, 3 * kBar, std::move(n), "Notes")});
  }
  // The value block `name` of `module`, in its own units.
  void set(DeviceId module, const char* name, double units) {
    const DeviceId d = test_blocks::member(doc(), module, name);
    REQUIRE_MESSAGE(d.valid(), name);
    must(playback_fixture::inUnits(store, SetDeviceParam{d, std::string(kValueParam), units}));
  }
  // A tremolo: an LFO on a Utility's Gain. 1.37 Hz: no whole number of cycles in the loop, nor in a bar.
  void tremolo(bool synced) {
    const DeviceId util = test_blocks::addModule(store, track, "utility"), lfo = test_blocks::addModule(store, track, "lfo", ops::kOffPath);
    const DeviceId gain = test_blocks::member(doc(), util, "Gain");
    set(util, "Gain", -12.0);
    if (synced) set(lfo, "Sync", 1.0);
    else set(lfo, "Rate", 1.37);
    edit(ops::connectDepthWire(doc(), store.ids(), lfo, "y", gain, std::string(kValueParam), 1.0));
  }
  SampleRef sample(const std::string& name, const std::vector<std::vector<float>>& ch) {
    const std::filesystem::path wav = dir / (name + ".wav");
    REQUIRE(media::writeWav(wav, ch, 48000).ok());
    const std::u8string path = wav.generic_u8string();
    SampleRef s;
    s.id = store.ids().sample();
    s.path.assign(reinterpret_cast<const char*>(path.data()), path.size());
    s.size = std::filesystem::file_size(wav);
    s.frames = static_cast<int64_t>(ch.at(0).size());
    s.rate = 48000.0;
    s.channels = static_cast<uint32_t>(ch.size());
    s.displayName = name;
    return s;
  }
  // A Drum Sequencer into a Drum Sampler of four blips, a note held over the clip.
  void drums() {
    std::vector<DeviceId> heads;
    for (const Device* d : mainPath(doc(), *findTrackPtr(doc(), track)).blocks) heads.push_back(d->id);
    if (!heads.empty()) edit(ops::deleteDevices(doc(), heads));
    const DeviceId kit = test_blocks::addModule(store, track, "drum_sampler", 0);
    const auto pad = [&](uint32_t k) {
      const std::optional<DrumKit> x = drumKitOf(doc(), kit);
      REQUIRE(x.has_value());
      return x->pads.at(k);
    };
    const std::pair<double, DrumRole> pads[] = {{70.0, DrumRole::Kick}, {330.0, DrumRole::Snare}, {3000.0, DrumRole::Hat}, {1200.0, DrumRole::Crash}};
    for (uint32_t k = 0; k < 4; ++k) {
      std::vector<float> x(7200);
      for (size_t i = 0; i < x.size(); ++i) {
        const double at = static_cast<double>(i) / 48000.0;
        x[i] = static_cast<float>(0.6 * std::exp(-at * 40.0) * std::sin(2.0 * std::numbers::pi * pads[k].first * at));
      }
      const SampleRef s = sample("pad" + std::to_string(k), {x});
      must(AddSample{s});
      edit(ops::setSamplerSample(doc(), pad(k).sampler, s.id, std::nullopt, {}));
      edit(ops::setDrumRole(doc(), pad(k).chain, pads[k].second));
    }
    edit(ops::addDevice(doc(), store.ids(), track, noteDevicePatch("drum_sequencer"), DeviceKind::AudioEffect));
    must(AddClip{track, playback_fixture::clip(store.ids(), 0, 3 * kBar, {playback_fixture::note(store.ids(), 0, 3 * kBar, 0)}, "Gate")});
    const Groove g = grooveSetHardness(grooveSetMos(grooveDivide(kBar, 8), 3, 5), 1.0f / 3.0f);
    (void)groove_test::trackGroove(store, track, {GrooveSection{{0, 3 * kBar}, GrooveLayers{g, Groove{}}}});
  }
  // A recording of six seconds, as a bounce leaves it: longer than the loop.
  void bounce() {
    std::vector<std::vector<float>> ch(2, std::vector<float>(6 * 48000));
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < ch[c].size(); ++i) {
        const double at = static_cast<double>(i) / 48000.0;
        ch[c][i] = static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * (220.0 + 3.0 * static_cast<double>(c)) * at) * std::exp(-2.0 * std::fmod(at, 0.4)));
      }
    const SampleRef s = sample("bounce", ch);
    const ops::NewAudioClip nc{track, 0, s.id, "Bounce"};
    edit(ops::addAudioClips(doc(), store.ids(), std::span<const SampleRef>(&s, 1), std::span<const ops::NewAudioClip>(&nc, 1)));
  }
  app::ProjectLink::TrackAwake awake() const {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.freeze = false;
    c.projectDir = dir.string();
    auto l = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    std::vector<float> x(256), y(256);
    float* out[2] = {x.data(), y.data()};
    for (int i = 0; i < 400 && (*l)->readTrackAwake().empty(); ++i) {  // (none told: a compile's topology waits for the audio thread)
      engine::AudioBlock b;
      b.out = out;
      b.numOut = 2;
      b.frames = 256;
      const DenormalGuard dg;
      (*l)->engine().process(b);
      if (i % 8 == 7) (*l)->flush();
    }
    for (const app::ProjectLink::TrackAwake& a : (*l)->readTrackAwake())
      if (a.track == track) return a;
    FAIL("the track is not told");
    return {};
  }
};

// The songs a user's tickets once stood for: what may sleep by the signal graph really repeats, and what it refuses for a
// free phase really does not. The loop ends on no block's edge and at no beat.
TEST_CASE("AF.1 awake: what may sleep repeats: a synth, an LFO in time, a room that stands still, drums, a bounce; a free LFO does not" *
          doctest::test_suite("slow")) {
  constexpr uint32_t kFree = bit(StayLive::FreePhase);
  struct Row {
    std::string name;
    TrackKind kind;
    void (*build)(Song&);
    uint32_t why;  // these bits, and no other but `also`
    uint32_t also;
  };
  const Row rows[] = {
      {"synth", TrackKind::Midi, [](Song& s) { s.notes(); }, 0, 0},
      {"lfo_free", TrackKind::Midi, [](Song& s) { s.notes(), s.tremolo(false); }, kFree, 0},
      {"lfo_synced", TrackKind::Midi, [](Song& s) { s.notes(), s.tremolo(true); }, 0, 0},
      {"room_still", TrackKind::Midi, [](Song& s) { s.notes(), s.set(test_blocks::addModule(s.store, s.track, "reverb"), "Mod", 0.0); }, 0, 0},
      {"room", TrackKind::Midi, [](Song& s) { s.notes(), (void)test_blocks::addModule(s.store, s.track, "reverb"); }, kFree, bit(StayLive::Feedback)},
      {"drums", TrackKind::Midi, [](Song& s) { s.drums(); }, 0, 0},
      {"bounce", TrackKind::Audio, [](Song& s) { s.bounce(); }, 0, 0},
  };
  const Ticks end = 2 * kBar + kPpq / 7;
  for (const Row& row : rows) {
    CAPTURE(row.name);
    Song s(row.name, row.kind);
    row.build(s);
    const app::ProjectLink::TrackAwake a = s.awake();
    INFO(words(a.why));
    CHECK((a.why & row.why) == row.why);
    CHECK((a.why & ~(row.why | row.also)) == 0u);
    const Repeats r = repeats(s.dir.string(), s.store.current(), 0, end, end, a);
    MESSAGE(row.name << ": " << (a.why == 0 ? "may sleep" : words(a.why)) << "; two links " << r.links.whole << " dB apart, " << r.links.worst
                     << " in the worst 50 ms; lap 2 from lap 8: " << r.laps.whole << " / " << r.laps.worst << " dB; settles in " << a.settle << " s");
    REQUIRE(r.links.sounds());
    REQUIRE(r.laps.sounds());
    if (row.why == 0) CHECK(r.links.agree());
    else if (row.also == 0) CHECK_FALSE(r.links.agree());  // (not the Reverb: how much its LFO moves the sound is a matter of its depth)
  }
}

bool surveyAsked() { return std::getenv("PQ_AF_SURVEY") != nullptr || std::getenv("PQ_AF_ONLY") != nullptr; }

}  // namespace

// The survey behind AF.2 (docs/plans/AF.md "What AF.1 decides and found"): every user project that loads plays its own
// song offline over bars with notes; per track its cost, every reason, and whether what may sleep really repeats. The
// tickets hold many states of the same song: the newest of each counts (two are the same song when half of their clips
// are); one that plays nothing is left out. By hand (tickets move, and recordings a song was never saved with are gone, so
// no test may rest on them): PQ_AF_SURVEY=1 runs every song, PQ_AF_ONLY=<substring> the folders that hold it;
// PQ_AF_TRACK=<name> only the tracks of that name.
TEST_CASE("AF.1 survey: which tracks of the user's projects may sleep, by cost and reason" * doctest::test_suite("slow") * doctest::skip(!surveyAsked())) {
  const std::vector<std::string> dirs = pq::test::userProjectDirs();
  if (dirs.empty()) {
    MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
    return;
  }
  auto made = jit::Compiler::create({});
  REQUIRE(made.ok());
  const char* only = std::getenv("PQ_AF_ONLY");
  const char* onlyTrack = std::getenv("PQ_AF_TRACK");
  auto folder = [](const std::string& d) { return std::filesystem::path(d).filename().string(); };
  std::vector<std::string> newest = dirs;
  std::stable_sort(newest.begin(), newest.end(), [&](const std::string& a, const std::string& b) { return folder(a) > folder(b); });
  std::vector<std::vector<std::string>> songs;
  std::vector<Seen> seen;
  uint32_t loadedCount = 0, silent = 0, older = 0;
  for (const std::string& dir : newest) {
    if (only != nullptr && dir.find(only) == std::string::npos) continue;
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
      const TimeSigMap& sig = p.timeline->sigMap;
      const int64_t bar = sig.ticksToBarBeat(from).bar;
      const Repeats r = repeats(dir, loaded->project, from, sig.barToTicks(bar + 8), sig.barToTicks(bar + 4), t);
      char text[160];
      std::snprintf(text, sizeof text, "\n      repeats to %.1f dB (worst 50 ms %.1f), lap 2 to lap 8 %.1f dB (%.1f), settles in %.2f s", r.links.whole,
                    r.links.worst, r.laps.whole, r.laps.worst, t.settle);
      seen.back().details += text;
      if ((t.why & ~kNow) == 0 && r.links.sounds())
        CHECK_MESSAGE(r.links.agree(), name << " / " << seen.back().name << ": " << r.links.whole << " dB, worst " << r.links.worst);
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
