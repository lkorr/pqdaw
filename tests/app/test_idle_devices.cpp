// CP.7: silence costs nothing, whichever devices are on a track. Every stock module (the node menu's), alone and in pairs, on an
// Audio track that nothing plays into: within a second every unit of the project is skipped (interpreter; the decisions are the
// shared image host's). What must run without an input is listed here with the reason, and has to be awake: a module that no
// longer belongs in the list fails as well as a new one that stays awake.
//   Found with it: whatever remembers its input behind a VCA (0 x Value counted as a value, not as silence), everything with an
//   LFO (Reverb, Chorus, Phaser, Auto Pan: its phase moves), the Convolution (it waited out the tail of a sound that never came).
// A module that runs once per lane (BR25.A2, SL.3), with displays inside it: the same, and a display shows, frame for frame, what it
// would show had nothing ever rested: at rest silence, also one that is opened then after it was closed in the middle of a sound.
// Behind an instrument: the modules with an LFO rest between two notes and play the second one as if they had run on.
// A Return whose sends are all down is skipped while the tracks sound. The reference is the same render with no unit ever
// skipped, bit for bit: a send that opens (by hand, by undo, by its lane) is heard from the very same sample; a tail rings out
// before the Return rests; its LFOs are where running would have brought them, after a jump and a tempo change too.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "lanes_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lanes.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/dsp/curve.h"

using namespace pq;
using namespace pq::doc;
namespace dyn = dynamics_fixture;

namespace {

struct Awake {
  std::string_view key, why;
};
constexpr Awake kGenerators[] = {
    {"phase_acc", "an oscillator's phase: it runs without an input"},
    {"wavetable", "an oscillator: its wave at phase 0 need not be 0"},
    {"lfo", "its output moves"},
    {"noise", "it sounds"},
    {"spread", "its lanes' values, which are not 0: the mixer gets them merged (BR25.A; it refused the cable before)"},
};

bool generates(std::string_view key) {
  for (const Awake& a : kGenerators)
    if (a.key == key) return true;
  return false;
}

std::vector<std::string_view> stockModules() {
  std::vector<std::string_view> keys;
  for (const ModuleInfo& m : moduleInfos())
    if (!m.instrument) keys.push_back(m.key);
  return keys;
}

// Module `key` wired onto the path's end, whatever comes out of it (added there, an Envelope Follower stands beside it: edit_devices.h).
bool wired(DocumentStore& s, TrackId t, std::string_view key) {
  return test_blocks::appendAfter(s, t, std::string(kModuleItemPrefix) + std::string(key)).valid();
}

// Whether every unit is skipped in all of the last quarter of a second of `seconds`.
bool sleeps(const std::vector<std::string_view>& chain, double seconds) {
  DocumentStore store;
  store.setDeviceLibrary(&dyn::library());
  auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio);
  REQUIRE(e.ok());
  REQUIRE(store.dispatch(e->command).ok());
  for (const std::string_view key : chain) REQUIRE(wired(store, e->tracks.at(0), key));
  const uint32_t frames = static_cast<uint32_t>(seconds * dyn::kRate) / dyn::kBlock * dyn::kBlock;
  const dyn::SleepRun r = dyn::sleepRender(store.current(), frames, true);
  const size_t last = static_cast<size_t>(0.25 * dyn::kRate) / dyn::kBlock;
  REQUIRE(r.idle.size() > last);
  for (size_t b = r.idle.size() - last; b < r.idle.size(); ++b)
    if (!r.idle[b]) return false;
  return true;
}

// A held note on a track, its send to a Return with `modules` down.
struct ReturnRig {
  dyn::NoteRig notes{"utility", {{0, 64 * kPpq}}};
  TrackId ret;
  explicit ReturnRig(const std::vector<std::string_view>& modules) {
    DocumentStore& s = notes.store;
    auto e = ops::createTrack(*s.current(), s.ids(), TrackKind::Return, {}, "Return");
    REQUIRE(e.ok());
    REQUIRE(s.dispatch(e->command).ok());
    ret = e->tracks.at(0);
    for (const std::string_view key : modules) REQUIRE(wired(s, ret, key));
    send(kMinVolumeDb);
  }
  void send(float db) { REQUIRE(notes.store.dispatch(SetSendLevel{notes.track, ret, db}).ok()); }
};

struct Played {
  golden::Channels out;
  std::vector<uint32_t> skipped;  // per block: units skipped as idle
};

// `blocks` blocks from the start of the song, every edit of the document followed; `act` before block b.
template <class Act>
Played play(ReturnRig& rig, uint32_t blocks, bool idleUnits, const Act& act) {
  DocumentStore& s = rig.notes.store;
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.idleUnits = idleUnits;
  c.sampleRate = dyn::kRate;
  auto l = app::ProjectLink::create(c, s.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  app::ProjectLink& link = **l;
  const ListenerId sub = s.subscribe([&](const StoreEvent& e) { link.onDocumentChange(e); });
  REQUIRE(link.waitForMetaTables());
  link.play(0);
  Played r;
  r.out.assign(2, {});
  std::vector<float> L(dyn::kBlock), R(dyn::kBlock);
  std::vector<uint64_t> before;
  for (uint32_t b = 0; b < blocks; ++b) {
    act(b, link);
    link.flush();
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, dyn::kBlock, int64_t{b} * dyn::kBlock});
    }
    r.out[0].insert(r.out[0].end(), L.begin(), L.end());
    r.out[1].insert(r.out[1].end(), R.begin(), R.end());
    const engine::ProjectProgram& prog = *link.engine().program();
    before.resize(prog.numUnits(), 0);
    uint32_t n = 0;
    for (uint32_t u = 0; u < prog.numUnits(); ++u) {
      const uint64_t now = prog.unitStats(u).idleBlocks;
      n += now > before[u] ? 1u : 0u;
      before[u] = now;
    }
    r.skipped.push_back(n);
  }
  CHECK(link.lastError().empty());
  s.unsubscribe(sub);
  return r;
}

bool same(const Played& a, const Played& b) {
  for (size_t c = 0; c < 2; ++c)
    if (a.out[c].size() != b.out[c].size() || std::memcmp(a.out[c].data(), b.out[c].data(), a.out[c].size() * sizeof(float)) != 0) return false;
  return true;
}
// The first sample in which the two differ (the size: none).
size_t apart(const Played& a, const Played& b) {
  size_t first = a.out[0].size();
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = 0; i < first; ++i)
      if (a.out[c][i] != b.out[c][i]) first = i;
  return first;
}

// ---- modules that run once per lane ----
constexpr uint32_t kLanes = 3;
// A track with one group: module `kind` with an analyser (Stereo Image) before and one behind everything inside it, which gets the
// track's signal as kLanes stereo lanes, or (`knob` not empty) as it is, with a Spread's lanes on that knob. `song`: behind an
// instrument that plays it.
struct LaneRig {
  DocumentStore store;
  DeviceId mod;
  std::vector<DeviceId> displays;
  LaneRig(ModuleKind kind, std::string_view knob, const std::vector<std::pair<Ticks, Ticks>>& song) {
    store.setDeviceLibrary(&dyn::library());
    auto e = ops::createTrack(*store.current(), store.ids(), song.empty() ? TrackKind::Audio : TrackKind::Midi);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    const TrackId track = e->tracks.at(0);
    std::vector<Note> notes;
    for (const auto& [start, length] : song) notes.push_back(playback_fixture::note(store.ids(), start, length, 0));
    if (!song.empty())
      REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, song.back().first + 4 * kPpq, notes, "Notes")}).ok());
    IdSource ids;
    BlockSet m = moduleBlocks(kind);  // (its ids count from 1: the rest of the set starts behind them)
    for (const DevicePtr& d : m.devices)
      while (ids.device().value < d->id.value) {}
    for (const Wire& w : m.wires)
      while (ids.wire().value < w.id.value) {}
    lanes_fixture::Circuit c(ids);
    const DeviceId g = m.devices.front()->id;
    auto top = std::make_shared<Device>(*m.devices.front());
    top->group = c.group;
    m.devices.front() = top;
    DeviceId control;
    for (const DevicePtr& d : m.devices)
      if (isValueDevice(*d) && d->name == knob && !control.valid()) control = d->id;
    auto analyser = [&] {
      auto d = std::make_shared<Device>(*makeDevice(ids.device(), std::string(kMetaDevicePrefix) + "stereo_image", DeviceKind::AudioEffect));
      d->group = g;
      c.set.devices.push_back(d);
      return d->id;
    };
    const DeviceId in = analyser(), out = analyser();
    bool reads = false, writes = false;  // (a module may have no input, or no output)
    for (Wire& w : m.wires) {
      if (w.from == g && w.port == kGroupInPort) w.from = in, w.port = "out", reads = true;
      if (w.to == g && w.param == kGroupOutPort) w.to = out, w.param = "in", writes = true;
    }
    if (reads) c.wire(g, kGroupInPort, in, "in");
    if (writes) c.wire(out, "out", g, kGroupOutPort);
    c.take(std::move(m));
    if (knob.empty()) {
      LaneModuleOptions o;
      o.inGroup = c.group;
      o.lanes = kLanes;
      o.stereo = true;
      LaneModuleRoles r;
      c.take(laneModuleBlocks(ids, LaneModule::Lanes, o, &r));
      c.wire(c.group, kGroupInPort, r.group, kMainPort);
      c.wire(r.group, kMainPort, g, kMainPort);
    } else {
      REQUIRE(control.valid());
      SpreadOptions o;
      o.inGroup = c.group;
      o.lanes = kLanes;
      o.max = 0.1;
      SpreadRoles r;
      c.take(spreadBlocks(ids, o, &r));
      c.wire(r.group, "y", control, kValueParam);
      c.wire(c.group, kGroupInPort, g, kMainPort);
    }
    c.out(g, kMainPort);
    auto p = ops::pasteBlocks(*store.current(), store.ids(), track, c.set);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    REQUIRE(store.dispatch(p->command).ok());
    for (const auto& [was, now] : p->copies) {
      if (was == g) mod = now;
      if ((was == in && reads) || (was == out && writes)) displays.push_back(now);
    }
    auto q = ops::insertOnPath(*store.current(), store.ids(), p->devices.at(0), song.empty() ? 0 : 1);
    REQUIRE_MESSAGE(q.ok(), (q.ok() ? std::string() : q.error().message));
    REQUIRE(store.dispatch(q->command).ok());
  }
  bool perLane() const { return laneWidths(*store.current()).replicatedOf(mod) == kLanes; }
};

struct Watched {
  golden::Channels out;
  std::vector<uint8_t> idle;               // per block: every unit was skipped
  std::vector<std::vector<float>> frames;  // per display: what it got while it was open, block by block, left then right
};
// `shut` … `opened`: the blocks in which no display is open.
Watched watch(const LaneRig& rig, uint32_t blocks, bool idleUnits, uint32_t shut, uint32_t opened) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.idleUnits = idleUnits;
  c.sampleRate = dyn::kRate;
  auto l = app::ProjectLink::create(c, rig.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  app::ProjectLink& link = **l;
  REQUIRE(link.waitForMetaTables());
  std::vector<std::shared_ptr<TapRing>> rings;
  for (const DeviceId d : rig.displays) {
    rings.push_back(link.deviceAnalysisTap(d));
    REQUIRE(rings.back() != nullptr);
    rings.back()->addReader();
  }
  link.play(0);
  Watched r;
  r.out.assign(2, {});
  r.frames.resize(rings.size());
  std::vector<float> L(dyn::kBlock), R(dyn::kBlock);
  const engine::ProjectProgram& prog = *link.engine().program();
  std::vector<uint64_t> before(prog.numUnits(), 0);
  for (uint32_t b = 0; b < blocks; ++b) {
    for (const auto& ring : rings) {
      if (b == shut) ring->removeReader();
      if (b == opened) ring->addReader();
    }
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, dyn::kBlock, int64_t{b} * dyn::kBlock});
    }
    r.out[0].insert(r.out[0].end(), L.begin(), L.end());
    r.out[1].insert(r.out[1].end(), R.begin(), R.end());
    bool all = true;
    for (uint32_t u = 0; u < prog.numUnits(); ++u) {
      const uint64_t now = prog.unitStats(u).idleBlocks;
      all = all && now == before[u] + 1;
      before[u] = now;
    }
    r.idle.push_back(all ? 1 : 0);
    if (b >= shut && b < opened) continue;
    for (size_t i = 0; i < rings.size(); ++i)
      for (uint32_t side = 0; side < 2; ++side) {
        REQUIRE(rings[i]->read(side, rings[i]->written() - dyn::kBlock, dyn::kBlock, L.data()) == dyn::kBlock);
        r.frames[i].insert(r.frames[i].end(), L.begin(), L.end());
      }
  }
  for (const auto& ring : rings) ring->removeReader();
  CHECK(link.lastError().empty());
  return r;
}

}  // namespace

TEST_CASE("CP.7 idle devices: every stock module sleeps within a second of silence, but for those that make a signal") {
  const std::vector<std::string_view> keys = stockModules();
  REQUIRE(keys.size() > 30);
  for (const std::string_view key : keys) {
    CAPTURE(std::string(key));
    CHECK(sleeps({key}, 1.0) == !generates(key));
  }
  for (const Awake& a : kGenerators) CHECK_MESSAGE(std::find(keys.begin(), keys.end(), a.key) != keys.end(), std::string(a.key));
}

TEST_CASE("CP.7 idle devices: every pair of stock modules sleeps within a second of silence" * doctest::test_suite("slow")) {
  const std::vector<std::string_view> keys = stockModules();
  size_t pairs = 0;
  for (const std::string_view a : keys)
    for (const std::string_view b : keys) {
      if (generates(a) || generates(b)) continue;  // (what follows a generator runs; one that follows something still generates)
      CAPTURE(std::string(a));
      CAPTURE(std::string(b));
      CHECK(sleeps({a, b}, 1.0));
      ++pairs;
    }
  MESSAGE(pairs << " pairs");
}

TEST_CASE("CP.7 idle devices: a module that runs once per lane rests, and its displays show what they would had it never rested" *
          doctest::test_suite("slow")) {
  struct Case {
    ModuleKind kind;
    std::string_view knob;  // where the lanes go ("": into its input)
  };
  constexpr uint32_t kSecond = static_cast<uint32_t>(8 * dyn::kBeat) / dyn::kBlock, kBlocks = kSecond + 200;
  constexpr uint32_t kInNote = 40, kAtRest = kSecond - 600;  // 53 ms, in the first note; 0.8 s before the second
  for (const Case& k : {Case{ModuleKind::Utility, "Gain"}, Case{ModuleKind::Utility, ""}, Case{ModuleKind::StereoImager, "Wide"},
                        Case{ModuleKind::StereoImager, ""}}) {
    CAPTURE(static_cast<int>(k.kind));
    CAPTURE(std::string(k.knob));
    const LaneRig rig(k.kind, k.knob, {{0, kPpq / 4}, {8 * kPpq, kPpq / 4}});
    REQUIRE(rig.perLane());
    REQUIRE(rig.displays.size() == 2);
    for (const bool closed : {false, true}) {  // the displays open all the time; closed in the note, open again at rest
      CAPTURE(closed);
      const uint32_t shut = closed ? kInNote : kBlocks, opened = closed ? kAtRest : kBlocks;
      const Watched rested = watch(rig, kBlocks, true, shut, opened), ran = watch(rig, kBlocks, false, shut, opened);
      CHECK(std::all_of(rested.idle.begin() + kSecond - 900, rested.idle.begin() + kAtRest, [](uint8_t x) { return x != 0; }));
      // (A display that opens has its source run on once; then all rests again.)
      CHECK(std::all_of(rested.idle.begin() + kAtRest + 100, rested.idle.begin() + kSecond - 1, [](uint8_t x) { return x != 0; }));
      CHECK(rested.idle.back() == 0);
      CHECK(rested.out == ran.out);
      for (size_t i = 0; i < rig.displays.size(); ++i) {
        const std::vector<float>&a = rested.frames[i], &b = ran.frames[i];
        CHECK(a == b);
        const size_t perBlock = size_t{2} * dyn::kBlock, rest = (closed ? kInNote : kAtRest) * perBlock;  // where kAtRest is in it
        CHECK(dyn::peakOf(a, 0, kInNote * perBlock) > 1e-3);
        CHECK(dyn::peakOf(a, rest, rest + 590 * perBlock) == 0.0);
        CHECK(dyn::peakOf(a, rest + 600 * perBlock, a.size()) > 1e-3);
      }
    }
  }
}

TEST_CASE("CP.7 idle devices: every stock module with stereo lanes in its input, displays inside and open, sleeps within a second of silence" *
          doctest::test_suite("slow")) {
  uint32_t perLane = 0;
  for (const ModuleInfo& m : moduleInfos()) {
    if (m.instrument || generates(m.key)) continue;
    CAPTURE(std::string(m.key));
    const LaneRig rig(m.kind, "", {});
    constexpr uint32_t kBlocks = static_cast<uint32_t>(dyn::kRate) / dyn::kBlock;
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = dyn::kRate;
    auto l = app::ProjectLink::create(c, rig.store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForMetaTables());
    for (const DeviceId d : rig.displays) {
      const std::shared_ptr<TapRing> ring = link.deviceAnalysisTap(d);
      REQUIRE(ring != nullptr);
      ring->addReader();
    }
    link.play(0);
    const engine::ProjectProgram& prog = *link.engine().program();
    std::vector<float> L(dyn::kBlock), R(dyn::kBlock);
    std::vector<uint64_t> before(prog.numUnits(), 0);
    for (uint32_t b = 0; b < kBlocks; ++b) {
      if (b == kBlocks - 100)
        for (uint32_t u = 0; u < prog.numUnits(); ++u) before[u] = prog.unitStats(u).idleBlocks;
      float* ch[2] = {L.data(), R.data()};
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, dyn::kBlock, int64_t{b} * dyn::kBlock});
    }
    for (uint32_t u = 0; u < prog.numUnits(); ++u) CHECK(prog.unitStats(u).idleBlocks == before[u] + 100);
    perLane += rig.perLane() ? 1u : 0u;
  }
  CHECK(perLane >= 8);
  MESSAGE(perLane << " modules run once per lane");
}

TEST_CASE("CP.7 idle devices: a module with an LFO rests between two notes, and the second one sounds as if it had run on") {
  // checkSleeps: the same samples, bit for bit, whether units may idle or not, over a rest of 7 s.
  for (const std::string_view key : {"chorus", "phaser", "auto_pan"}) {
    CAPTURE(std::string(key));
    dyn::NoteRig r(key, {{0, kPpq / 4}, {14 * kPpq, kPpq / 4}});
    (void)dyn::checkSleeps(r.store.current(), 14.0, 1.0);
  }
}

TEST_CASE("CP.7 idle devices: a send that opens after the Return rested is heard from the same sample as if it had never rested") {
  constexpr uint32_t kBlocks = 1500, kOpens = 900;  // 1.2 s; 2 s
  enum class How { Never, Hand, Undo, Lane };
  auto run = [&](How how, bool idleUnits) {
    ReturnRig rig({"chorus"});
    if (how == How::Undo) rig.send(-3.0f), rig.send(kMinVolumeDb);  // (undone below)
    if (how == How::Lane) {  // a step in the middle of a block, 900 blocks in
      auto lane = std::make_shared<AutomationLane>();
      DocumentStore& s = rig.notes.store;
      lane->id = s.ids().lane();
      lane->param = ParamRef{ParamKind::TrackSend, rig.notes.track.value, rig.ret.value};
      const Ticks at = static_cast<Ticks>((kOpens + 0.5) * dyn::kBlock / dyn::kBeat * static_cast<double>(kPpq));
      lane->points = {{0, kMinVolumeDb, 0.0f, s.ids().breakpoint()}, {at, kMinVolumeDb, 0.0f, s.ids().breakpoint()},
                      {at, -3.0f, 0.0f, s.ids().breakpoint()}};
      const Status st = s.dispatch(AddAutomationLane{rig.notes.track, lane});
      REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    }
    return play(rig, kBlocks, idleUnits, [&](uint32_t b, app::ProjectLink&) {
      if (b != kOpens) return;
      if (how == How::Hand) rig.send(-3.0f);
      if (how == How::Undo) REQUIRE(rig.notes.store.undo());
    });
  };
  const Played never = run(How::Never, false);
  REQUIRE(dyn::peakOf(never.out[0], kOpens * dyn::kBlock, never.out[0].size()) > 1e-3);  // the note is held
  for (const How how : {How::Hand, How::Undo, How::Lane}) {
    CAPTURE(static_cast<int>(how));
    const Played rested = run(how, true), ran = run(how, false);
    CHECK(rested.skipped[kOpens - 1] >= 1);  // the Return
    CHECK(rested.skipped[kOpens + 2] == 0);
    CHECK(same(rested, ran));
    const size_t heard = apart(rested, never), opens = kOpens * dyn::kBlock;
    MESSAGE("the open send is heard " << static_cast<double>(heard) - static_cast<double>(opens) << " samples after the block began");
    CHECK(heard >= opens);
    CHECK(heard <= opens + (how == How::Lane ? dyn::kBlock : 0u));  // (the lane steps inside the block)
  }
}

TEST_CASE("CP.7 idle devices: the tail of a Return rings out before it rests, after its send went down") {
  constexpr uint32_t kShut = 400, kBlocks = 9000;  // 12 s
  for (const std::string_view key : {"delay_tap", "reverb"}) {
    CAPTURE(std::string(key));
    auto run = [&](bool idleUnits) {
      ReturnRig rig({key});
      rig.send(0.0f);
      if (key == "reverb") {
        const DeviceId v = test_blocks::member(*rig.notes.store.current(), findTrackPtr(*rig.notes.store.current(), rig.ret)->devices.at(0)->id, "Decay");
        REQUIRE(v.valid());
        const dsp::Curve& c = *findDevice(*rig.notes.store.current(), v).device->curve(kValueParam);
        REQUIRE(rig.notes.store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, 0.3), 0.0)}).ok());
      }
      return play(rig, kBlocks, idleUnits, [&](uint32_t b, app::ProjectLink&) {
        if (b == kShut) rig.send(kMinVolumeDb);
      });
    };
    const Played rested = run(true), ran = run(false);
    CHECK(same(rested, ran));
    CHECK(rested.skipped[kShut + 40] == 0);  // 50 ms after: the tail
    CHECK(rested.skipped.back() >= 1);
    uint32_t from = kBlocks;
    while (from > 0 && rested.skipped[from - 1] != 0) --from;
    MESSAGE(key << ": the Return rests " << (from - kShut) * dyn::kBlock / dyn::kRate << " s after its send went down");
  }
}

TEST_CASE("CP.7 idle devices: a Return's LFO that slept is where it would have been, after a jump and a tempo change too") {
  constexpr uint32_t kOpens = 1500, kBlocks = 2400;
  auto run = [&](bool idleUnits, bool moved) {
    ReturnRig rig({"chorus", "phaser", "auto_pan"});
    return play(rig, kBlocks, idleUnits, [&](uint32_t b, app::ProjectLink& link) {
      if (moved && b == 700) link.locate(9 * kPpq + kPpq / 3);
      if (moved && b == 1000) REQUIRE(rig.notes.store.dispatch(SetTempoMap{{{0, 97.0, TempoCurve::Step}}}).ok());
      if (moved && b == 1200) link.locate(2 * kPpq);
      if (b == kOpens) rig.send(0.0f);
    });
  };
  for (const bool moved : {false, true}) {
    CAPTURE(moved);
    const Played rested = run(true, moved), ran = run(false, moved);
    CHECK(rested.skipped[600] >= 1);
    CHECK(rested.skipped[1150] >= 1);
    CHECK(rested.skipped[kOpens - 1] >= 1);
    CHECK(rested.skipped[kOpens + 2] == 0);
    CHECK(same(rested, ran));
  }
}
