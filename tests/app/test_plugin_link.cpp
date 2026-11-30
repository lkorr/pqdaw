// VP.4 (docs/plans/VP.md "VP.4"; ARCHITECTURE "Plugin hosting"): plugin devices through the playback link with the
// test plugins (tests/plugins/test_plugins): pq_test_fx in a chain and in a rack, PDC against a parallel dry track,
// automation as param points, a crossfade and a topology swap with one call per block and the same instance, state
// saved and loaded, a CC mapping on a plugin param, a missing plugin as a pass-through, an instrument plugin's notes.
// Every render runs on the test builds' 2-thread chaos pool (pq/core/parallel_test.h).
#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/plugin_pool.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_ops.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/serialize.h"
#include "pq/engine/offline_render.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
using pq::plugins::PluginFormat;

namespace {

constexpr uint64_t kFrames = 24000;
constexpr uint32_t kBlock = 256;

PluginRef refOf(const std::string& path) {
  const plugins::PluginDescriptor d = pqt::describeOne(path);
  REQUIRE_MESSAGE(!d.uid.empty(), path);
  return app::pluginRefOf(d);
}

struct Doc {
  DocumentStore store;
  Doc() { store.setDeviceLibrary(&playback_fixture::unitsLibrary()); }
  TrackId midi(const char* name, int32_t degree = 0) {
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, name);
    test_blocks::dispatchEdit(store, e);
    const TrackId t = e->tracks.at(0);
    IdSource& ids = store.ids();
    std::vector<Note> n{playback_fixture::note(ids, 0, kPpq, degree, 0, 100.0f)};
    REQUIRE(store.dispatch(AddClip{t, playback_fixture::clip(ids, 0, 2 * kPpq, std::move(n), name)}).ok());
    return t;
  }
  DeviceId plugin(TrackId t, const PluginRef& r, bool instrument = false, uint32_t index = kAppend) {
    auto e = ops::addPluginDevice(*store.current(), store.ids(), t, r, instrument, index);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    test_blocks::dispatchEdit(store, e);
    return e->devices.at(0);
  }
  void param(DeviceId d, uint32_t id, double v) {
    REQUIRE(store.dispatch(SetDeviceParam{d, pluginParamName(id), v}).ok());
  }
};

std::vector<std::vector<float>> render(const Snapshot& s, const std::string& dir = "", uint32_t* latency = nullptr) {
  auto link = app::makeOfflineLink(s, 48000.0, dir, 0, false);
  REQUIRE_MESSAGE(link.ok(), (link.ok() ? std::string() : link.error().message));
  REQUIRE((*link)->settleOffline(0, app::kSettleMinSeconds, app::kSettleMaxSeconds).ok());
  engine::BufferSink sink;
  REQUIRE((*link)->renderOffline(0, kFrames, sink).ok());
  if (latency != nullptr) *latency = (*link)->outputLatency();
  return std::move(sink.channels);
}

float peak(const std::vector<std::vector<float>>& a) {
  float p = 0.0f;
  for (const auto& c : a)
    for (float v : c) p = std::max(p, std::fabs(v));
  return p;
}

// max |a − k·b|
float diff(const std::vector<std::vector<float>>& a, const std::vector<std::vector<float>>& b, float k = 1.0f) {
  REQUIRE(a.size() == b.size());
  float d = 0.0f;
  for (size_t c = 0; c < a.size(); ++c) {
    REQUIRE(a[c].size() == b[c].size());
    for (size_t i = 0; i < a[c].size(); ++i) d = std::max(d, std::fabs(a[c][i] - k * b[c][i]));
  }
  return d;
}

const char* fmt(PluginFormat f) { return f == PluginFormat::Vst3 ? "vst3" : "clap"; }

// Keeps a plugin's binary loaded between links (its log and counters live in it; an offline link's instance unloads
// it when the link goes).
struct KeepLoaded {
  HMODULE m;
  explicit KeepLoaded(const std::string& path) : m(LoadLibraryW(pqt::binaryPath(path).wstring().c_str())) { REQUIRE(m != nullptr); }
  ~KeepLoaded() { FreeLibrary(m); }
};

uint64_t fxProcessCount(PluginFormat f) {
  auto fn = pqt::pluginFn<PqTestCounterFn>(pqt::fxPath(f), "pq_test_fx_process_count");
  REQUIRE(fn != nullptr);
  return fn();
}

}  // namespace

TEST_CASE("VP.4 plugins: pq_test_fx in a chain and in a rack (unity, a gain param, both formats)") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc dry;
    const TrackId t0 = dry.midi("Synth");
    (void)t0;
    const auto ref = render(dry.store.current());
    REQUIRE(peak(ref) > 0.01f);

    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    CHECK(playback_fixture::onPath(*d.store.current(), fx));
    CHECK(diff(render(d.store.current()), ref) < 1e-6f);  // gain 0.5 = unity
    d.param(fx, 1, 0.25);                                  // ×0.5
    CHECK(diff(render(d.store.current()), ref, 0.5f) < 1e-6f);

    // In a rack: one chain (its mixer at unity) holding the plugin.
    Doc r;
    const TrackId rt = r.midi("Synth");
    auto rack = ops::addRack(*r.store.current(), r.store.ids(), rt, false);
    REQUIRE(rack.ok());
    test_blocks::dispatchEdit(r.store, rack);
    const DeviceId chain = rack->devices.at(0);
    const DeviceId rfx = r.plugin(rt, refOf(pqt::fxPath(f)), false, ops::kOffPath);
    auto mv = ops::moveIntoChain(*r.store.current(), r.store.ids(), rfx, kAppend, chain);
    REQUIRE_MESSAGE(mv.ok(), (mv.ok() ? std::string() : mv.error().message));
    test_blocks::dispatchEdit(r.store, mv);
    r.param(rfx, 1, 0.25);
    CHECK(diff(render(r.store.current()), ref, 0.5f) < 1e-5f);
  }
}

TEST_CASE("VP.4 plugins: a 64-frame latency is compensated against a parallel dry track, sample exact") {
  // Kick: the note → pq_test_fx (VST3, latency 64, unity); Bass: the same note, negated. Compensated, Bass plays 64
  // frames late and the master is silent; the total latency is 64.
  Doc d;
  const TrackId kick = d.midi("Kick");
  const TrackId bass = d.midi("Bass");
  const DeviceId fx = d.plugin(kick, refOf(pqt::fxPath(PluginFormat::Vst3)));
  d.param(fx, 2, 64.0 / 4096.0);
  (void)test_blocks::appendAfter(d.store, bass, "atom:neg");
  uint32_t latency = 0;
  const auto out = render(d.store.current(), "", &latency);
  CHECK(latency == 64);
  CHECK(peak(out) < 1e-6f);
  // Without the negation the master is twice Kick: the plugin really delays (PDC is not a no-op).
  Doc solo;
  const TrackId k2 = solo.midi("Kick");
  const DeviceId fx2 = solo.plugin(k2, refOf(pqt::fxPath(PluginFormat::Vst3)));
  solo.param(fx2, 2, 64.0 / 4096.0);
  const auto delayed = render(solo.store.current());
  Doc plain;
  (void)plain.midi("Kick");
  const auto undelayed = render(plain.store.current());
  bool shifted = true;
  for (size_t i = 64; i < kFrames && shifted; ++i) shifted = std::fabs(delayed[0][i] - undelayed[0][i - 64]) < 1e-6f;
  CHECK(shifted);
}

TEST_CASE("VP.4 plugins: automation reaches the plugin as param points at offset 0, one per changed block") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId syn = d.plugin(t, refOf(pqt::synthPath(f)), true);
    KeepLoaded keep(pqt::synthPath(f));
    auto l = std::make_shared<AutomationLane>();
    l->id = d.store.ids().lane();
    l->param = ParamRef::device(syn, pluginParamName(1));
    l->paramName = pluginParamName(1);
    Breakpoint a{0, 0.2f, 0.0f, d.store.ids().breakpoint()}, b{kPpq, 0.8f, 0.0f, d.store.ids().breakpoint()};
    l->points = {a, b};
    REQUIRE(d.store.dispatch(AddAutomationLane{t, l}).ok());
    pqt::drainLog(pqt::synthPath(f));
    const auto out = render(d.store.current());
    CHECK(peak(out) > 0.01f);  // the note sounds through the instrument plugin
    const auto log = pqt::drainLog(pqt::synthPath(f));
    uint32_t points = 0, notOffset0 = 0, ons = 0, onKey = 0;
    double last = -1.0;
    bool rising = true;
    for (const PqTestLogEntry& e : log) {
      if (e.kind == kPqLogNoteOn) {
        ++ons;
        onKey = static_cast<uint32_t>(e.key);
      }
      if (e.kind != kPqLogParam || e.paramId != 1) continue;
      ++points;
      notOffset0 += e.offset != 0 ? 1u : 0u;
      rising = rising && e.value >= last - 1e-6;
      last = e.value;
    }
    CHECK(points > 20);  // a beat at 120 BPM (24000 frames) ramps over ~47 blocks
    CHECK(notOffset0 == 0);
    CHECK(rising);
    CHECK(last == doctest::Approx(0.8).epsilon(0.02));
    CHECK(ons >= 1);
    CHECK(onKey == 60);  // C3 (261.6 Hz): the nearest 12-TET key
  }
}

TEST_CASE("VP.4 plugins: a crossfade and a topology swap keep the instance and process it once per block") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = 48000.0;
    c.blockFrames = kBlock;
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE(made.ok());
    app::ProjectLink& link = **made;
    [[maybe_unused]] const ListenerId sub = d.store.subscribe([&](const StoreEvent& e) { link.onDocumentChange(e); });
    std::vector<float> l(kBlock), r(kBlock);
    int64_t time = 0;
    auto run = [&](uint32_t blocks) {
      for (uint32_t k = 0; k < blocks; ++k) {
        float* ch[2] = {l.data(), r.data()};
        RtScope rt;
        DenormalGuard dg;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
        time += kBlock;
      }
    };
    link.play(0);
    run(20);
    plugins::HostedPlugin* h = link.pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    const uint64_t c0 = fxProcessCount(f);
    // A structural edit of the track while it sounds: its unit is recompiled and crossfades (the plugin's p1 becomes
    // exposed: a new param of its patch).
    d.param(fx, 1, 0.5);
    link.flush();
    run(30);
    CHECK(fxProcessCount(f) - c0 == 30);  // once per block through the fade
    CHECK(h->slot().reused() > 0);        // the fading image got the first call's output
    CHECK(link.pluginPool()->find(fx) == h);
    // A topology swap (a new track): the plugin's unit continues with the same instance.
    const uint64_t c1 = fxProcessCount(f);
    (void)d.midi("Other");
    link.flush();
    run(30);
    CHECK(link.pluginPool()->find(fx) == h);
    CHECK(fxProcessCount(f) - c1 == 30);
    CHECK(h->slot().contended() == 0);
    link.stop();
  }
}

TEST_CASE("VP.4 plugins: the plugin's state is saved in <project>/plugins/ and restored on load") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    pqt::TempDir dir(f == PluginFormat::Vst3 ? "vp4_state_vst3" : "vp4_state_clap");
    Doc dry;
    (void)dry.midi("Synth");
    const auto ref = render(dry.store.current());

    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.blockFrames = 512;
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE(made.ok());
    app::ProjectLink& link = **made;
    // As an edit in the plugin's own editor would: the instance's gain, not the document's.
    plugins::HostedPlugin* h = link.pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    REQUIRE(h->instance() != nullptr);
    h->instance()->setParam(1, 0.25);
    {  // the processor takes it at its next block (VP.3 setParam); a few blocks of the running link
      std::vector<float> l(512), r(512);
      for (int k = 0; k < 4; ++k) {
        float* ch[2] = {l.data(), r.data()};
        RtScope rt;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 512, int64_t(k) * 512});
      }
    }
    auto states = link.savePluginStates(dir.str());
    REQUIRE(states.ok());
    REQUIRE(states->size() == 1);
    const std::string key = states->front().second;
    CHECK(std::filesystem::exists(dir.path / "plugins" / (key + ".bin")));
    REQUIRE(saveProject(dir.str(), withPluginStates(*d.store.current(), *states)).ok());

    auto loaded = loadProject(dir.str());
    REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
    const Device* ld = findDevice(*loaded->project, fx).device;
    REQUIRE(ld != nullptr);
    REQUIRE(ld->plugin != nullptr);
    CHECK(ld->plugin->state == key);
    CHECK(diff(render(loaded->project, dir.str()), ref, 0.5f) < 1e-6f);  // the saved gain plays
    CHECK(diff(render(loaded->project, ""), ref) < 1e-6f);                // (no folder: the plugin's default)
  }
}

TEST_CASE("VP.4 plugins: a missing plugin loads as a pass-through and keeps its description") {
  Doc dry;
  (void)dry.midi("Synth");
  const auto ref = render(dry.store.current());
  Doc d;
  const TrackId t = d.midi("Synth");
  PluginRef r = refOf(pqt::fxPath(PluginFormat::Vst3));
  r.path = (std::filesystem::temp_directory_path() / "pq_no_such_plugin.vst3").string();
  const DeviceId fx = d.plugin(t, r);
  d.param(fx, 1, 0.25);  // would halve it, if it were there
  CHECK(diff(render(d.store.current()), ref) < 1e-6f);
  app::LinkConfig c;
  c.compileThread = false;
  c.jit = false;
  auto made = app::ProjectLink::create(c, d.store.current());
  REQUIRE(made.ok());
  const std::vector<DeviceId> missing = (*made)->pluginPool()->missing();
  REQUIRE(missing.size() == 1);
  CHECK(missing[0] == fx);
  // Round trip: the description is in the file.
  auto text = serializeProject(*d.store.current());
  REQUIRE(text.ok());
  auto back = parseProject(*text);
  REQUIRE(back.ok());
  const Device* bd = findDevice(*back->project, fx).device;
  REQUIRE(bd != nullptr);
  REQUIRE(bd->plugin != nullptr);
  CHECK(*bd->plugin == r);
}

TEST_CASE("VP.4 plugins: a CC mapping drives a plugin param (the instance gets the point)") {
  Doc d;
  const TrackId t = d.midi("Synth");
  const std::string path = pqt::synthPath(PluginFormat::Vst3);
  const DeviceId syn = d.plugin(t, refOf(path), true);
  ControlMapping m = controlMappingFor(syn, pluginParamName(1), "Ctl", 0, ControlSourceKind::Cc, 7);
  m.takeover = ControlTakeover::None;
  REQUIRE(d.store.dispatch(SetControlMapping{m}).ok());
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.blockFrames = kBlock;
  auto made = app::ProjectLink::create(c, d.store.current());
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  link.setLivePorts({"Ctl"}, {2.0f});
  link.flush();
  pqt::drainLog(path);
  std::vector<float> l(kBlock), r(kBlock);
  auto block = [&] {
    float* ch[2] = {l.data(), r.data()};
    RtScope rt;
    link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, 0, 0, 0});
  };
  for (int k = 0; k < 4; ++k) block();
  engine::RawMidi cc;
  cc.port = 0;
  cc.status = 0xB0;
  cc.d1 = 7;
  cc.d2 = 100;
  REQUIRE(link.livePorts()->push(0, cc));
  for (int k = 0; k < 4; ++k) block();
  bool saw = false;
  for (const PqTestLogEntry& e : pqt::drainLog(path))
    if (e.kind == kPqLogParam && e.paramId == 1 && std::fabs(e.value - 100.0 / 127.0) < 0.01) saw = e.offset == 0;
  CHECK(saw);
}

TEST_CASE("VP.4 plugins: the main-thread pump (editor edits as one undo step per gesture, a latency change recompiles)") {
  Doc d;
  const TrackId t = d.midi("Synth");
  const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  auto made = app::ProjectLink::create(c, d.store.current());
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  [[maybe_unused]] const ListenerId sub = d.store.subscribe([&](const StoreEvent& e) { link.onDocumentChange(e); });
  link.setRecordStore(&d.store);
  plugins::HostedPlugin* h = link.pluginPool()->find(fx);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);
  // An editor gesture: Begin, three values, End → the document's p1 follows, one undo step.
  plugins::HostRequests& rq = h->instance()->requests();
  const size_t undoBefore = d.store.history().cursor();
  REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::Begin, 1, 0.0}));
  for (double v : {0.6, 0.7, 0.8}) REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::Value, 1, v}));
  REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::End, 1, 0.0}));
  CHECK(link.pumpPlugins());
  const Device* dev = findDevice(*d.store.current(), fx).device;
  REQUIRE(dev != nullptr);
  REQUIRE(dev->param(pluginParamName(1)) != nullptr);
  CHECK(dev->param(pluginParamName(1))->value == doctest::Approx(0.8));
  CHECK(d.store.history().cursor() == undoBefore + 1);
  REQUIRE(d.store.undo());  // the whole gesture goes in one step
  CHECK(findDevice(*d.store.current(), fx).device->param(pluginParamName(1)) == nullptr);
  // A latency change reported by the plugin (VST3 kLatencyChanged): restarted, the lowering's latency follows.
  link.flush();
  CHECK(link.outputLatency() == 0);
  h->instance()->setParam(2, 128.0 / 4096.0);
  CHECK(link.pumpPlugins());
  link.flush();
  CHECK(link.pluginPool()->latencyOf(fx) == 128);
  CHECK(link.outputLatency() == 128);
  CHECK(link.pluginPool()->find(fx) == h);
}
