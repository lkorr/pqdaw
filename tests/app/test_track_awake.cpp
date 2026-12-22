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

#include "../support/blocks.h"
#include "../user_projects.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/tap_ring.h"
#include "pq/document/edit_devices.h"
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
    for (int i = 0; i < 8; ++i) {
      engine::AudioBlock b;
      b.out = out;
      b.numOut = 2;
      b.frames = 256;
      link->engine().process(b);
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
