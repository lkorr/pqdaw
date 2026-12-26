// VP.11 (docs/plans/VP.md "### VP.11"; ARCHITECTURE "Plugin hosting" → MTS-ESP): the MTS-ESP master through the playback
// link, against a fake LibMTS (tests/app/fake_libmts: <build>/test_plugins/mts/LIBMTS.dll, the SDK's exports, recording):
//   absent       a missing LIBMTS.dll: not available (the reason), enable registers nothing, nothing crashes;
//   refused      another master registered: refused with the reason; with IPC, Reinitialise registers;
//   tables       the default tuning's key map is table 0 (scale name = the tuning's name); a tuning change (the default
//                tuning switched) republishes it; disable deregisters;
//   morph        a 5L2s generator lane (tests/app/fixtures/tuning_automation) as the project's source: the engine's table
//                follows the lane block by block (each block's table == the tuning at the lane's value then), the
//                master pushes the latest; every block under RtScope (the publish path is the audio thread's);
//   channels     a plugin in MtsEsp mode on a track in another tuning gets table 1 on MIDI channel 2 (multi-channel),
//                one on the source's tuning channel 1 (table 0); pq_test_synth hears plain keys on those channels (the
//                nearest table key: 60 + the 31-EDO degree), no bend, no expression; the device line says what applies.
// Every block runs on the test builds' 2-thread chaos pool (pq/core/parallel_test.h).
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "fake_libmts/fake_libmts.h"
#include "playback_fixture.h"
#include "pq/app/mts_esp.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/project_link.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/time.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/serialize.h"
#include "pq/engine/automation.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/tuning/tuning.h"

using namespace pq;
using namespace pq::doc;
using pq::plugins::PluginFormat;
namespace fs = std::filesystem;

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kBlock = 256;

fs::path fakePath() { return fs::path(PQ_TEST_PLUGINS_DIR) / "mts" / "LIBMTS.dll"; }

// The fake's test controls (the master loads the same module: one state).
struct Fake {
  HMODULE m;
  Fake() : m(LoadLibraryW(fakePath().wstring().c_str())) {
    REQUIRE_MESSAGE(m != nullptr, fakePath().string());
    reset();
  }
  ~Fake() { FreeLibrary(m); }
  template <class F>
  F fn(const char* name) const {
    auto f = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name)));
    REQUIRE(f != nullptr);
    return f;
  }
  void reset() const { fn<FakeMtsResetFn>("fake_mts_reset")(); }
  void otherMaster(bool on) const { fn<FakeMtsSetFn>("fake_mts_set_other_master")(on ? 1 : 0); }
  void clients(int32_t n) const { fn<FakeMtsSetFn>("fake_mts_set_clients")(n); }
  void ipc(bool on) const { fn<FakeMtsSetFn>("fake_mts_set_ipc")(on ? 1 : 0); }
  std::unique_ptr<FakeMtsState> state() const {
    auto s = std::make_unique<FakeMtsState>();
    fn<FakeMtsStateFn>("fake_mts_state")(s.get());
    return s;
  }
  // Waits (≤ 2 s) until `pred(state)` holds; the master's thread pushes every 1 ms.
  template <class P>
  bool wait(P pred) const {
    for (int i = 0; i < 400; ++i) {
      if (pred(*state())) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
};

double cents(double a, double b) { return 1200.0 * std::log2(a / b); }
double edo(int n, int degree, double ref = tuning::kDefaultReferenceHz) { return ref * std::exp2(double(degree) / n); }

// A link the test drives block by block (no device), with its document's edits.
struct Live {
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub{};
  DocumentStore* store = nullptr;
  int64_t time = 0;
  explicit Live(DocumentStore& s) : store(&s) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = kRate;
    c.blockFrames = kBlock;
    auto made = app::ProjectLink::create(c, s.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    sub = s.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  ~Live() { store->unsubscribe(sub); }
  // `blocks` engine blocks, each under RtScope (no allocation on the audio thread: the MTS-ESP publish path included);
  // `after(block)` runs between them.
  template <class F>
  void run(uint32_t blocks, F after) {
    std::vector<float> l(kBlock), r(kBlock);
    for (uint32_t k = 0; k < blocks; ++k) {
      float* ch[2] = {l.data(), r.data()};
      alloc_trap::ExpectViolations expect;
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
      }
      CHECK(expect.count() == 0);
      time += kBlock;
      after(k);
    }
  }
  void run(uint32_t blocks) {
    run(blocks, [](uint32_t) {});
  }
  engine::MtsOutput::Table table(uint32_t k) const {
    engine::MtsOutput::Table t;
    link->mtsOutput()->read(k, t);
    return t;
  }
};

PluginRef refOf(const std::string& path) {
  const plugins::PluginDescriptor d = pqt::describeOne(path);
  REQUIRE_MESSAGE(!d.uid.empty(), path);
  return app::pluginRefOf(d);
}

struct KeepLoaded {
  HMODULE m;
  explicit KeepLoaded(const std::string& path) : m(LoadLibraryW(pqt::binaryPath(path).wstring().c_str())) { REQUIRE(m != nullptr); }
  ~KeepLoaded() { FreeLibrary(m); }
};

}  // namespace

TEST_CASE("VP.11 MTS-ESP: a missing LIBMTS.dll is not available (the reason), registers nothing, never crashes") {
  app::MtsEspMaster m((fakePath().parent_path() / "absent" / "LIBMTS.dll").wstring());
  const app::MtsEspMaster::Status s = m.status();
  CHECK_FALSE(s.available);
  CHECK(s.message.find("not installed") != std::string::npos);
  auto out = std::make_shared<engine::MtsOutput>();
  CHECK_FALSE(m.enable(out).registered);
  CHECK_FALSE(m.registered());
  m.disable();
  app::MtsEspMaster none(L"");  // no Common Files folder
  CHECK_FALSE(none.status().available);
}

TEST_CASE("VP.11 MTS-ESP: refused while another master is registered; Reinitialise (IPC) registers") {
  Fake fake;
  auto out = std::make_shared<engine::MtsOutput>();
  fake.otherMaster(true);
  {
    app::MtsEspMaster m(fakePath().wstring());
    app::MtsEspMaster::Status s = m.enable(out);
    CHECK(s.available);
    CHECK_FALSE(s.registered);
    CHECK(s.message.find("Another MTS-ESP master") != std::string::npos);
    CHECK_FALSE(s.canReinitialise);  // no IPC: a master in this process (nothing to reset)
    CHECK(fake.state()->registrations == 0);
    fake.ipc(true);
    s = m.enable(out);
    CHECK_FALSE(s.registered);
    CHECK(s.canReinitialise);
    s = m.reinitialise(out);
    CHECK(s.registered);
    CHECK(s.clients == 2);
    const auto st = fake.state();
    CHECK(st->reinits == 1);
    CHECK(st->registrations == 1);
    CHECK(st->registered == 1);
  }  // the destructor deregisters
  CHECK(fake.state()->registered == 0);
  CHECK(fake.state()->deregistrations == 1);
}

// At rest the push thread asks for the number of clients at every turn: the fake counts its turns.
TEST_CASE("OPT I8 MTS-ESP: with no client the push thread rests longer; a change still arrives") {
  Fake fake;
  fake.clients(0);
  auto out = std::make_shared<engine::MtsOutput>();
  app::MtsEspMaster m(fakePath().wstring());
  REQUIRE(m.enable(out).registered);
  REQUIRE(fake.wait([](const FakeMtsState& s) { return s.clientAsks > 0; }));
  const int32_t before = fake.state()->clientAsks;
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  CHECK(fake.state()->clientAsks - before <= 12);  // 10; every 5 ms it was 100
  double hz[engine::kMtsKeys];
  std::fill(std::begin(hz), std::end(hz), 321.0);
  const uint64_t mapped[2] = {~uint64_t{0}, ~uint64_t{0}};
  out->write(0, true, hz, mapped);
  CHECK(fake.wait([](const FakeMtsState& s) { return s.table[60] == 321.0; }));
}

TEST_CASE("TB.5 MTS-ESP: another project's tables and scale name, the registration kept") {
  Fake fake;
  DocumentStore s1, s2;
  for (DocumentStore* s : {&s1, &s2}) s->setDeviceLibrary(&playback_fixture::unitsLibrary());
  const TuningId t19 = s2.ids().tuning();
  TuningSlot s19{t19, "19-EDO", Colour{0x22AA44}, {}};
  s19.def.system = tuning::Edo::make(19).value();
  REQUIRE(s2.dispatch(AddTuning{s19}).ok());
  REQUIRE(s2.dispatch(SetDefaultTuning{t19}).ok());
  Live a(s1), b(s2);
  app::MtsEspMaster m(fakePath().wstring());
  m.setOutput(b.link->mtsOutput());  // not registered: nothing
  CHECK_FALSE(m.registered());
  REQUIRE(m.enable(a.link->mtsOutput()).registered);
  a.link->setMtsMaster(&m);
  a.run(4);
  b.run(4);
  auto pushed = [&](int edoOf, const char* name) {
    return fake.wait([&](const FakeMtsState& st) {
      return std::fabs(st.table[61] - edo(edoOf, 1)) < 1e-9 && std::string(st.scaleName) == name;
    });
  };
  CHECK(pushed(12, "Tuning A"));
  // What AudioDeviceManager::retarget does.
  a.link->setMtsMaster(nullptr);
  m.setOutput(b.link->mtsOutput());
  b.link->setMtsMaster(&m);
  b.run(4);
  CHECK(m.registered());
  CHECK(pushed(19, "19-EDO"));
  CHECK(a.link->mtsTablesPublished() == 0);
  a.link.reset();  // its tab is closed
  CHECK(fake.state()->registrations == 1);
  CHECK(fake.state()->deregistrations == 0);
  m.disable();
  CHECK(fake.state()->deregistrations == 1);
}

TEST_CASE("VP.11 MTS-ESP: the default tuning is table 0; switching the default tuning republishes it") {
  Fake fake;
  DocumentStore store;
  store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  Live live(store);
  app::MtsEspMaster master(fakePath().wstring());
  REQUIRE(master.enable(live.link->mtsOutput()).registered);
  live.link->setMtsMaster(&master);
  CHECK(live.link->mtsTablesPublished() == 1);
  live.run(4);
  const engine::MtsOutput::Table t = live.table(0);
  REQUIRE(t.used);
  for (int k = 0; k < 128; ++k) CHECK(std::fabs(cents(t.hz[k], edo(12, k - 60))) < 1e-9);  // 12-EDO from key 60
  CHECK(fake.wait([](const FakeMtsState& s) { return s.tablePushes > 0 && std::fabs(s.table[69] - edo(12, 9)) < 1e-9; }));
  CHECK(std::string(fake.state()->scaleName) == "Tuning A");
  CHECK(fake.state()->multi[1] == 0);
  // A 31-EDO tuning becomes the project's default: table 0 follows.
  const TuningId t31 = store.ids().tuning();
  TuningSlot s31{t31, "31-EDO", Colour{0x22AA44}, {}};
  s31.def.system = tuning::Edo::make(31).value();
  REQUIRE(store.dispatch(AddTuning{s31}).ok());
  REQUIRE(store.dispatch(SetDefaultTuning{t31}).ok());
  live.link->flush();
  live.run(4);
  CHECK(std::fabs(cents(live.table(0).hz[61], edo(31, 1))) < 1e-9);
  CHECK(fake.wait([](const FakeMtsState& s) { return std::fabs(cents(s.table[91], edo(31, 31))) < 1e-9; }));
  CHECK(fake.wait([](const FakeMtsState& s) { return std::string(s.scaleName) == "31-EDO"; }));
  // Off: deregistered; the link publishes nothing any more (no plugin needs a table).
  master.disable();
  live.link->mtsMasterChanged();
  CHECK(live.link->mtsTablesPublished() == 0);
  live.run(2);
  CHECK_FALSE(live.table(0).used);
  CHECK(fake.state()->registered == 0);
  live.link->setMtsMaster(nullptr);
}

TEST_CASE("VP.11 MTS-ESP: a tuning signal's automation moves the table block by block; the master pushes the latest") {
  // tests/app/fixtures/tuning_automation: track 3 ("Glide") in 5L2s (tuning 4) with a generator lane 700 → 740 c over
  // 2 s (crossing 3\5 = 720 c at 1 s).
  auto l = loadProject((fs::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "tuning_automation").string());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  DocumentStore store(l->project);
  store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  playback_fixture::clearHead(store, TrackId{3});
  test_blocks::addProbeInstruments(store);
  REQUIRE(store.dispatch(SetMtsEspSource{TrackId{3}}).ok());
  const Project& p0 = *store.current();
  const TuningSlot* mos = findTuning(p0, TuningId{4});
  REQUIRE(mos != nullptr);
  std::vector<engine::AutomationPoint> pts;
  for (const Breakpoint& b : p0.tracks.front()->lanes.front()->points) pts.push_back({b.tick, b.value, b.curve});
  const TempoMap tm;
  auto laneAt = [&](int64_t n) {
    return engine::evalAutomation(std::span<const engine::AutomationPoint>(pts), tm.samplesToTicks(n, kRate));
  };
  // Key k of the track (Keys input, the 5L2s tuning, no .kbm): degree k − 60 → its Hz at generator g.
  auto keyHz = [&](int key, double g) {
    TuningDef d = mos->def;
    tuning::MosParams mp = *d.mos();
    mp.generator = g;
    d.system = mp;
    const tuning::Tuning t = buildTuning(d).value();
    const int deg = key - 60, eq = deg >= 0 ? deg / 7 : -((-deg + 6) / 7);
    return *tuning::resolveHzDouble(tuning::PitchId::fromDegree(deg - 7 * eq, eq), t, {});
  };
  Fake fake;
  Live live(store);
  app::MtsEspMaster master(fakePath().wstring());
  REQUIRE(master.enable(live.link->mtsOutput()).registered);
  live.link->setMtsMaster(&master);
  live.link->play(0);
  const uint32_t blocks = static_cast<uint32_t>(2.0 * kRate / kBlock);
  uint64_t lastVersion = 0;
  uint32_t moved = 0, checked = 0;
  double worst = 0.0;
  live.run(blocks, [&](uint32_t k) {
    const engine::MtsOutput::Table t = live.table(0);
    REQUIRE(t.used);
    if (t.version != lastVersion) ++moved;
    lastVersion = t.version;
    // The block's table is the tuning at the lane's value within the block (the param block holds one value per block).
    if (k < 4 || (k > blocks / 2 - 4 && k < blocks / 2 + 4)) return;  // the transport's start; the 720 c crossing
    const int64_t a = int64_t(k) * kBlock, b = a + kBlock;
    for (int key : {53, 60, 62, 64, 67, 74, 81}) {
      const double lo = keyHz(key, laneAt(a)), hi = keyHz(key, laneAt(b));
      const double off = std::min(std::fabs(cents(t.hz[key], lo)), std::fabs(cents(t.hz[key], hi)));
      const bool inside = (t.hz[key] - lo) * (t.hz[key] - hi) <= 0.0;
      worst = std::max(worst, inside ? 0.0 : off);
      ++checked;
    }
  });
  MESSAGE("table versions over " << blocks << " blocks of the 2 s lane: " << moved << "; worst miss " << worst << " c");
  CHECK(checked > 0);
  CHECK(worst < 1e-3);  // (the param block holds the lane as float32: ~1e-4 c)
  CHECK(moved >= blocks - 8);  // a new table in (almost) every block of the ramp
  const engine::MtsOutput::Table last = live.table(0);
  CHECK(fake.wait([&](const FakeMtsState& s) { return s.table[62] == last.hz[62] && s.table[81] == last.hz[81]; }));
  CHECK(std::fabs(cents(last.hz[62], keyHz(62, 740.0))) < 0.5);  // at the lane's end (within the last block's move)
  live.link->setMtsMaster(nullptr);
}

TEST_CASE("VP.11 MTS-ESP: a plugin on a track in another tuning gets its own channel's table; MtsEsp pitch out sends plain keys") {
  const std::string path = pqt::synthPath(PluginFormat::Clap);
  KeepLoaded keep(path);
  (void)pqt::drainLog(path);
  Fake fake;
  DocumentStore store;
  store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  IdSource& ids = store.ids();
  auto track = [&](const char* name) {
    auto e = ops::createTrack(*store.current(), ids, TrackKind::Midi, {}, name);
    test_blocks::dispatchEdit(store, e);
    return e->tracks.at(0);
  };
  const TrackId lead = track("Lead"), bass = track("Bass");
  const TuningId t31 = ids.tuning();
  TuningSlot s31{t31, "31-EDO", Colour{0x22AA44}, {}};
  s31.def.system = tuning::Edo::make(31).value();
  REQUIRE(store.dispatch(AddTuning{s31}).ok());
  REQUIRE(store.dispatch(SetTrackTuning{lead, TuningAssignment::mainTuning(t31)}).ok());
  const std::vector<int32_t> degrees{0, 10, 31, -4};
  std::vector<Note> n;
  for (size_t i = 0; i < degrees.size(); ++i) {
    const int32_t d = degrees[i], eq = d >= 0 ? d / 31 : -((-d + 30) / 31);
    n.push_back(playback_fixture::note(ids, Ticks(i) * kPpq / 4, kPpq / 8, d - 31 * eq, eq, 100.0f));
  }
  REQUIRE(store.dispatch(AddClip{lead, playback_fixture::clip(ids, 0, 2 * kPpq, std::move(n), "Lead")}).ok());
  std::vector<Note> nb{playback_fixture::note(ids, 0, kPpq / 8, 7, 0, 100.0f)};  // 12-EDO degree 7: key 67
  REQUIRE(store.dispatch(AddClip{bass, playback_fixture::clip(ids, 0, 2 * kPpq, std::move(nb), "Bass")}).ok());
  auto synth = [&](TrackId t) {
    auto e = ops::addPluginDevice(*store.current(), ids, t, refOf(path), true, kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    test_blocks::dispatchEdit(store, e);
    const DeviceId d = e->devices.at(0);
    REQUIRE(store.dispatch(SetDeviceSetting{d, std::string(kPluginPitchOutSetting), double(int(PluginPitchOut::MtsEsp))}).ok());
    return d;
  };
  const DeviceId synthLead = synth(lead), synthBass = synth(bass);
  (void)pqt::drainLog(path);  // VP.13a: describing it (refOf) plays a note with a tuning expression (the scan's check)
  Live live(store);
  // Without the master the plugins still get their tables (their key choice) and the line says the master is off.
  CHECK(live.link->mtsTablesPublished() == 2);
  CHECK(live.link->mtsChannelOf(synthLead) == 1);
  CHECK(live.link->mtsChannelOf(synthBass) == 0);
  bool wrong = false;  // (IS.8d: the circuit marks what is wrong, not what may be)
  CHECK(live.link->mtsProblem(synthLead, &wrong).find("master is off") != std::string::npos);
  CHECK(wrong);
  app::MtsEspMaster master(fakePath().wstring());
  REQUIRE(master.enable(live.link->mtsOutput()).registered);
  live.link->setMtsMaster(&master);
  CHECK(live.link->mtsProblem(synthBass).empty());
  wrong = false;
  CHECK(live.link->mtsProblem(synthLead, &wrong).find("may follow the default tuning") != std::string::npos);
  CHECK_FALSE(wrong);
  REQUIRE(live.link->pluginPool()->find(synthLead) != nullptr);
  CHECK(live.link->pluginPool()->find(synthLead)->mtsChannel() == 1);
  live.link->play(0);
  live.run(static_cast<uint32_t>(1.2 * kRate / kBlock));
  // The tables: 0 = the default (12-EDO), 1 = Lead's 31-EDO, multi-channel on channel index 1.
  CHECK(fake.wait([](const FakeMtsState& s) {
    return s.multi[1] == 1 && s.multiPushes[1] > 0 && std::fabs(cents(s.multiTable[1][70], edo(31, 10))) < 1e-9 &&
           std::fabs(cents(s.table[67], edo(12, 7))) < 1e-9;
  }));
  // The synth heard plain keys: Lead's on channel index 1 (60 + the degree), Bass's on 0; nothing else.
  std::vector<int32_t> leadKeys, bassKeys;
  for (const PqTestLogEntry& e : pqt::drainLog(path)) {
    if (e.kind == kPqLogBend || e.kind == kPqLogExpression) FAIL("MtsEsp pitch out sent a bend or an expression");
    if (e.kind != kPqLogNoteOn) continue;
    (e.channel == 1 ? leadKeys : bassKeys).push_back(e.key);
    CHECK((e.channel == 0 || e.channel == 1));
  }
  CHECK(leadKeys == std::vector<int32_t>{60, 70, 91, 56});
  CHECK(bassKeys == std::vector<int32_t>{67});
  CHECK(live.link->pluginPool()->find(synthLead)->offTableNotes() == 0);
  // The source becomes Lead: Lead's plugin moves to table 0, Bass's (12-EDO, not the source any more) to table 1.
  REQUIRE(store.dispatch(SetMtsEspSource{lead}).ok());
  CHECK(live.link->mtsChannelOf(synthLead) == 0);
  CHECK(live.link->mtsChannelOf(synthBass) == 1);
  live.run(2);
  CHECK(std::fabs(cents(live.table(0).hz[70], edo(31, 10))) < 1e-9);
  CHECK(std::fabs(cents(live.table(1).hz[67], edo(12, 7))) < 1e-9);
  master.disable();
  live.link->setMtsMaster(nullptr);
  CHECK(fake.state()->multi[1] == 0);  // the thread left the multi-channel system
  // The setting is saved with the device.
  const auto text = serializeProject(*store.current());
  REQUIRE(text.ok());
  CHECK(text->find("\"pitchOut\"") != std::string::npos);
}
