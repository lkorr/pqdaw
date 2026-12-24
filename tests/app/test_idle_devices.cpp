// CP.7: silence costs nothing, whichever devices are on a track. Every stock module (the node menu's), alone and in pairs, on an
// Audio track that nothing plays into: within a second every unit of the project is skipped (interpreter; the decisions are the
// shared image host's). What must run without an input is listed here with the reason, and has to be awake: a module that no
// longer belongs in the list fails as well as a new one that stays awake.
//   Found with it: whatever remembers its input behind a VCA (0 x Value counted as a value, not as silence), everything with an
//   LFO (Reverb, Chorus, Phaser, Auto Pan: its phase moves), the Convolution (it waited out the tail of a sound that never came).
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
#include "pq/app/project_link.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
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
};
// Pairs of which each half sleeps alone.
struct AwakePair {
  std::string_view first, second, why;
};
constexpr AwakePair kPairs[] = {
    {"spread", "merge", "the lanes' values, which are not 0, summed to one"},
    // Not a reason, a gap: two LFOs of which one also draws Auto Filter's display. Each half sleeps alone.
    {"auto_filter", "chorus", "open"}, {"chorus", "auto_filter", "open"},
    {"auto_filter", "phaser", "open"}, {"phaser", "auto_filter", "open"},
    {"auto_filter", "auto_pan", "open"}, {"auto_pan", "auto_filter", "open"},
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

// Whether every unit is skipped in all of the last quarter of a second of `seconds`.
bool sleeps(const std::vector<std::string_view>& chain, double seconds) {
  DocumentStore store;
  store.setDeviceLibrary(&dyn::library());
  auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio);
  REQUIRE(e.ok());
  REQUIRE(store.dispatch(e->command).ok());
  for (const std::string_view key : chain) REQUIRE(test_blocks::addModule(store, e->tracks.at(0), key).valid());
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
    for (const std::string_view key : modules) REQUIRE(test_blocks::addModule(s, ret, key).valid());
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
      bool listed = false;
      for (const AwakePair& p : kPairs) listed = listed || (p.first == a && p.second == b);
      CAPTURE(std::string(a));
      CAPTURE(std::string(b));
      CHECK(sleeps({a, b}, 1.0) == !listed);
      ++pairs;
    }
  MESSAGE(pairs << " pairs");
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
