// VP.4 (docs/plans/VP.md "VP.4"; ARCHITECTURE "Plugin hosting"): plugin devices through the playback link with the
// test plugins (tests/plugins/test_plugins): pq_test_fx in a chain and in a rack, PDC against a parallel dry track,
// automation as param points, a crossfade and a topology swap with one call per block and the same instance, state
// saved and loaded, a CC mapping on a plugin param, a missing plugin as a pass-through, an instrument plugin's notes.
// VP.4b: exports and autosaves take the live state (Q330); Export Audio's instances live on the main thread (the test
// plugin's lifecycle log) in offline mode; plugins refused per voice; a sidechain cable into `sc`; an instrument
// plugin's notes delayed by PDC; a sample-rate change re-activates; idle by tail.
// SW.1: a removed plugin's slot lives as long as an image that calls it (a failed compile, a stopped device with a swap
// queued); VST3 / CLAP song position from the timeline (locate, loop).
// Every render runs on the test builds' 2-thread chaos pool (pq/core/parallel_test.h).
#include <doctest/doctest.h>

#include <fstream>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/engine/block_adapter.h"
#include "pq/app/autosave.h"
#include "pq/app/export_render.h"
#include "pq/app/export_service.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/sim_transport.h"
#include "pq/app/source_watch.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/audio_in.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/serialize.h"
#include "pq/engine/offline_render.h"
#include "pq/media/wav_file.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/views/view_context.h"

#include <windows.h>  // BR22.M: a hidden window for a test editor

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

std::vector<std::vector<float>> render(const Snapshot& s, const std::string& dir = "", uint32_t* latency = nullptr,
                                       app::OfflinePlugins plugins = {}) {
  auto link = app::makeOfflineLink(s, 48000.0, dir, 0, false, {}, std::move(plugins));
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

// VP.4b: pq_test_fx's lifecycle log (tests/plugins/pq_test_plugin_api.h), drained.
std::vector<PqTestFxLife> fxLife(PluginFormat f) {
  std::vector<PqTestFxLife> out;
  auto fn = pqt::pluginFn<PqTestFxLifeFn>(pqt::fxPath(f), "pq_test_fx_lifecycle");
  REQUIRE(fn != nullptr);
  PqTestFxLife buf[64];
  for (uint32_t n; (n = fn(buf, 64)) > 0;) out.insert(out.end(), buf, buf + n);
  return out;
}

// A link the test drives block by block (no device), stopped.
std::unique_ptr<app::ProjectLink> liveLink(const Snapshot& s, uint32_t block = 512) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.blockFrames = block;
  auto made = app::ProjectLink::create(c, s);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  return std::move(made.value());
}

// As an edit in the plugin's own editor would: the instance's param, not the document's; a few blocks of the link so
// the processor takes it (VP.3 setParam).
void tweak(app::ProjectLink& link, DeviceId d, uint32_t param, double v) {
  plugins::HostedPlugin* h = link.pluginPool()->find(d);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);
  h->instance()->setParam(param, v);
  const uint32_t n = link.engine().config().blockFrames;
  std::vector<float> l(n), r(n);
  for (int k = 0; k < 4; ++k) {
    float* ch[2] = {l.data(), r.data()};
    RtScope rt;
    link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, n, int64_t(k) * n});
  }
}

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

// A song from before: its plugin still lists the params that stand for a MIDI controller.
TEST_CASE("OPT I1 plugins: a song saved with a plugin's MIDI params opens, keeps them and sounds the same") {
  const PluginRef now = refOf(pqt::synthPath(PluginFormat::Vst3));
  REQUIRE(now.params.size() == 3);
  PluginRef before = now;
  for (uint32_t ch = 0; ch < 16; ++ch) before.params.push_back({.id = 100 + ch, .name = "Bend", .defaultValue = 0.5});
  Doc a, b;
  (void)a.plugin(a.midi("Synth"), now, true);
  const DeviceId syn = b.plugin(b.midi("Synth"), before, true);
  pqt::TempDir dir("opt_i1");
  REQUIRE(saveProject(dir.str(), *b.store.current()).ok());
  auto loaded = loadProject(dir.str());
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  const Device* d = findDevice(*loaded->project, syn).device;
  REQUIRE(d != nullptr);
  REQUIRE(d->plugin != nullptr);
  CHECK(d->plugin->params.size() == 3 + 16);
  const auto ref = render(a.store.current());
  CHECK(peak(ref) > 0.01f);
  CHECK(diff(render(loaded->project), ref) < 1e-6f);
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

TEST_CASE("TB.1 plugins: a pasted plugin plays as the original did at the copy, a duplicate as it does now, neither as last saved") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.blockFrames = 512;
    IdSource ids0;
    auto made = app::ProjectLink::create(c, makeDefaultProject(ids0));
    REQUIRE(made.ok());
    std::unique_ptr<app::ProjectLink> link = std::move(*made);
    auto ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    DocumentStore& st = ctx->store();
    auto t = ops::createTrack(*st.current(), st.ids(), TrackKind::Midi, {}, "Synth");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto e = ops::addPluginDevice(*st.current(), st.ids(), t->tracks.at(0), refOf(pqt::fxPath(f)), false, kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    link->flush();
    const DeviceId fx = e->devices.at(0);
    const auto instance = [&](DeviceId d) {
      plugins::HostedPlugin* h = link->pluginPool()->find(d);
      REQUIRE(h != nullptr);
      REQUIRE(h->instance() != nullptr);
      return h->instance();
    };
    const auto set = [&](double gain) {  // in the plugin alone, as its own editor would; its processor takes it at a block
      instance(fx)->setParam(1, gain);
      std::vector<float> l(512), r(512);
      for (int k = 0; k < 4; ++k) {
        float* ch[2] = {l.data(), r.data()};
        RtScope rt;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 512, int64_t(k) * 512});
      }
    };
    set(0.25);
    auto copied = ops::copyDevices(*st.current(), std::vector<DeviceId>{fx});
    REQUIRE(copied.ok());
    ctx->setBlockClipboard(std::move(*copied));
    set(0.75);
    const auto run = [&](const ops::EditResult& x) {
      REQUIRE_MESSAGE(x.ok(), (x.ok() ? std::string() : x.error().message));
      REQUIRE(x->devices.size() == 1);
      REQUIRE(st.dispatch(x->command).ok());
      link->flush();
      return x->devices.at(0);
    };
    const ops::EditResult pasted = ops::pasteDevices(*st.current(), st.ids(), t->tracks.at(0), ctx->deviceClipboard());
    REQUIRE(pasted.ok());
    ctx->seedPastedPlugins(*pasted, ctx->clipboards().blocks.plugins);
    CHECK(instance(run(pasted))->getParam(1) == doctest::Approx(0.25).epsilon(1e-6));
    const ops::EditResult twice = ops::duplicateDevices(*st.current(), st.ids(), std::vector<DeviceId>{fx});
    REQUIRE(twice.ok());
    ctx->seedPluginCopies(*twice);
    CHECK(instance(run(twice))->getParam(1) == doctest::Approx(0.75).epsilon(1e-6));
    link->detach();
    ctx.reset();
    link.reset();
  }
}

TEST_CASE("PB.7 plugins: a gesture in the plugin (VST3 / CLAP) is the last touched param; with Configure on it joins the strip") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    IdSource ids0;
    auto made = app::ProjectLink::create(c, makeDefaultProject(ids0));
    REQUIRE(made.ok());
    std::unique_ptr<app::ProjectLink> link = std::move(*made);
    auto ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    DocumentStore& st = ctx->store();
    auto t = ops::createTrack(*st.current(), st.ids(), TrackKind::Midi, {}, "Synth");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto e = ops::addPluginDevice(*st.current(), st.ids(), t->tracks.at(0), refOf(pqt::synthPath(f)), true, kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    const DeviceId fx = e->devices.at(0);
    link->flush();
    plugins::HostedPlugin* h = link->pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    REQUIRE(h->instance() != nullptr);
    plugins::HostRequests& rq = h->instance()->requests();
    auto gesture = [&](uint32_t param, double v) {
      REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::Begin, param, 0.0}));
      REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::Value, param, v}));
      REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::End, param, 0.0}));
      CHECK(link->pumpPlugins());
    };
    // Configure off: the param is the last touched one, its value is synced, nothing is configured.
    gesture(1, 0.7);
    REQUIRE(ctx->lastTouchedParam().has_value());
    CHECK(ctx->lastTouchedParam()->device == fx);
    CHECK(ctx->lastTouchedParam()->param == pluginParamName(1));
    const Device* d = findDevice(*st.current(), fx).device;
    REQUIRE(d != nullptr);
    CHECK(d->configured.empty());
    REQUIRE(d->param(pluginParamName(1)) != nullptr);
    CHECK(d->param(pluginParamName(1))->value == doctest::Approx(0.7));
    // Configure on: a gesture on another param configures it (its own undo step, the values another).
    ctx->setPluginConfiguring(fx, true);
    const size_t before = st.history().cursor();
    gesture(2, 0.0);  // (latency 0)
    CHECK(ctx->lastTouchedParam()->param == pluginParamName(2));
    d = findDevice(*st.current(), fx).device;
    CHECK(d->configured == std::vector<uint32_t>{2});
    CHECK(st.history().cursor() == before + 2);
    // A value without a gesture (a plugin that sends none) touches too.
    REQUIRE(rq.pushEdit({plugins::ParamEdit::Kind::Value, 1, 0.5}));
    CHECK(link->pumpPlugins());
    CHECK(ctx->lastTouchedParam()->param == pluginParamName(1));
    CHECK(findDevice(*st.current(), fx).device->configured == std::vector<uint32_t>{2, 1});
    link->detach();
    ctx.reset();
    link.reset();
  }
}

// ---- BR25: what a plugin says of its values while something is dragged in the song ---------------------------------------

namespace {

// A song with a plugin instrument, shown (a ViewContext) and with the link's plugins pumped by hand.
struct ShownPlugin {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  TrackId track;
  DeviceId fx;

  explicit ShownPlugin(PluginFormat f) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    IdSource ids0;
    auto made = app::ProjectLink::create(c, makeDefaultProject(ids0));
    REQUIRE(made.ok());
    link = std::move(*made);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    DocumentStore& st = ctx->store();
    auto t = ops::createTrack(*st.current(), st.ids(), TrackKind::Midi, {}, "Synth");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks.at(0);
    auto e = ops::addPluginDevice(*st.current(), st.ids(), track, refOf(pqt::synthPath(f)), true, kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    fx = e->devices.at(0);
    link->flush();
    REQUIRE(plugin().instance() != nullptr);
  }
  ~ShownPlugin() {
    link->detach();
    ctx.reset();
    link.reset();
  }
  DocumentStore& store() { return ctx->store(); }
  size_t steps() { return store().history().cursor(); }
  plugins::HostedPlugin& plugin() {
    plugins::HostedPlugin* h = link->pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    return *h;
  }
  void says(plugins::ParamEdit::Kind kind, uint32_t param, double v) { REQUIRE(plugin().instance()->requests().pushEdit({kind, param, v})); }
  void value(uint32_t param, double v) { says(plugins::ParamEdit::Kind::Value, param, v); }
  // The song's value of the plugin's param; -1: not set.
  double at(uint32_t param) {
    const Device* d = findDevice(*store().current(), fx).device;
    REQUIRE(d != nullptr);
    const DeviceValue* v = d->param(pluginParamName(param));
    return v != nullptr ? v->value : -1.0;
  }
  float volume() { return findTrackPtr(*store().current(), track)->mixer.volumeDb; }
};

}  // namespace

TEST_CASE("BR25 plugins: a preset that has finished loading during a drag is no part of it: Esc takes back the drag alone, Undo the preset first") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap})
    for (const bool esc : {false, true}) {
      CAPTURE(fmt(f));
      CAPTURE(esc);
      ShownPlugin r(f);
      const size_t before = r.steps();
      REQUIRE(r.store().beginGesture("Drag").ok());
      REQUIRE(r.store().dispatch(SetTrackVolume{r.track, -6.0f}).ok());
      for (const double v : {0.2, 0.7}) r.value(1, v);
      r.value(2, 0.0);
      (void)r.link->pumpPlugins();
      r.value(1, 0.8);
      (void)r.link->pumpPlugins();
      CHECK(r.at(1) == -1.0);
      REQUIRE(r.store().dispatch(SetTrackVolume{r.track, -12.0f}).ok());
      REQUIRE((esc ? r.store().cancelGesture() : r.store().commitGesture()).ok());
      r.ctx->applyWaitingEdits();
      CHECK(r.at(1) == doctest::Approx(0.8));
      CHECK(r.at(2) == doctest::Approx(0.0));
      CHECK(r.volume() == (esc ? 0.0f : -12.0f));
      CHECK(r.steps() == before + (esc ? 1 : 2));  // the preset: one step, as without a drag
      REQUIRE(r.store().undo());
      CHECK(r.at(1) == -1.0);
      CHECK(r.at(2) == -1.0);
      CHECK(r.volume() == (esc ? 0.0f : -12.0f));
      if (!esc) {
        REQUIRE(r.store().undo());
        CHECK(r.volume() == 0.0f);
      }
      CHECK(r.steps() == before);
    }
}

TEST_CASE("BR25 plugins: a plugin's value during a preview that replaces its last step is a step of its own, and the preview goes on replacing") {
  ShownPlugin r(PluginFormat::Vst3);
  DocumentStore& st = r.store();
  const size_t tracks = st.current()->tracks.size(), before = r.steps();
  REQUIRE(st.beginGesture("Preview").ok());
  const auto step = [&](const char* name) {
    auto e = ops::createTrack(*st.current(), st.ids(), TrackKind::Midi, {}, name);
    REQUIRE(e.ok());
    REQUIRE(st.dispatchReplacing(e->command).ok());
  };
  step("One");
  r.value(1, 0.7);
  (void)r.link->pumpPlugins();
  step("Two");
  CHECK(st.current()->tracks.size() == tracks + 1);
  REQUIRE(st.commitGesture().ok());
  r.ctx->applyWaitingEdits();
  CHECK(r.at(1) == doctest::Approx(0.7));
  CHECK(r.steps() == before + 2);
}

TEST_CASE("BR25 plugins: a plugin's answer about the param that is dragged belongs to the drag; one the drag has moved on from is old") {
  ShownPlugin r(PluginFormat::Vst3);
  DocumentStore& st = r.store();
  const std::string p1 = pluginParamName(1);
  const size_t before = r.steps();
  SUBCASE("the plugin rounds what it is given") {
    REQUIRE(st.beginGesture("Drag").ok());
    REQUIRE(st.dispatch(SetDeviceParam{r.fx, p1, 0.9}).ok());
    r.value(1, 0.875);
    (void)r.link->pumpPlugins();
    CHECK(r.at(1) == doctest::Approx(0.875));
    CHECK(r.ctx->waitingEdits() == 0);
    SUBCASE("kept") {
      REQUIRE(st.commitGesture().ok());
      CHECK(r.at(1) == doctest::Approx(0.875));
      CHECK(r.steps() == before + 1);
    }
    SUBCASE("taken back") {
      REQUIRE(st.cancelGesture().ok());
      r.ctx->applyWaitingEdits();
      CHECK(r.at(1) == -1.0);
      CHECK(r.steps() == before);
    }
  }
  SUBCASE("a value from before the drag moved the param") {
    REQUIRE(st.beginGesture("Drag").ok());
    r.value(1, 0.3);
    (void)r.link->pumpPlugins();
    REQUIRE(st.dispatch(SetDeviceParam{r.fx, p1, 0.9}).ok());
    SUBCASE("kept: the drag is newer") {
      REQUIRE(st.commitGesture().ok());
      r.ctx->applyWaitingEdits();
      CHECK(r.at(1) == doctest::Approx(0.9));
      CHECK(r.steps() == before + 1);
    }
    SUBCASE("taken back: the plugin's") {
      REQUIRE(st.cancelGesture().ok());
      r.ctx->applyWaitingEdits();
      CHECK(r.at(1) == doctest::Approx(0.3));
      CHECK(r.steps() == before + 1);
    }
  }
}

TEST_CASE("BR25 plugins: a param the plugin links to the one that is dragged moves with it: one step, Esc and Undo take back both") {
  using Kind = plugins::ParamEdit::Kind;
  for (const bool esc : {false, true}) {
    CAPTURE(esc);
    ShownPlugin r(PluginFormat::Vst3);
    DocumentStore& st = r.store();
    for (const uint32_t p : {1u, 2u}) REQUIRE(st.dispatch(SetDeviceParam{r.fx, pluginParamName(p), 0.25}).ok());
    const size_t before = r.steps();
    REQUIRE(st.beginGesture("Drag").ok());
    for (const double v : {0.5, 0.625, 0.75}) {
      REQUIRE(st.dispatch(SetDeviceParam{r.fx, pluginParamName(1), v}).ok());
      r.says(Kind::Begin, 2, 0.0);
      r.value(2, 1.0 - v);
      r.says(Kind::End, 2, 0.0);
      (void)r.link->pumpPlugins();
      CHECK(r.at(1) == doctest::Approx(v));
      CHECK(r.at(2) == doctest::Approx(1.0 - v));  // (0.25 at the last one: as before the drag)
      CHECK(r.ctx->waitingEdits() == 0);
    }
    r.value(2, 0.375);
    (void)r.link->pumpPlugins();
    REQUIRE((esc ? st.cancelGesture() : st.commitGesture()).ok());
    r.ctx->applyWaitingEdits();
    CHECK(r.at(1) == doctest::Approx(esc ? 0.25 : 0.75));
    CHECK(r.at(2) == doctest::Approx(esc ? 0.25 : 0.375));
    CHECK(r.steps() == before + (esc ? 0 : 1));
    if (esc) continue;
    REQUIRE(st.undo());
    CHECK(r.at(1) == doctest::Approx(0.25));
    CHECK(r.at(2) == doctest::Approx(0.25));
  }
}

TEST_CASE("BR25 plugins: however often a plugin turns its params while something else is dragged, each is one step after it") {
  using Kind = plugins::ParamEdit::Kind;
  ShownPlugin r(PluginFormat::Vst3);
  DocumentStore& st = r.store();
  const size_t before = r.steps();
  REQUIRE(st.beginGesture("Drag").ok());
  REQUIRE(st.dispatch(SetTrackVolume{r.track, -6.0f}).ok());
  for (int i = 1; i <= 50; ++i) {
    for (const uint32_t p : {1u, 2u}) {
      r.says(Kind::Begin, p, 0.0);
      r.value(p, 0.01 * i * p);
      r.says(Kind::End, p, 0.0);
    }
    (void)r.link->pumpPlugins();
  }
  REQUIRE(st.commitGesture().ok());
  r.ctx->applyWaitingEdits();
  CHECK(r.at(1) == doctest::Approx(0.5));
  CHECK(r.at(2) == doctest::Approx(1.0));
  CHECK(r.steps() == before + 3);
  REQUIRE(st.undo());
  CHECK(r.at(1) == doctest::Approx(0.5));
  CHECK(r.at(2) == -1.0);
}

TEST_CASE("BR25 plugins: values a plugin only announces as changed leave the param that is dragged to the drag, and Undo its way back") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap})
    for (const bool esc : {false, true}) {
      CAPTURE(fmt(f));
      CAPTURE(esc);
      ShownPlugin r(f);
      DocumentStore& st = r.store();
      for (const uint32_t p : {1u, 2u}) REQUIRE(st.dispatch(SetDeviceParam{r.fx, pluginParamName(p), 0.25}).ok());
      const size_t before = r.steps();
      REQUIRE(st.beginGesture("Drag").ok());
      REQUIRE(st.dispatch(SetDeviceParam{r.fx, pluginParamName(1), 0.75}).ok());
      REQUIRE(r.plugin().instance()->getParam(1) != doctest::Approx(0.75));  // (it has not heard it yet)
      const double own = r.plugin().instance()->getParam(2);
      REQUIRE(own != 0.25);  // (as after a preset of its own)
      r.plugin().instance()->requests().raise(plugins::request::kParamsChanged);
      (void)r.link->pumpPlugins();
      CHECK(r.at(1) == doctest::Approx(0.75));
      CHECK(r.at(2) == doctest::Approx(own));
      REQUIRE((esc ? st.cancelGesture() : st.commitGesture()).ok());
      if (!esc) REQUIRE(st.undo());
      CHECK(r.at(1) == doctest::Approx(0.25));
      CHECK(r.at(2) == doctest::Approx(own));  // the plugin's own state: no step (VP.13a)
      CHECK(r.steps() == before);
    }
}

TEST_CASE("BR25 plugins: two knobs turned in the plugin during a preview are two steps after it, and with Configure on join the strip then") {
  ShownPlugin r(PluginFormat::Vst3);
  DocumentStore& st = r.store();
  r.ctx->setPluginConfiguring(r.fx, true);
  const size_t before = r.steps();
  REQUIRE(st.beginGesture("Preview").ok());
  using Kind = plugins::ParamEdit::Kind;
  for (const uint32_t p : {1u, 2u}) {
    r.says(Kind::Begin, p, 0.0);
    for (const double v : {0.0, 0.01, 0.0}) r.says(Kind::Value, p, v);
    r.says(Kind::End, p, 0.0);
  }
  (void)r.link->pumpPlugins();
  CHECK(findDevice(*st.current(), r.fx).device->configured.empty());
  REQUIRE(st.cancelGesture().ok());  // (it changed nothing: that is an end too)
  r.ctx->applyWaitingEdits();
  CHECK(findDevice(*st.current(), r.fx).device->configured == std::vector<uint32_t>{1, 2});
  CHECK(r.at(1) == doctest::Approx(0.0));
  CHECK(r.at(2) == doctest::Approx(0.0));
  CHECK(r.steps() == before + 4);  // (each: joins the strip, its values)
  SUBCASE("another project is opened while one waits: it is not touched") {
    REQUIRE(st.beginGesture("Drag").ok());
    r.value(1, 0.6);
    (void)r.link->pumpPlugins();
    CHECK(r.ctx->waitingEdits() == 1);
    r.ctx->newProject();
    const Snapshot now = st.current();
    r.ctx->applyWaitingEdits();
    CHECK(st.current() == now);
  }
}

// ---- VP.4b ----------------------------------------------------------------------------------------------------------

TEST_CASE("VP.4b plugins: an offline render and an autosave take the live instance's state, not the last save (Q330)") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc dry;
    (void)dry.midi("Synth");
    const auto ref = render(dry.store.current());

    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    auto link = liveLink(d.store.current());
    tweak(*link, fx, 1, 0.25);  // x0.5 in the instance; the document still says nothing (the plugin's default)
    const app::PluginStates live = link->capturePluginStates();
    REQUIRE(live.size() == 1);
    CHECK(live[0].first == fx);
    CHECK(diff(render(d.store.current()), ref) < 1e-6f);  // from the document alone: unity
    app::OfflinePlugins op;
    op.states = std::make_shared<const app::PluginStates>(live);
    CHECK(diff(render(d.store.current(), "", nullptr, op), ref, 0.5f) < 1e-6f);  // the live state

    // The autosave: its tick captures the states (ViewContext::capturePluginStates, set by the link's attach) and
    // writes them into autosave/plugins/; the autosaved project names them and plays them from that folder.
    pqt::TempDir session(f == PluginFormat::Vst3 ? "vp4b_as_vst3" : "vp4b_as_clap");
    app::SimulatedTransport transport{[] { return 0.0; }};
    views::ViewContext ctx{transport};
    ctx.store().setDeviceLibrary(&playback_fixture::unitsLibrary());
    ctx.store().reset(d.store.current());
    ctx.setPluginStateCapture([&] { return link->capturePluginStates(); });
    const std::filesystem::path dir = session.path / "autosave";
    app::Autosaver saver{dir, session.path, false};
    (void)saver.tick(ctx, 0.0);
    REQUIRE(ctx.store().dispatch(RenameTrack{t, "Synth 2"}).ok());  // an edit: the document differs from the saved one
    (void)saver.tick(ctx, 0.0);
    (void)saver.tick(ctx, 100.0);
    REQUIRE(saver.pump());
    CHECK(saver.lastError().empty());
    const std::string key = app::stateKey(live[0].second);
    CHECK(std::filesystem::exists(dir / "plugins" / (key + ".bin")));
    auto loaded = loadProject(dir.string());
    REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
    const Device* ld = findDevice(*loaded->project, fx).device;
    REQUIRE(ld != nullptr);
    REQUIRE(ld->plugin != nullptr);
    CHECK(ld->plugin->state == key);
    CHECK(diff(render(loaded->project, dir.string()), ref, 0.5f) < 1e-6f);
    // A later tweak and write: only the new state is kept beside it.
    tweak(*link, fx, 1, 0.125);
    REQUIRE(ctx.store().dispatch(RenameTrack{t, "Synth 3"}).ok());
    (void)saver.tick(ctx, 100.0);
    (void)saver.tick(ctx, 200.0);
    REQUIRE(saver.pump());
    const std::string key2 = app::stateKey(link->capturePluginStates().at(0).second);
    CHECK(key2 != key);
    CHECK(std::filesystem::exists(dir / "plugins" / (key2 + ".bin")));
    CHECK_FALSE(std::filesystem::exists(dir / "plugins" / (key + ".bin")));
    // The recovery path: a pool without a project folder reads the state from its fallback (the autosave's).
    auto again = loadProject(dir.string());
    REQUIRE(again.ok());
    app::PluginPool pool(app::PluginPool::Config{});
    pool.setFallbackDir(dir.string());
    (void)pool.sync(*again->project);
    plugins::HostedPlugin* h = pool.find(fx);
    REQUIRE(h != nullptr);
    REQUIRE(h->instance() != nullptr);
    CHECK(h->instance()->getParam(1) == doctest::Approx(0.125));
  }
}

TEST_CASE("VP.4b plugins: Export Audio makes its plugin instances on the main thread, offline, with the live state") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    KeepLoaded keep(pqt::fxPath(f));
    Doc dry;
    (void)dry.midi("Synth");
    const auto ref = render(dry.store.current());

    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    (void)fxLife(f);
    auto link = liveLink(d.store.current());
    const uint32_t mainThread = GetCurrentThreadId();
    {  // the live instance: made here, realtime
      bool activated = false;
      for (const PqTestFxLife& e : fxLife(f))
        if (e.kind == kPqFxActivate) {
          activated = true;
          CHECK(e.offline == 0);
          CHECK(e.thread == mainThread);
        }
      CHECK(activated);
    }
    tweak(*link, fx, 1, 0.25);
    (void)fxLife(f);

    pqt::TempDir out(f == PluginFormat::Vst3 ? "vp4b_export_vst3" : "vp4b_export_clap");
    app::ExportService service([] { return 48000u; }, false);
    service.setPlugins([&] { return link->capturePluginStates(); }, &link->pluginMainThread());
    views::ExportJob job;
    job.snapshot = d.store.current();
    job.from = 0;
    job.to = 2 * kPpq;
    job.bits = views::ExportBitDepth::Float32;
    job.dither = views::ExportDither::None;
    job.folder = out.str();
    job.baseName = "mix";
    REQUIRE(service.start(job));
    // This thread is the main thread: it serves the export's plugin calls (as the app's kPluginPump does).
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (service.status().state == views::ExportStatus::State::Running && std::chrono::steady_clock::now() < until) {
      (void)link->pumpPlugins();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    (void)link->pumpPlugins();
    const views::ExportStatus st = service.status();
    REQUIRE_MESSAGE(st.state == views::ExportStatus::State::Done, st.message);
    REQUIRE(st.files.size() == 1);
    auto wav = media::readWav(out.path / "mix.wav");
    REQUIRE(wav.ok());
    REQUIRE(wav->numChannels() == 2);
    REQUIRE(wav->frames() >= kFrames);
    for (auto& c : wav->channels) c.resize(kFrames);
    CHECK(diff(wav->channels, ref, 0.5f) < 1e-6f);  // the live gain, not the document's (unity)

    // The export's instance: created, activated (offline, at the export's rate), deactivated and destroyed on this
    // thread; processed on the render's threads.
    uint32_t creates = 0, activates = 0, deactivates = 0, destroys = 0, processes = 0, offMain = 0;
    for (const PqTestFxLife& e : fxLife(f)) {
      if (e.kind == kPqFxFirstProcess) {
        ++processes;
        CHECK(e.thread != mainThread);
        continue;
      }
      creates += e.kind == kPqFxCreate ? 1u : 0u;
      deactivates += e.kind == kPqFxDeactivate ? 1u : 0u;
      destroys += e.kind == kPqFxDestroy ? 1u : 0u;
      if (e.kind == kPqFxActivate) {
        ++activates;
        CHECK(e.offline == 1);
        CHECK(e.sampleRate == 48000.0);
      }
      offMain += e.thread != mainThread ? 1u : 0u;
    }
    CHECK(creates == 1);
    CHECK(activates == 1);
    CHECK(deactivates == 1);
    CHECK(destroys == 1);
    CHECK(processes == 1);
    CHECK(offMain == 0);
  }
}

TEST_CASE("VP.4b plugins: a plugin inside an instrument group is refused (it would run per voice)") {
  Doc d;
  const TrackId t = d.midi("Synth");
  const DeviceId group = mainPath(*d.store.current(), *findTrackPtr(*d.store.current(), t)).blocks.at(0)->id;
  REQUIRE(isInstrumentGroup(*d.store.current(), group));
  const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
  const Snapshot before = d.store.current();
  auto refused = [&](const ops::EditResult& e) {
    if (!e.ok()) {
      MESSAGE(e.error().message);
      return e.error().message.find(kPluginPerVoiceRefusal) != std::string::npos;
    }
    const Status s = d.store.dispatch(e->command);
    if (s.ok()) return false;
    MESSAGE(s.error().message);
    return s.error().message.find(kPluginPerVoiceRefusal) != std::string::npos;
  };
  // Moved into the instrument group (the patch view's drop into a group).
  CHECK(refused(ops::setDeviceGroup(*d.store.current(), d.store.ids(), &playback_fixture::unitsLibrary(), fx, group)));
  CHECK(d.store.current() == before);
  // Grouped with the instrument (Ctrl+G: an Instrument Rack, i.e. a group fed notes).
  const DeviceId both[] = {group, fx};
  CHECK(refused(ops::groupDevices(*d.store.current(), d.store.ids(), both)));
  CHECK(d.store.current() == before);
  // After the group (on the path) it plays (the other VP.4 cases).
  CHECK(playback_fixture::onPath(*d.store.current(), fx));
}

TEST_CASE("VP.4b plugins: a cross-track cable into the plugin's sc feeds its sidechain, latency-compensated") {
  // DY.2's case with the plugin as the sidechained device: Kick -> latency(480) -> a cable into Bass's pq_test_fx `sc`;
  // Bass = -(its own note) through the fx (unity) + the sidechain. Compensated, Bass is silent: the master is Kick.
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc d;
    const TrackId kick = d.midi("Kick");
    const TrackId bass = d.midi("Bass");
    const DeviceId lat = test_blocks::appendAfter(d.store, kick, "atom:latency");
    test_blocks::dispatchEdit(d.store, ops::setDeviceSetting(*d.store.current(), lat, "frames", 480.0));
    (void)test_blocks::appendAfter(d.store, bass, "atom:neg");
    const DeviceId fx = d.plugin(bass, refOf(pqt::fxPath(f)));
    Snapshot kickOnly;
    {
      DocumentStore copy{d.store.current()};
      const TrackId del[] = {bass};
      test_blocks::dispatchEdit(copy, ops::deleteTracks(*copy.current(), del));
      kickOnly = copy.current();
    }
    uint32_t latency = 0;
    const auto ref = render(kickOnly, "", &latency);
    CHECK(latency == 480);
    REQUIRE(peak(ref) > 0.01f);
    // Without the cable Bass is -Kick, unaligned: the master is not Kick alone.
    CHECK(diff(render(d.store.current()), ref) > 0.01f);
    Wire w;
    w.from = lat;
    w.to = fx;
    w.param = "sc";
    auto e = ops::connect(*d.store.current(), d.store.ids(), w);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    test_blocks::dispatchEdit(d.store, e);
    const auto both = render(d.store.current(), "", &latency);
    CHECK(latency == 480);
    CHECK(diff(both, ref) < 1e-6f);
  }
}

TEST_CASE("VP.4b plugins: an instrument plugin's notes are delayed by PDC (sample exact)") {
  // Lead: pq_test_synth with a 64-frame latency; Pad: pq_test_synth (no latency) -> neg. Compensated, Pad's notes reach
  // its plugin 64 frames late (its unit's event delay) and the master is silent.
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc d;
    const TrackId lead = d.midi("Lead");
    const TrackId pad = d.midi("Pad");
    const DeviceId s1 = d.plugin(lead, refOf(pqt::synthPath(f)), true);
    d.param(s1, 2, 64.0 / 4096.0);
    (void)d.plugin(pad, refOf(pqt::synthPath(f)), true);
    (void)test_blocks::appendAfter(d.store, pad, "atom:neg");
    uint32_t latency = 0;
    const auto out = render(d.store.current(), "", &latency);
    CHECK(latency == 64);
    CHECK(peak(out) < 1e-6f);
    // (The lead alone sounds: the null is not two silences.)
    Doc solo;
    const TrackId l2 = solo.midi("Lead");
    const DeviceId s2 = solo.plugin(l2, refOf(pqt::synthPath(f)), true);
    solo.param(s2, 2, 64.0 / 4096.0);
    CHECK(peak(render(solo.store.current())) > 0.01f);
  }
}

TEST_CASE("VP.4b plugins: a sample-rate change re-activates the instance at the new rate") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    KeepLoaded keep(pqt::fxPath(f));
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    (void)fxLife(f);
    auto link = liveLink(d.store.current());
    plugins::HostedPlugin* h = link->pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    (void)fxLife(f);
    REQUIRE(link->setSampleRate(44100.0).ok());
    CHECK(link->pluginPool()->find(fx) == h);  // the same instance
    uint32_t deactivates = 0, activates = 0;
    double rate = 0.0;
    for (const PqTestFxLife& e : fxLife(f)) {
      deactivates += e.kind == kPqFxDeactivate ? 1u : 0u;
      if (e.kind == kPqFxActivate) {
        ++activates;
        rate = e.sampleRate;
      }
    }
    CHECK(deactivates == 1);
    CHECK(activates == 1);
    CHECK(rate == 44100.0);
  }
}

// BR22.M (audit app-io-2): this case pinned "tail 0: skipped at once", which cut or delayed the first echo of every delay
// that reports no tail. The reported tail is a lower bound now: 0 and 12000 frames both wait the 10 s floor.
TEST_CASE("VP.4b plugins: idle by tail - silent input stops the calls after 10 s, whatever shorter tail is reported") {
  // The note (a beat) and its release end well before 2 s; pq_test_fx (VST3) reports its Tail param (v x 48000 frames).
  auto idleBlocks = [](double tailParam, uint64_t* calls) {
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
    if (tailParam > 0.0) d.param(fx, 3, tailParam);
    auto link = app::makeOfflineLink(d.store.current(), 48000.0, "", 0, false);
    REQUIRE(link.ok());
    REQUIRE((*link)->settleOffline(0, app::kSettleMinSeconds, app::kSettleMaxSeconds).ok());
    plugins::HostedPlugin* h = (*link)->pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    const uint64_t i0 = h->idleBlocks(), c0 = h->slot().calls();
    engine::BufferSink sink;
    REQUIRE((*link)->renderOffline(0, 13 * 48000, sink).ok());
    *calls = h->slot().calls() - c0;
    return h->idleBlocks() - i0;
  };
  uint64_t calls0 = 0, callsT = 0;
  const uint64_t idle0 = idleBlocks(0.0, &calls0);
  const uint64_t idleT = idleBlocks(0.25, &callsT);  // 12000 frames
  MESSAGE("idle blocks: tail 0 -> " << idle0 << " of " << calls0 << ", tail 12000 -> " << idleT << " of " << callsT);
  CHECK(calls0 == callsT);  // the slot is called every block; the plugin itself is skipped while idle
  CHECK(idleT > 0);         // the tail ends: the plugin stops being called
  CHECK(idle0 == idleT);
  // Called for at least the floor after the note's beat, and not for ever.
  CHECK(calls0 - idle0 >= calls0 * 10 / 13);
}

// ---- VP.13a ---------------------------------------------------------------------------------------------------------

namespace {

// A live link over `d`'s document, following it, its plugin requests dispatched into `d`'s store.
struct Live {
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub = 0;
  DocumentStore* store = nullptr;
  explicit Live(Doc& d) : store(&d.store) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE(made.ok());
    link = std::move(*made);
    sub = d.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->setRecordStore(&d.store);
  }
  ~Live() { store->unsubscribe(sub); }
  void blocks(int n) {
    const uint32_t frames = link->engine().config().blockFrames;
    std::vector<float> l(frames), r(frames);
    for (int k = 0; k < n; ++k) {
      float* ch[2] = {l.data(), r.data()};
      RtScope rt;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, frames, int64_t(k) * frames});
    }
  }
};

}  // namespace

// Review M1: a plugin that announces its latency in every activation (as CLAP allows) is restarted once for a restart
// request and then left alone — before VP.13a every 50 ms pump restarted it again (a dropout each time).
TEST_CASE("VP.13a plugins: a latency announced in every activate does not restart the plugin at every pump") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    const std::string path = pqt::synthPath(f);
    KeepLoaded keep(path);
    auto setMode = pqt::pluginFn<PqTestSetModeFn>(path, "pq_test_plugin_set_mode");
    REQUIRE(setMode != nullptr);
    setMode(kPqModeLatencyEveryActivate);
    {
      Doc d;
      const TrackId t = d.midi("Synth");
      const DeviceId syn = d.plugin(t, refOf(path), true);
      Live live(d);
      plugins::HostedPlugin* h = live.link->pluginPool()->find(syn);
      REQUIRE(h != nullptr);
      REQUIRE(h->instance() != nullptr);
      (void)live.link->pumpPlugins();
      pqt::drainLog(path);
      h->instance()->requests().raise(plugins::request::kRestart);  // (as CLAP request_restart / VST3 kIoChanged)
      for (int i = 0; i < 6; ++i) (void)live.link->pumpPlugins();
      uint32_t activations = 0;
      for (const PqTestLogEntry& e : pqt::drainLog(path)) activations += e.kind == kPqLogActivate ? 1u : 0u;
      CHECK(activations == 1);
    }
    setMode(0);
  }
}

// Review M3: an output value the processor reports (pq_test_fx's Peak, VST3) reaches the edit controller through the
// pump, and a host-side value (the document's knob, a param point to the processor) does too.
TEST_CASE("VP.13a plugins: the VST3 controller hears output values and the host's values through the pump") {
  Doc d;
  const TrackId t = d.midi("Synth");
  const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
  d.param(fx, 1, 0.25);
  Live live(d);
  plugins::HostedPlugin* h = live.link->pluginPool()->find(fx);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);
  live.link->flush();
  live.link->play(0);  // the note: the fx sees signal
  live.blocks(40);
  (void)live.link->pumpPlugins();
  CHECK(h->instance()->getParam(4) > 0.0);  // Peak: only the host tells the controller
  d.param(fx, 1, 0.75);                     // a knob: a param point to the processor
  live.link->flush();
  live.blocks(4);
  (void)live.link->pumpPlugins();
  CHECK(h->instance()->getParam(1) == doctest::Approx(0.75));
}

// Review M4: values that change inside the plugin (its own preset browser) are read back into the document for the
// exposed params, without an undo step, and no undo brings the old value back.
TEST_CASE("VP.13a plugins: params changed in the plugin are written into the document outside the history") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    d.param(fx, 1, 0.25);
    REQUIRE(d.store.dispatch(RenameTrack{t, "Renamed"}).ok());  // a later step to undo
    Live live(d);
    plugins::HostedPlugin* h = live.link->pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    REQUIRE(h->instance() != nullptr);
    live.blocks(2);                   // (the document's 0.25 reaches the processor first)
    h->instance()->setParam(1, 0.9);  // as the plugin's own preset would set it
    live.blocks(2);
    const size_t entries = d.store.history().entries().size();
    h->instance()->requests().raise(plugins::request::kParamsChanged);  // VST3 kParamValuesChanged / CLAP rescan
    CHECK(live.link->pumpPlugins());
    const Device* dev = findDevice(*d.store.current(), fx).device;
    REQUIRE(dev != nullptr);
    REQUIRE(dev->param(pluginParamName(1)) != nullptr);
    CHECK(dev->param(pluginParamName(1))->value == doctest::Approx(0.9).epsilon(1e-6));
    CHECK(d.store.history().entries().size() == entries);  // no undo step
    REQUIRE(d.store.undo());                               // the rename
    dev = findDevice(*d.store.current(), fx).device;
    CHECK(dev->param(pluginParamName(1))->value == doctest::Approx(0.9).epsilon(1e-6));
  }
}

// Review M5: a CLAP request_process (or params.request_flush) while the plugin is idle calls it in the next block.
TEST_CASE("VP.13a plugins: request_process wakes an idle plugin at the next block") {
  Doc d;
  const TrackId t = d.midi("Synth");
  const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Clap)));
  Live live(d);
  plugins::HostedPlugin* h = live.link->pluginPool()->find(fx);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);
  // Stopped, silent in, tail 0: idle once it has been silent for 10 s (BR22.M: the reported tail is a lower bound; this
  // case took 20 blocks before).
  live.blocks(static_cast<int>(10.5 * 48000.0 / live.link->engine().config().blockFrames));
  const uint64_t idle = h->idleBlocks();
  REQUIRE(idle > 0);
  h->instance()->requests().raise(plugins::request::kProcess);
  (void)live.link->pumpPlugins();
  live.blocks(1);
  CHECK(h->idleBlocks() == idle);  // called in that block
}

// AU.2: a plugin's kStateDirty (VST3 setDirty, CLAP mark_dirty) reaches the pump's result (the link marks the project
// dirty: ViewContext::pluginStateChanged); before, nothing read it.
TEST_CASE("AU.2 plugins: a plugin's state-dirty request is reported by the pump") {
  Doc d;
  const TrackId t = d.midi("Synth");
  const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Clap)));
  Live live(d);
  plugins::HostedPlugin* h = live.link->pluginPool()->find(fx);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);
  CHECK_FALSE(live.link->pluginPool()->pump().stateDirty);
  h->instance()->requests().raise(plugins::request::kStateDirty);
  CHECK(live.link->pluginPool()->pump().stateDirty);
  CHECK_FALSE(live.link->pluginPool()->pump().stateDirty);  // taken
}

// AF.0: the freeze key names the state a plugin is rendered with. Before, it named the document's (the last load's), so
// the first open after a save rendered every frozen track with a plugin again, and a preset loaded into a frozen plugin
// was never heard.
TEST_CASE("AF.0 plugins: a frozen track's render is keyed by the plugin's live state: found after a save and a reopening") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    pqt::TempDir dir(f == PluginFormat::Vst3 ? "af0_vst3" : "af0_clap");
    Doc dry;
    (void)dry.midi("Synth");
    const auto ref = render(dry.store.current());
    auto open = [&](const Snapshot& s) {
      app::LinkConfig c;
      c.compileThread = false;
      c.sleepAfterMs = 0.0f;
      c.jit = false;
      c.freeze = true;
      c.projectDir = dir.str();
      auto made = app::ProjectLink::create(c, s);
      REQUIRE(made.ok());
      return std::move(*made);
    };
    auto sound = [&](app::ProjectLink& link) {  // the second pass (the first takes the swap's fade)
      engine::BufferSink first, sink;
      REQUIRE(link.renderOffline(0, kFrames, first).ok());
      REQUIRE(link.renderOffline(0, kFrames, sink).ok());
      return std::move(sink.channels);
    };
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(f)));
    std::vector<uint8_t> unity;
    {
      auto link = open(d.store.current());
      link->setRecordStore(&d.store);
      const ListenerId sub = d.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
      unity = link->capturePluginStates().at(0).second;
      tweak(*link, fx, 1, 0.25);  // x0.5 in the instance; the document does not know
      REQUIRE(d.store.dispatch(SetTrackFrozen{t, true}).ok());
      REQUIRE(link->waitForFreeze());
      REQUIRE_MESSAGE(link->freezeStatus(t).state == app::FreezeState::Ready, link->freezeStatus(t).error);
      CHECK(link->freezeService()->stats().started == 1);
      auto states = link->savePluginStates(dir.str());
      REQUIRE(states.ok());
      REQUIRE(saveProject(dir.str(), withPluginStates(*d.store.current(), *states)).ok());
      d.store.unsubscribe(sub);
    }
    auto loaded = loadProject(dir.str());
    REQUIRE(loaded.ok());
    auto link = open(loaded->project);
    REQUIRE(link->waitForFreeze());
    REQUIRE(link->frozenSlot(t) != app::ProjectLink::kNoSlot);
    CHECK(link->freezeService()->stats().cacheHits == 1);
    CHECK(link->freezeService()->stats().started == 0);
    // (Levels: a render starts on the beat, renderOffline's reference has the latency still in it. The nulls: FZ.2.)
    REQUIRE(peak(ref) > 0.01f);
    CHECK(peak(sound(*link)) == doctest::Approx(0.5f * peak(ref)).epsilon(1e-3));

    // A dirty notice without a change: planned again, the same render, never live meanwhile.
    plugins::HostedPlugin* h = link->pluginPool()->find(fx);
    REQUIRE(h != nullptr);
    REQUIRE(h->instance() != nullptr);
    const uint64_t started = link->freezeService()->stats().started, planned = link->freezeService()->stats().planned;
    h->instance()->requests().raise(plugins::request::kStateDirty);
    (void)link->pumpPlugins();
    CHECK(link->freezeStatus(t).state == app::FreezeState::Ready);
    REQUIRE(link->waitForFreeze());
    CHECK(link->freezeService()->stats().planned == planned + 1);
    CHECK(link->freezeService()->stats().started == started);

    // Another preset (its state loaded inside the plugin): rendered again.
    REQUIRE(h->loadState(unity).ok());
    h->instance()->requests().raise(plugins::request::kStateDirty);
    (void)link->pumpPlugins();
    REQUIRE(link->waitForFreeze());
    REQUIRE(link->frozenSlot(t) != app::ProjectLink::kNoSlot);
    CHECK(link->freezeService()->stats().started == started + 1);
    CHECK(peak(sound(*link)) == doctest::Approx(peak(ref)).epsilon(1e-3));
  }
}

// AU.2: Save As takes a missing plugin's state along (the blob it was loaded with), so reopening the new folder where the
// plugin is installed restores it; before, captureStates skipped it and the new folder had no .bin.
TEST_CASE("AU.2 plugins: a missing plugin's saved state is captured for Save As") {
  pqt::TempDir dir("au2_missing_state");
  const std::vector<uint8_t> blob{1, 2, 3, 4, 5};
  std::filesystem::create_directories(dir.path / "plugins");
  {
    std::ofstream f(dir.path / "plugins" / "00000000000000ab.bin", std::ios::binary);
    f.write(reinterpret_cast<const char*>(blob.data()), std::streamsize(blob.size()));
  }
  Doc d;
  const TrackId t = d.midi("Gone");
  PluginRef gone = refOf(pqt::fxPath(PluginFormat::Clap));
  gone.path = (dir.path / "not_here.clap").string();
  gone.uid = "dev.pqdaw.tests.not-here";
  gone.state = "00000000000000ab";
  const DeviceId lost = d.plugin(t, gone);
  app::PluginPool pool(app::PluginPool::Config{});
  pool.setProjectDir(dir.str());
  (void)pool.sync(*d.store.current());
  REQUIRE(pool.missing() == std::vector<DeviceId>{lost});
  const app::PluginStates states = pool.captureStates();
  REQUIRE(states.size() == 1);
  CHECK(states[0].first == lost);
  CHECK(states[0].second == blob);
}

// Audit 12-24 app-1: a save that could not write the states left the pool looking for them in that folder; the next Save As
// then took a missing plugin's for gone.
TEST_CASE("app-1 plugins: after a save that failed, a missing plugin's state still comes from the project's own folder") {
  pqt::TempDir dir("app1_states");
  const std::vector<uint8_t> blob{1, 2, 3, 4, 5};
  std::filesystem::create_directories(dir.path / "own" / "plugins");
  {
    std::ofstream f(dir.path / "own" / "plugins" / "00000000000000ab.bin", std::ios::binary);
    f.write(reinterpret_cast<const char*>(blob.data()), std::streamsize(blob.size()));
  }
  std::filesystem::create_directories(dir.path / "bad");
  { std::ofstream(dir.path / "bad" / "plugins") << "in the way"; }
  Doc d;
  const TrackId t = d.midi("Gone");
  PluginRef gone = refOf(pqt::fxPath(PluginFormat::Clap));
  gone.path = (dir.path / "not_here.clap").string();
  gone.uid = "dev.pqdaw.tests.not-here";
  gone.state = "00000000000000ab";
  const DeviceId lost = d.plugin(t, gone);
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.projectDir = (dir.path / "own").string();
  auto made = app::ProjectLink::create(c, d.store.current());
  REQUIRE(made.ok());
  REQUIRE((*made)->pluginPool()->missing() == std::vector<DeviceId>{lost});
  CHECK_FALSE((*made)->savePluginStates((dir.path / "bad").string()).ok());
  const auto states = (*made)->savePluginStates((dir.path / "good").string());
  REQUIRE(states.ok());
  REQUIRE(states->size() == 1);
  CHECK(std::filesystem::file_size(dir.path / "good" / "plugins" / (states->front().second + ".bin")) == blob.size());
  // The same through the project's own saves, where the states can be written and project.pqd cannot.
  REQUIRE(saveProject((dir.path / "own").string(), *d.store.current()).ok());
  views::ViewContext ctx(**made);
  (*made)->attach(ctx);
  REQUIRE(ctx.openProject((dir.path / "own").string()).ok());
  const std::filesystem::path blocked = dir.path / "blocked";
  std::filesystem::create_directories(blocked / std::string(kProjectFileName));
  { std::ofstream(blocked / std::string(kProjectFileName) / "x") << "x"; }
  REQUIRE_FALSE(ctx.saveProjectAs(blocked.string()).ok());
  std::filesystem::remove_all(blocked);
  REQUIRE(ctx.saveProjectAs((dir.path / "next").string()).ok());
  auto back = loadProject((dir.path / "next").string());
  REQUIRE(back.ok());
  const std::string key = findDevice(*back->project, lost).device->plugin->state;
  CHECK(std::filesystem::exists(dir.path / "next" / "plugins" / (key + ".bin")));
  (*made)->detach();
}

// AU.2: withPluginStates names the state of a plugin on the master (and on a return) too; before, it walked only the
// main tree, so such a plugin reloaded at its defaults. prunePluginStates keeps exactly the saved project's states.
TEST_CASE("AU.2 plugins: a master plugin's state is named in the saved project; a save prunes only unnamed states") {
  pqt::TempDir dir("au2_prune");
  Doc d;
  const TrackId master = d.store.current()->master->id;
  const DeviceId fx = d.plugin(master, refOf(pqt::fxPath(PluginFormat::Clap)));
  const app::PluginStates states{{fx, std::vector<uint8_t>{7, 7, 7}}};
  auto keys = app::writePluginStates(dir.str(), states);
  REQUIRE(keys.ok());
  REQUIRE(keys->size() == 1);
  const Project saved = withPluginStates(*d.store.current(), *keys);
  REQUIRE(findDevice(saved, fx).device->plugin->state == keys->front().second);
  {
    std::ofstream old(dir.path / "plugins" / "0123456789abcdef.bin", std::ios::binary);  // an earlier save's state
    old << "old";
  }
  app::prunePluginStates(dir.str(), saved);
  CHECK(std::filesystem::exists(dir.path / "plugins" / (keys->front().second + ".bin")));
  CHECK_FALSE(std::filesystem::exists(dir.path / "plugins" / "0123456789abcdef.bin"));
}

// Review M13: an offline render's pool is pumped between chunks: the CLAP synth's request_callback (from its note-on)
// reaches on_main_thread during the render (before VP.13a offline pools were never pumped).
TEST_CASE("VP.13a plugins: an offline render pumps its plugin pool (CLAP on_main_thread)") {
  const std::string path = pqt::synthPath(PluginFormat::Clap);
  KeepLoaded keep(path);
  Doc d;
  const TrackId t = d.midi("Synth");
  (void)d.plugin(t, refOf(path), true);
  pqt::drainLog(path);
  const auto out = render(d.store.current());
  CHECK(peak(out) > 0.01f);
  bool ran = false;
  for (const PqTestLogEntry& e : pqt::drainLog(path)) ran = ran || e.kind == kPqLogMainThread;
  CHECK(ran);
}

// ---- SW.1 (docs/reviews/SW-B.md SW-B-01, SW-B-02) ------------------------------------------------------------------

namespace {

double gPoolClock = 0.0;  // the plugin pools' clock in these tests (LinkConfig::pluginClock)
double poolClock() { return gPoolClock; }

// A link driven block by block from a large engine time (as after minutes of uptime), its pool on gPoolClock.
struct Driven {
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub = 0;
  DocumentStore* store = nullptr;
  int64_t time = int64_t(1) << 32;
  explicit Driven(Doc& d) : store(&d.store) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = 48000.0;
    c.blockFrames = kBlock;
    c.pluginClock = &poolClock;
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE(made.ok());
    link = std::move(*made);
    sub = d.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  ~Driven() { store->unsubscribe(sub); }
  void blocks(int n) {
    std::vector<float> l(kBlock), r(kBlock);
    for (int k = 0; k < n; ++k) {
      float* ch[2] = {l.data(), r.data()};
      RtScope rt;  // the audio thread's path, the old images' calls into retired slots included: no allocation
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
      time += kBlock;
    }
  }
  // Blocks and collects until the images the last compile replaced are freed (the program's reclaimer).
  void settle() {
    for (int k = 0; k < 8; ++k) {
      blocks(4);
      link->collect();
    }
  }
};

}  // namespace

// Review SW-B-01 (a): a compile after a plugin's removal fails, so the earlier compile's image keeps calling the
// removed plugin's slot. Before SW.1 the slot was freed 30 s after the removal (a clock), whatever still called it.
TEST_CASE("SW.1 plugins: a failed compile after a removal keeps the old image's slot alive past 30 s") {
  gPoolClock = 1000.0;
  Doc d;
  const TrackId t = d.midi("Synth");
  const PluginRef fxRef = refOf(pqt::fxPath(PluginFormat::Vst3));
  const DeviceId fx = d.plugin(t, fxRef);
  Driven run(d);
  app::PluginPool& pool = *run.link->pluginPool();
  run.link->play(0);
  run.blocks(10);
  plugins::HostedPlugin* h = pool.find(fx);
  REQUIRE(h != nullptr);
  engine::PluginSlot* slot = &h->slot();
  REQUIRE(slot->calls() > 0);

  run.link->failNextCompile();
  REQUIRE(d.store.dispatch(RemoveDevice{fx}).ok());
  run.link->flush();
  CHECK(run.link->lastError().find("failNextCompile") != std::string::npos);
  CHECK(pool.find(fx) == nullptr);  // shut down at once
  CHECK(pool.buried() == 1);

  gPoolClock += 31.0;
  (void)run.link->pumpPlugins();
  REQUIRE(pool.buried() == 1);  // the running image holds it (before SW.1: freed here)
  const uint64_t passed = slot->passed();
  run.blocks(10);  // under RtScope: the old image calls the retired slot (it passes through)
  CHECK(slot->passed() - passed == 10);
  run.settle();
  (void)run.link->pumpPlugins();
  CHECK(pool.buried() == 1);  // the failed compile published nothing: the old image still runs

  // A compile that succeeds replaces the image; a new plugin takes the freed index (its 10 s are over), so nothing
  // holds the retired slot any more: freed on the main thread's next turn.
  const uint64_t errors = run.link->stats().compileErrors;
  const DeviceId fx2 = d.plugin(t, fxRef);
  run.link->flush();
  CHECK(run.link->stats().compileErrors == errors);
  REQUIRE(pool.find(fx2) != nullptr);
  run.settle();
  (void)run.link->pumpPlugins();
  CHECK(pool.buried() == 0);
  run.link->stop();
}

// Review SW-B-01 (b): the device stops for more than 30 s with a swap queued (the removal's compile published, no block
// ran since); on resume the outgoing image's fade still calls the removed plugin's slot.
TEST_CASE("SW.1 plugins: a stopped device with a swap queued keeps the outgoing image's slot alive past 30 s") {
  gPoolClock = 1000.0;
  Doc d;
  const TrackId t = d.midi("Synth");
  const PluginRef fxRef = refOf(pqt::fxPath(PluginFormat::Clap));
  const DeviceId fx = d.plugin(t, fxRef);
  Driven run(d);
  app::PluginPool& pool = *run.link->pluginPool();
  run.link->play(0);
  run.blocks(10);
  plugins::HostedPlugin* h = pool.find(fx);
  REQUIRE(h != nullptr);
  engine::PluginSlot* slot = &h->slot();

  REQUIRE(d.store.dispatch(RemoveDevice{fx}).ok());
  run.link->flush();
  REQUIRE(run.link->lastError().empty());
  CHECK(pool.buried() == 1);
  gPoolClock += 31.0;  // the device is stopped: no block runs
  for (int k = 0; k < 3; ++k) {
    run.link->collect();
    (void)run.link->pumpPlugins();
  }
  REQUIRE(pool.buried() == 1);  // the queued swap's outgoing image holds it (before SW.1: freed here)
  const uint64_t before = slot->passed() + slot->repeated();
  run.blocks(1);  // resume: the swap's first block, the outgoing image fades and calls the slot
  CHECK(slot->passed() + slot->repeated() > before);
  run.settle();

  const DeviceId fx2 = d.plugin(t, fxRef);  // takes the freed index: the table lets go too
  run.link->flush();
  REQUIRE(pool.find(fx2) != nullptr);
  run.settle();
  (void)run.link->pumpPlugins();
  CHECK(pool.buried() == 0);
  run.link->stop();
}

namespace {

std::vector<PqTestTransport> drainTransport(const std::string& path) {
  std::vector<PqTestTransport> out;
  auto fn = pqt::pluginFn<PqTestTransportFn>(path, "pq_test_plugin_transport");
  REQUIRE(fn != nullptr);
  PqTestTransport buf[256];
  for (uint32_t n; (n = fn(buf, 256)) > 0;) out.insert(out.end(), buf, buf + n);
  return out;
}

}  // namespace

// AQ.21 (audit app-io-14): the bar's length in quarters was sent as the numerator over 4: 5/8, 7/8 and 9/8 reached a plugin as
// 3/4, 4/4 and 5/4, and its synced sequencer restarted at the wrong place.
TEST_CASE("AQ.21 plugins: VST3 and CLAP get the bar's time signature, 7/8 as 7/8, and the next one where it changes") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(std::string(fmt(f)));
    const std::string path = pqt::synthPath(f);
    KeepLoaded keep(path);
    Doc d;
    auto e = ops::createTrack(*d.store.current(), d.store.ids(), TrackKind::Midi, {}, "Synth");
    test_blocks::dispatchEdit(d.store, e);
    const TrackId t = e->tracks.at(0);
    std::vector<Note> n{playback_fixture::note(d.store.ids(), 0, 32 * kPpq, 0, 0, 100.0f)};
    REQUIRE(d.store.dispatch(AddClip{t, playback_fixture::clip(d.store.ids(), 0, 32 * kPpq, std::move(n), "c")}).ok());
    (void)d.plugin(t, refOf(path), true);
    const TimeSignature seven{7, 8}, three{3, 4};
    REQUIRE(d.store.dispatch(SetTimeSignatures{{{0, seven}, {1, three}}}).ok());
    Driven run(d);
    (void)drainTransport(path);
    run.link->play(0);
    run.blocks(4);
    const std::vector<PqTestTransport> a = drainTransport(path);
    REQUIRE_FALSE(a.empty());
    CHECK(a.back().sigNumerator == 7);
    CHECK(a.back().sigDenominator == 8);
    CHECK(a.back().barStartPpq == doctest::Approx(0.0));
    run.link->locate(ticksPerBar(seven));
    run.blocks(4);
    const std::vector<PqTestTransport> b = drainTransport(path);
    REQUIRE_FALSE(b.empty());
    CHECK(b.back().sigNumerator == 3);
    CHECK(b.back().sigDenominator == 4);
    CHECK(b.back().barStartPpq == doctest::Approx(3.5));
    run.link->stop();
  }
}

// Review SW-B-02: a hosted plugin's song position is the timeline's (0 at the song start, moved by a locate and a loop
// wrap), not the engine's running sample count; VST3 and CLAP get the same position, bar and loop.
TEST_CASE("SW.1 plugins: VST3 and CLAP get the song position: 0 at the start, reset by a locate and a loop wrap") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(std::string(fmt(f)));
    const std::string path = pqt::synthPath(f);
    KeepLoaded keep(path);
    Doc d;
    auto e = ops::createTrack(*d.store.current(), d.store.ids(), TrackKind::Midi, {}, "Synth");
    test_blocks::dispatchEdit(d.store, e);
    const TrackId t = e->tracks.at(0);
    std::vector<Note> n{playback_fixture::note(d.store.ids(), 0, 32 * kPpq, 0, 0, 100.0f)};  // sounds throughout
    REQUIRE(d.store.dispatch(AddClip{t, playback_fixture::clip(d.store.ids(), 0, 32 * kPpq, std::move(n), "c")}).ok());
    (void)d.plugin(t, refOf(path), true);
    Driven run(d);
    (void)drainTransport(path);

    run.link->play(0);
    run.blocks(8);
    std::vector<PqTestTransport> a = drainTransport(path);
    REQUIRE(a.size() >= 8);
    CHECK(a[0].samplePos == 0);
    CHECK(a[0].ppq == 0.0);
    CHECK((a[0].flags & kPqTrPlaying) != 0);
    CHECK((a[0].flags & kPqTrSamplePos) != 0);
    CHECK((a[0].flags & kPqTrLoop) == 0);
    const double framesPerBeat = double(kBlock) / (a[1].ppq - a[0].ppq);
    for (size_t i = 0; i < a.size(); ++i) {
      CAPTURE(i);
      CHECK(a[i].samplePos == int64_t(i) * kBlock);  // not the engine's 2^32 + …
      CHECK(std::fabs(double(a[i].samplePos) - a[i].ppq * framesPerBeat) < 1e-3);  // (CLAP beats: 2^-31 steps)
      if (f == PluginFormat::Vst3) CHECK(a[i].steadyPos - a[0].steadyPos == int64_t(i) * kBlock);  // continuous time
    }

    // A locate while playing: the next block starts at the new position.
    run.link->locate(4 * kPpq);
    run.blocks(4);
    std::vector<PqTestTransport> b = drainTransport(path);
    REQUIRE(!b.empty());
    const int64_t beat4 = std::llround(4.0 * framesPerBeat);
    CHECK(b[0].samplePos == beat4);
    CHECK(b[0].ppq == doctest::Approx(4.0));
    CHECK(b[0].barStartPpq == doctest::Approx(4.0));  // 4/4: bar 2 starts at beat 4
    CHECK((b[0].flags & kPqTrBar) != 0);

    // A loop [4, 6) beats: after the wrap the position is back near beat 4, and the loop is reported.
    views::TransportLoop loop;
    loop.start = 4 * kPpq;
    loop.end = 6 * kPpq;
    loop.enabled = true;
    run.link->setLoop(loop);
    run.blocks(int(std::ceil(3.0 * framesPerBeat / kBlock)));
    std::vector<PqTestTransport> c = drainTransport(path);
    REQUIRE(c.size() > 2);
    const int64_t beat6 = std::llround(6.0 * framesPerBeat);
    bool wrapped = false;
    for (size_t i = 1; i < c.size(); ++i) {
      CAPTURE(i);
      CHECK((c[i].flags & kPqTrLoop) != 0);
      CHECK(c[i].loopStartPpq == doctest::Approx(4.0));
      CHECK(c[i].loopEndPpq == doctest::Approx(6.0));
      if (f == PluginFormat::Clap) {
        CHECK(c[i].loopStartSample == beat4);
        CHECK(c[i].loopEndSample == beat6);
      }
      CHECK(c[i].samplePos >= beat4);
      CHECK(c[i].samplePos < beat6);
      if (c[i].samplePos < c[i - 1].samplePos) {
        wrapped = true;
        // CP.10: the engine ends a block where the loop does, so a call never plays across the wrap: the one after it starts
        // at the loop's start (before that it said how far past the end the block before had played).
        CHECK(c[i].samplePos == beat4);
        CHECK(c[i - 1].samplePos + engine::kEngineSubBlockFrames >= beat6);
      }
    }
    CHECK(wrapped);
    run.link->stop();
  }
}

// ---- PB.8: a project's plugins load after it opened --------------------------------------------------------------------

namespace {

double secondsNow() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// pq_test_synth (both formats) takes kPqSlowLoadMs to initialise an instance while this lives.
struct SlowLoad {
  KeepLoaded vst3{pqt::synthPath(PluginFormat::Vst3)}, clap{pqt::synthPath(PluginFormat::Clap)};
  SlowLoad() { set(kPqModeSlowLoad); }
  ~SlowLoad() { set(0); }
  static void set(uint32_t mode) {
    for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
      auto fn = pqt::pluginFn<PqTestSetModeFn>(pqt::synthPath(f), "pq_test_plugin_set_mode");
      REQUIRE(fn != nullptr);
      fn(mode);
    }
  }
};

// A project saved to a folder: `synths` MIDI tracks each with a pq_test_synth instrument (VST3 / CLAP in turn), the
// first followed by a pq_test_fx whose saved state is gain x0.5 (its document value is the default); `plain`: one more
// track with the default instrument and no plugin.
struct SavedProject {
  pqt::TempDir dir;
  Snapshot project;
  std::vector<DeviceId> synths;
  DeviceId fx;
  SavedProject(const char* tag, int nSynths, bool plain) : dir(tag) {
    Doc d;
    if (plain) (void)d.midi("Plain");
    for (int i = 0; i < nSynths; ++i) {
      const TrackId t = d.midi(("Synth " + std::to_string(i)).c_str(), i);
      synths.push_back(d.plugin(t, refOf(pqt::synthPath(i % 2 == 0 ? PluginFormat::Vst3 : PluginFormat::Clap)), true));
      if (i == 0) fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
    }
    auto link = liveLink(d.store.current());
    tweak(*link, fx, 1, 0.25);
    auto states = link->savePluginStates(dir.str());
    REQUIRE(states.ok());
    REQUIRE(saveProject(dir.str(), withPluginStates(*d.store.current(), *states)).ok());
    auto loaded = loadProject(dir.str());
    REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
    project = loaded->project;
  }
};

// The project opened as the app opens it: a store, and a link that defers its plugins (LinkConfig::deferPluginCreate).
struct Opened {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub = 0;
  Opened(const SavedProject& s, bool defer, bool thread = false) : Opened(s, s.project, defer, thread) {}
  Opened(const SavedProject& s, const Snapshot& project, bool defer, bool thread = false) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    store.reset(project);
    app::LinkConfig c;
    c.compileThread = thread;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.projectDir = s.dir.str();
    c.deferPluginCreate = defer;
    auto made = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(*made);
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->setRecordStore(&store);
  }
  ~Opened() { store.unsubscribe(sub); }
  app::PluginPool& pool() { return *link->pluginPool(); }
  // The app's loop while plugins load: a pump (kPluginPump), a frame (onFramePresented). The longest pump; `steps`:
  // how many pumps created a plugin.
  double loadAll(int* steps = nullptr) {
    double longest = 0.0;
    const double until = secondsNow() + 60.0;
    while (pool().pendingCount() != 0 && secondsNow() < until) {
      const size_t before = pool().pendingCount();
      const double t0 = secondsNow();
      (void)link->pumpPlugins();
      longest = std::max(longest, secondsNow() - t0);
      CHECK(before - pool().pendingCount() <= 1);  // one plugin per pump
      if (steps != nullptr && pool().pendingCount() != before) ++*steps;
      link->pluginFramePresented();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(pool().pendingCount() == 0);
    link->flush();
    return longest;
  }
  float blocks(int n) {
    const uint32_t frames = link->engine().config().blockFrames;
    std::vector<float> l(frames), r(frames);
    float p = 0.0f;
    for (int k = 0; k < n; ++k) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, frames, int64_t(k) * frames});
      }
      for (uint32_t i = 0; i < frames; ++i) p = std::max({p, std::fabs(l[i]), std::fabs(r[i])});
    }
    return p;
  }
};

}  // namespace

// The user: a project with many plugins froze the window until all had loaded. Opening returns with every plugin
// device pending behind its placeholder; the pumps after it create them one per presented frame, each from its saved
// state; then they sound.
TEST_CASE("PB.8 plugins: a project opens with its plugins pending; they load one per frame, restored, and sound") {
  constexpr int kSynths = 8;
  SavedProject s("pb8_open", kSynths, false);
  SlowLoad slow;
  // Before PB.8 (a link that does not defer): the open holds every load.
  double openSync = 0.0;
  {
    const double t0 = secondsNow();
    Opened o(s, false);
    openSync = secondsNow() - t0;
    CHECK(o.pool().pendingCount() == 0);
    for (DeviceId d : s.synths) CHECK(o.pool().find(d)->instance() != nullptr);
  }
  const double t0 = secondsNow();
  Opened o(s, true);
  const double open = secondsNow() - t0;
  // Inside the open: no plugin was created.
  CHECK(o.pool().pendingCount() == size_t(kSynths) + 1);
  for (DeviceId d : s.synths) {
    REQUIRE(o.pool().find(d) != nullptr);
    CHECK(o.pool().pending(d));
    CHECK(o.pool().find(d)->instance() == nullptr);
  }
  CHECK(o.pool().pending(s.fx));
  CHECK(o.pool().missing().empty());  // (loading is not "couldn't load")
  o.link->play(0);
  CHECK(o.blocks(20) == 0.0f);  // the placeholders: silent instruments, and the engine runs
  int steps = 0;
  const double longest = o.loadAll(&steps);
  const double ready = secondsNow() - t0;
  CHECK(steps == kSynths + 1);
  for (DeviceId d : s.synths) {
    CHECK_FALSE(o.pool().pending(d));
    CHECK(o.pool().find(d)->instance() != nullptr);
  }
  CHECK(o.pool().missing().empty());
  // The main thread was never away for more than about one plugin's load (here 0.12 s each; the open before: all).
  CHECK(longest < 0.5 * kSynths * (kPqSlowLoadMs / 1000.0));
  // Restored: the fx's saved gain, not its default.
  REQUIRE(o.pool().find(s.fx)->instance() != nullptr);
  CHECK(o.pool().find(s.fx)->instance()->getParam(1) == doctest::Approx(0.25));
  o.link->stop();
  o.link->play(0);
  CHECK(o.blocks(40) > 1e-3f);  // the plugins play
  o.link->stop();
  MESSAGE("PB.8 open of " << kSynths << " slow test plugins (+1 fx): open returns after " << open * 1e3 << " ms (before: "
                          << openSync * 1e3 << " ms), all ready after " << ready * 1e3 << " ms, longest pump "
                          << longest * 1e3 << " ms");
}

// The pool's turns, without clocks: after a deferred create the next one waits for a presented frame; a painted
// placeholder goes first; capturing the states (a save, an autosave, an export's start) forces no load and gives a
// pending device's saved blob.
TEST_CASE("PB.8 plugins: one deferred create per presented frame, painted first; states of pending devices without a load") {
  SavedProject s("pb8_turns", 4, false);
  app::PluginPool::Config cfg;
  cfg.deferCreate = true;
  cfg.turnSeconds = 1e9;  // only a frame gives the next turn
  app::PluginPool pool(cfg);
  pool.setProjectDir(s.dir.str());
  CHECK(pool.sync(*s.project, true));
  REQUIRE(pool.pendingCount() == 5);
  // The states while everything is pending: the fx's saved blob, nothing loaded.
  const app::PluginStates states = pool.captureStates();
  CHECK(pool.pendingCount() == 5);
  bool fxState = false;
  for (const auto& [id, blob] : states)
    if (id == s.fx) fxState = !blob.empty() && app::stateKey(blob) == findDevice(*s.project, s.fx).device->plugin->state;
  CHECK(fxState);
  auto pumpUntil = [&](size_t pending) {
    for (int i = 0; i < 2000 && pool.pendingCount() != pending; ++i) {
      (void)pool.pump(s.project.get());
      if (pool.pendingCount() != pending) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pool.pendingCount() == pending;
  };
  pool.placeholderShown(s.synths[3]);  // its plate was painted: first
  REQUIRE(pumpUntil(4));
  CHECK_FALSE(pool.pending(s.synths[3]));
  CHECK(pool.find(s.synths[3])->instance() != nullptr);
  // No frame: no further create, however many pumps (the others become due meanwhile: kDeferSeconds, their files read).
  for (int i = 0; i < 20; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    (void)pool.pump(s.project.get());
  }
  CHECK(pool.pendingCount() == 4);
  pool.framePresented();
  REQUIRE(pumpUntil(3));
  for (int i = 0; i < 5; ++i) (void)pool.pump(s.project.get());
  CHECK(pool.pendingCount() == 3);
  // A pending device removed (the document without it), then everything dropped (New / Open), then the pool's end with
  // devices still pending: nothing is created, nothing is left.
  Doc other;
  (void)other.midi("Only");
  CHECK(pool.sync(*other.store.current(), true));
  CHECK(pool.pendingCount() == 0);
  CHECK(pool.size() == 0);
  CHECK(pool.sync(*s.project, true));
  CHECK(pool.pendingCount() == 5);
  pool.reset();
  CHECK(pool.pendingCount() == 0);
  CHECK(pool.size() == 0);
  CHECK(pool.sync(*s.project, true));
  CHECK(pool.pendingCount() == 5);
}

// While plugins load: the rest of the project plays, a pending device is removed and brought back by an undo, another
// project is opened over it, and the link ends — with loads still due each time.
TEST_CASE("PB.8 plugins: remove, undo, another project and the link's end while plugins are still loading") {
  SavedProject s("pb8_safe", 4, true);
  SlowLoad slow;
  {
    Opened o(s, true);
    REQUIRE(o.pool().pendingCount() == 5);
    o.link->play(0);
    CHECK(o.blocks(20) > 1e-3f);  // the track without plugins plays while they load
    // One loads; the others are still pending.
    for (int i = 0; i < 2000 && o.pool().pendingCount() == 5; ++i) {
      (void)o.link->pumpPlugins();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(o.pool().pendingCount() == 4);
    // Remove a pending one; undo (an undo's device is created at once).
    std::vector<DeviceId> pendingOnes;
    for (DeviceId d : s.synths)
      if (o.pool().pending(d)) pendingOnes.push_back(d);
    REQUIRE_FALSE(pendingOnes.empty());
    const size_t before = o.pool().pendingCount();
    REQUIRE(o.store.dispatch(RemoveDevice{pendingOnes[0]}).ok());
    CHECK(o.pool().find(pendingOnes[0]) == nullptr);
    CHECK(o.pool().pendingCount() == before - 1);
    o.link->flush();
    (void)o.blocks(4);
    REQUIRE(o.store.undo());
    REQUIRE(o.pool().find(pendingOnes[0]) != nullptr);
    CHECK_FALSE(o.pool().pending(pendingOnes[0]));
    CHECK(o.pool().find(pendingOnes[0])->instance() != nullptr);
    CHECK(o.pool().pendingCount() == before - 1);
    o.link->flush();
    (void)o.blocks(4);
    // Another project over it (the app's Open / New: a Reset) with loads still due, then this one again.
    Doc other;
    (void)other.midi("Only");
    o.store.reset(other.store.current());
    CHECK(o.pool().size() == 0);
    CHECK(o.pool().pendingCount() == 0);
    o.link->flush();
    (void)o.blocks(8);
    (void)o.link->pumpPlugins();
    o.store.reset(s.project);
    CHECK(o.pool().pendingCount() == 5);
    o.link->flush();
    (void)o.blocks(4);
    (void)o.link->pumpPlugins();
    o.link->stop();
  }  // the link ends with plugins pending (quit while loading)
  {  // and loads fully afterwards
    Opened o(s, true);
    (void)o.loadAll();
    o.link->play(0);
    CHECK(o.blocks(40) > 1e-3f);
    o.link->stop();
  }
}

// A plugin that cannot load (its file is gone) ends as the missing plugin, the others load.
TEST_CASE("PB.8 plugins: a pending plugin that fails to load is the missing plugin; the others load") {
  pqt::TempDir dir("pb8_fail");
  Doc d;
  const TrackId t = d.midi("Gone");
  PluginRef gone = refOf(pqt::fxPath(PluginFormat::Clap));
  gone.path = (dir.path / "not_here.clap").string();
  gone.uid = "dev.pqdaw.tests.not-here";
  const DeviceId lost = d.plugin(t, gone);
  const DeviceId fine = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Clap)));
  app::PluginPool::Config cfg;
  cfg.deferCreate = true;
  cfg.turnSeconds = 0.0;
  app::PluginPool pool(cfg);
  CHECK(pool.sync(*d.store.current(), true));
  CHECK(pool.pendingCount() == 2);
  CHECK(pool.missing().empty());
  for (int i = 0; i < 2000 && pool.pendingCount() != 0; ++i) {
    (void)pool.pump(d.store.current().get());
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  REQUIRE(pool.pendingCount() == 0);
  CHECK(pool.missing() == std::vector<DeviceId>{lost});
  CHECK(pool.find(fine)->instance() != nullptr);
}

// An export started while the plugins still load does not render their placeholders: its own instances are made (on
// the main thread, at once) from the pending devices' saved states.
TEST_CASE("PB.8 plugins: an export started while plugins load renders them, with their saved states") {
  SavedProject s("pb8_export", 2, false);
  const auto ref = render(s.project, s.dir.str());  // what the saved project plays
  REQUIRE(peak(ref) > 1e-3f);
  SlowLoad slow;
  Opened o(s, true);
  REQUIRE(o.pool().pendingCount() == 3);
  pqt::TempDir out("pb8_export_out");
  app::ExportService service([] { return 48000u; }, false);
  service.setPlugins([&] { return o.link->capturePluginStates(); }, &o.link->pluginMainThread());
  views::ExportJob job;
  job.snapshot = o.store.current();
  job.from = 0;
  job.to = 2 * kPpq;
  job.bits = views::ExportBitDepth::Float32;
  job.dither = views::ExportDither::None;
  job.folder = out.str();
  job.baseName = "mix";
  REQUIRE(service.start(job));
  CHECK(o.pool().pendingCount() == 3);  // (starting it loaded nothing here)
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (service.status().state == views::ExportStatus::State::Running && std::chrono::steady_clock::now() < until) {
    (void)o.link->pumpPlugins();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  (void)o.link->pumpPlugins();
  const views::ExportStatus st = service.status();
  REQUIRE_MESSAGE(st.state == views::ExportStatus::State::Done, st.message);
  auto wav = media::readWav(out.path / "mix.wav");
  REQUIRE(wav.ok());
  REQUIRE(wav->numChannels() == 2);
  REQUIRE(wav->frames() >= kFrames);
  for (auto& c : wav->channels) c.resize(kFrames);
  CHECK(peak(wav->channels) > 1e-3f);
  CHECK(diff(wav->channels, ref) < 1e-5f);  // the synths, through the fx's saved gain
  (void)o.loadAll();
}

// ---- BR22.M (audit app-io-2, app-io-5): what a plugin still has to say ------------------------------------------------
// pq_test_fx's Echo: a copy of what it plays 500 ms later, reported in no tail (as many delay plugins do).

namespace {

float peakOf(const std::vector<float>& x, size_t from, size_t to) {
  float p = 0.0f;
  for (size_t i = from; i < std::min(to, x.size()); ++i) p = std::max(p, std::fabs(x[i]));
  return p;
}

// A live link with the app's own idle gate (250 ms).
struct Gated {
  std::unique_ptr<app::ProjectLink> link;
  uint32_t frames = 0;
  int64_t time = 0;
  explicit Gated(Doc& d) {
    app::LinkConfig c;
    c.compileThread = false;
    c.jit = false;
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE(made.ok());
    link = std::move(*made);
    link->setRecordStore(&d.store);
    link->flush();
    frames = link->engine().config().blockFrames;
  }
  std::vector<float> run(double seconds) {
    std::vector<float> out, l(frames), r(frames);
    for (int64_t k = 0; k < std::llround(seconds * 48000.0 / frames); ++k, time += frames) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, frames, time});
      }
      out.insert(out.end(), l.begin(), l.end());
    }
    return out;
  }
};

}  // namespace

// ---- BIGSET-1: which plugin is created when, and what is kept of one that is not -----------------------------------------

namespace {

template <class... C>
Snapshot edited(const Snapshot& s, const C&... commands) {
  DocumentStore st;
  st.setDeviceLibrary(&playback_fixture::unitsLibrary());
  st.reset(s);
  const bool ok = (st.dispatch(commands).ok() && ...);
  REQUIRE(ok);
  return st.current();
}

TrackId trackOf(const Snapshot& s, DeviceId d) {
  const DeviceLoc at = findDevice(*s, d);
  REQUIRE(at.track != nullptr);
  return at.track->id;
}

std::string savedKey(const Snapshot& s, DeviceId d) { return findDevice(*s, d).device->plugin->state; }

std::vector<uint8_t> bytesOf(const std::filesystem::path& file) {
  std::ifstream f(file, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::vector<uint8_t> stateIn(const app::PluginStates& all, DeviceId d) {
  for (const auto& [id, blob] : all)
    if (id == d) return blob;
  return {};
}

uint32_t created(PluginFormat f) {  // pq_test_fx instances made since the last call
  uint32_t n = 0;
  for (const PqTestFxLife& x : fxLife(f)) n += x.kind == kPqFxCreate ? 1u : 0u;
  return n;
}

// A pump and a presented frame in turn until nothing is pending: the devices in the order they were created.
std::vector<DeviceId> loadOrder(app::PluginPool& pool, const Snapshot& s) {
  std::vector<DeviceId> waiting, order;
  forEachDevice(*s, [&](const Device& d, const Track&) {
    if (pool.pending(d.id)) waiting.push_back(d.id);
  });
  for (int i = 0; i < 5000 && pool.pendingCount() != 0; ++i) {
    const size_t before = pool.pendingCount();
    (void)pool.pump(s.get());
    CHECK(before - pool.pendingCount() <= 1);
    std::erase_if(waiting, [&](DeviceId d) {
      if (pool.pending(d)) return false;
      order.push_back(d);
      return true;
    });
    pool.framePresented();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(pool.pendingCount() == 0);
  return order;
}

app::PluginPool::Config deferring() {
  app::PluginPool::Config c;
  c.deferCreate = true;
  c.turnSeconds = 1e9;  // only a frame gives the next turn
  return c;
}

}  // namespace

TEST_CASE("BIGSET-1 plugins: the tracks that are heard load first, muted and deactivated ones after them; a binary is read once") {
  SavedProject s("bigset_order", 4, false);  // synths 0 and 2 are one binary, 1 and 3 another, the fx (track 0) a third
  const Snapshot p = edited(s.project, SetTrackMute{trackOf(s.project, s.synths[0]), true},
                            SetTrackActive{trackOf(s.project, s.synths[1]), false});
  app::PluginPool pool(deferring());
  pool.setProjectDir(s.dir.str());
  CHECK(pool.sync(*p, true));
  REQUIRE(pool.pendingCount() == 5);  // (a muted or deactivated TRACK is not a plugin that is switched off)
  pool.placeholderShown(s.synths[0]);  // painted: first among the silent ones, not before what is heard
  const std::vector<DeviceId> order = loadOrder(pool, p);
  REQUIRE(order.size() == 5);
  CHECK(((order[0] == s.synths[2] && order[1] == s.synths[3]) || (order[0] == s.synths[3] && order[1] == s.synths[2])));
  CHECK(order[2] == s.synths[0]);
  CHECK(pool.binariesRead() == 3);
}

// The dangerous part: a plugin that has no instance keeps its settings through everything that writes, copies or removes it.
TEST_CASE("BIGSET-1 plugins: a switched-off plugin is not created; its state survives capture, save, prune, removal, undo and switch-on") {
  KeepLoaded keep(pqt::fxPath(PluginFormat::Vst3));
  SavedProject s("bigset_off", 1, false);
  const std::string key = savedKey(s.project, s.fx);
  REQUIRE_FALSE(key.empty());
  const std::filesystem::path file = s.dir.path / "plugins" / (key + ".bin");
  const std::vector<uint8_t> blob = bytesOf(file);
  REQUIRE_FALSE(blob.empty());
  const Snapshot off = edited(s.project, SetDeviceActive{s.fx, false});
  (void)created(PluginFormat::Vst3);
  for (const bool defer : {true, false}) {
    CAPTURE(defer);
    Opened o(s, off, defer);
    (void)o.loadAll();
    REQUIRE(o.pool().find(s.fx) != nullptr);
    CHECK(o.pool().find(s.fx)->instance() == nullptr);
    CHECK(o.pool().asleep(s.fx));
    CHECK_FALSE(o.pool().pending(s.fx));
    CHECK_FALSE(o.link->pluginLoading(s.fx));
    CHECK(o.pool().missing().empty());
    CHECK(o.pool().find(s.synths[0])->instance() != nullptr);
    CHECK(created(PluginFormat::Vst3) == 0);

    // Removed, the project saved without it (its file pruned), undone: the state is there although no file is.
    REQUIRE(o.store.dispatch(RemoveDevice{s.fx}).ok());
    app::prunePluginStates(s.dir.str(), *o.store.current());
    CHECK_FALSE(std::filesystem::exists(file));
    REQUIRE(o.store.undo());
    CHECK(o.pool().asleep(s.fx));
    CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);
    CHECK(created(PluginFormat::Vst3) == 0);

    // A save into another folder names and holds the same blob.
    pqt::TempDir out("bigset_off_out");
    const auto keys = o.link->savePluginStates(out.str());
    REQUIRE(keys.ok());
    CHECK(savedKey(std::make_shared<const Project>(withPluginStates(*off, *keys)), s.fx) == key);
    CHECK(bytesOf(out.path / "plugins" / (key + ".bin")) == blob);

    // Switched on: created from it. Off and on again: the same instance.
    REQUIRE(o.store.dispatch(SetDeviceActive{s.fx, true}).ok());
    CHECK_FALSE(o.pool().asleep(s.fx));
    CHECK(o.pool().pending(s.fx) == defer);
    CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);  // (still loading: the same)
    (void)o.loadAll();
    plugins::HostedPlugin* h = o.pool().find(s.fx);
    REQUIRE(h->instance() != nullptr);
    CHECK(h->instance()->getParam(1) == doctest::Approx(0.25));
    CHECK(created(PluginFormat::Vst3) == 1);
    REQUIRE(o.store.dispatch(SetDeviceActive{s.fx, false}).ok());
    CHECK(o.pool().find(s.fx) == h);
    CHECK_FALSE(o.pool().asleep(s.fx));
    REQUIRE(o.store.dispatch(SetDeviceActive{s.fx, true}).ok());
    CHECK(o.pool().find(s.fx) == h);
    CHECK(created(PluginFormat::Vst3) == 0);
    {  // (the next round's file)
      std::ofstream f(file, std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), std::streamsize(blob.size()));
    }
  }
}

TEST_CASE("BIGSET-1 plugins: a switched-off plugin's state through the project's own saves, a copy and an autosave") {
  SavedProject s("bigset_save", 1, false);
  const std::string key = savedKey(s.project, s.fx);
  const std::vector<uint8_t> blob = bytesOf(s.dir.path / "plugins" / (key + ".bin"));
  REQUIRE_FALSE(blob.empty());
  REQUIRE(saveProject(s.dir.str(), *edited(s.project, SetDeviceActive{s.fx, false})).ok());
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.deferPluginCreate = true;
  IdSource ids;
  auto made = app::ProjectLink::create(c, makeDefaultProject(ids));
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  views::ViewContext ctx(link);
  ctx.store().setDeviceLibrary(&playback_fixture::unitsLibrary());
  link.attach(ctx);
  REQUIRE(ctx.openProject(s.dir.str()).ok());
  REQUIRE(link.pluginPool()->asleep(s.fx));
  DocumentStore& st = ctx.store();

  // A duplicate: asleep too, from the original's state.
  const ops::EditResult twice = ops::duplicateDevices(*st.current(), st.ids(), std::vector<DeviceId>{s.fx});
  REQUIRE(twice.ok());
  ctx.seedPluginCopies(*twice);
  REQUIRE(st.dispatch(twice->command).ok());
  const DeviceId copy = twice->devices.at(0);
  CHECK(link.pluginPool()->asleep(copy));
  CHECK(ctx.pluginStateOf(copy) == blob);

  // The autosave writes it beside its project.
  pqt::TempDir session("bigset_autosave");
  const std::filesystem::path dir = session.path / "autosave";
  app::Autosaver saver{dir, session.path, false};
  (void)saver.tick(ctx, 0.0);
  (void)saver.tick(ctx, 100.0);
  REQUIRE(saver.pump());
  CHECK(saver.lastError().empty());
  auto kept = loadProject(dir.string());
  REQUIRE(kept.ok());
  for (const DeviceId d : {s.fx, copy}) CHECK(savedKey(kept->project, d) == key);
  CHECK(bytesOf(dir / "plugins" / (key + ".bin")) == blob);

  // Save (which prunes), Save As, and what a plain load of that makes of it.
  REQUIRE(ctx.saveProjectAs(s.dir.str()).ok());
  CHECK(bytesOf(s.dir.path / "plugins" / (key + ".bin")) == blob);
  pqt::TempDir next("bigset_save_next");
  REQUIRE(ctx.saveProjectAs(next.str()).ok());
  auto back = loadProject(next.str());
  REQUIRE(back.ok());
  for (const DeviceId d : {s.fx, copy}) CHECK(savedKey(back->project, d) == key);
  CHECK(bytesOf(next.path / "plugins" / (key + ".bin")) == blob);
  app::PluginPool pool(app::PluginPool::Config{});
  pool.setProjectDir(next.str());
  (void)pool.sync(*edited(back->project, SetDeviceActive{s.fx, true}));
  REQUIRE(pool.find(s.fx)->instance() != nullptr);
  CHECK(pool.find(s.fx)->instance()->getParam(1) == doctest::Approx(0.25));
  link.detach();
}

TEST_CASE("BIGSET-1 plugins: a plugin in a switched-off group sleeps; one that is needed is created though it is off, and first") {
  SavedProject s("bigset_need", 3, false);
  DocumentStore st;
  st.setDeviceLibrary(&playback_fixture::unitsLibrary());
  st.reset(s.project);
  auto g = ops::groupDevices(*st.current(), st.ids(), std::vector<DeviceId>{s.fx});
  test_blocks::dispatchEdit(st, g);
  const DeviceId group = findDevice(*st.current(), s.fx).device->group;
  REQUIRE(group.valid());
  REQUIRE(st.dispatch(SetDeviceActive{group, false}).ok());
  const Snapshot p = st.current();
  app::PluginPool pool(deferring());
  pool.setProjectDir(s.dir.str());
  (void)pool.sync(*p, true);
  CHECK(pool.asleep(s.fx));
  CHECK(pool.pendingCount() == 3);
  pool.need(s.fx, *p);
  CHECK(pool.pending(s.fx));
  (void)pool.sync(*p, true);  // (another edit meanwhile: still wanted)
  CHECK(pool.pending(s.fx));
  const std::vector<DeviceId> order = loadOrder(pool, p);
  REQUIRE(order.size() == 4);
  CHECK(order[0] == s.fx);
  CHECK(pool.find(s.fx)->instance()->getParam(1) == doctest::Approx(0.25));
}

TEST_CASE("BIGSET-1 plugins: a create is named first and waits for the frame that shows it") {
  SavedProject s("bigset_named", 2, false);
  app::PluginPool::Config cfg = deferring();
  cfg.announce = true;
  app::PluginPool pool(cfg);
  pool.setProjectDir(s.dir.str());
  (void)pool.sync(*s.project, true);
  REQUIRE(pool.pendingCount() == 3);
  const auto named = [&] {
    for (int i = 0; i < 2000; ++i) {
      const size_t before = pool.pendingCount();
      app::PluginPool::PumpResult r = pool.pump(s.project.get());
      if (!r.loading.empty()) return r.loading;
      CHECK(pool.pendingCount() == before);  // nothing is created without a name shown before
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::string();
  };
  const std::string first = named();
  CHECK(first.starts_with("Loading "));
  CHECK(first.ends_with(" (1 of 3)"));
  for (int i = 0; i < 20; ++i) CHECK_FALSE(pool.pump(s.project.get()).arrived);  // no frame: it waits
  CHECK(pool.pendingCount() == 3);
  pool.framePresented();
  app::PluginPool::PumpResult r = pool.pump(s.project.get());
  CHECK(r.arrived);
  CHECK(pool.pendingCount() == 2);
  if (r.loading.empty()) {  // (its files were still being read: named at a later turn)
    pool.framePresented();
    r.loading = named();
  }
  CHECK(r.loading.ends_with(" (2 of 3)"));
  pool.setNoFrames(true);  // minimised: no frame comes, it goes on
  for (int i = 0; i < 2000 && pool.pendingCount() != 0; ++i) {
    (void)pool.pump(s.project.get());
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(pool.pendingCount() == 0);
}

// SS.8: a load holds the window as long as the plugin takes, so it waits for a pause of the user's hand.
TEST_CASE("SS.8 plugins: a load that takes long waits for a pause of the hand, and not for ever") {
  SavedProject s("ss8_hand", 4, false);
  const SlowLoad slow;
  for (const bool announce : {false, true}) {
    CAPTURE(announce);
    app::PluginPool::Config cfg = deferring();
    cfg.announce = announce;
    cfg.handSeconds = 1e9;
    app::PluginPool pool(cfg);
    pool.setProjectDir(s.dir.str());
    CHECK(pool.sync(*s.project, true));
    REQUIRE(pool.pendingCount() == 5);
    // Frames come all the time; the files are read long before the last of these.
    const auto turns = [&](int n, size_t until) {
      for (int i = 0; i < n && pool.pendingCount() != until; ++i) {
        (void)pool.pump(s.project.get());
        pool.framePresented();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return pool.pendingCount();
    };
    pool.setHandBusy(true);
    CHECK(turns(30, 0) == 5);
    pool.setHandBusy(false);
    REQUIRE(turns(2000, 4) == 4);  // the pause
    pool.setHandBusy(true);
    CHECK(turns(30, 0) == 4);
    pool.setNoFrames(true);  // minimised: nobody looks
    REQUIRE(turns(2000, 0) == 0);
  }
  // The hand never rests: each waits its time and comes.
  app::PluginPool::Config cfg = deferring();
  cfg.handSeconds = 0.05;
  app::PluginPool pool(cfg);
  pool.setProjectDir(s.dir.str());
  CHECK(pool.sync(*s.project, true));
  pool.setHandBusy(true);
  const auto t0 = std::chrono::steady_clock::now();
  while (pool.pendingCount() != 0 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(20)) {
    (void)pool.pump(s.project.get());
    pool.framePresented();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(pool.pendingCount() == 0);
}

TEST_CASE("SS.8 plugins: one that loads quickly, or alone, does not wait for the hand") {
  SavedProject s("ss8_quick", 4, false);
  app::PluginPool::Config cfg = deferring();
  cfg.handSeconds = 1e9;
  cfg.shortLoad = 1e9;  // whatever it took is quick: no clock decides
  app::PluginPool pool(cfg);
  pool.setProjectDir(s.dir.str());
  CHECK(pool.sync(*s.project, true));
  const auto turns = [&](int n, size_t until) {
    for (int i = 0; i < n && pool.pendingCount() != until; ++i) {
      (void)pool.pump(s.project.get());
      pool.framePresented();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return pool.pendingCount();
  };
  pool.setHandBusy(true);
  CHECK(turns(30, 0) == 5);  // nothing is known of any of them
  pool.setHandBusy(false);
  // Synths 0 and 2 are one plugin, 1 and 3 another: once each of the three kinds was made, what is left is known to be quick.
  while (pool.pending(s.synths[0]) || pool.pending(s.synths[1]) || pool.pending(s.fx)) {
    const size_t next = pool.pendingCount() - 1;
    REQUIRE(turns(2000, next) == next);
  }
  REQUIRE(pool.pendingCount() != 0);
  pool.setHandBusy(true);
  CHECK(turns(2000, 0) == 0);
  // Alone: the plugin the user has just dropped, the hand still on the mouse.
  cfg.shortLoad = 0.0;
  const SlowLoad slow;
  Doc one;
  (void)one.plugin(one.midi("One"), refOf(pqt::synthPath(PluginFormat::Vst3)), true);
  app::PluginPool alone(cfg);
  CHECK(alone.sync(*one.store.current(), true));
  REQUIRE(alone.pendingCount() == 1);
  alone.setHandBusy(true);
  for (int i = 0; i < 2000 && alone.pendingCount() != 0; ++i) {
    (void)alone.pump(one.store.current().get());
    alone.framePresented();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(alone.pendingCount() == 0);
}

TEST_CASE("BIGSET-1 plugins: the status line names the plugin that loads, then says again what it said before") {
  SavedProject s("bigset_status", 2, false);
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.deferPluginCreate = true;
  c.announcePlugins = true;
  IdSource ids;
  auto made = app::ProjectLink::create(c, makeDefaultProject(ids));
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  views::ViewContext ctx(link);
  ctx.store().setDeviceLibrary(&playback_fixture::unitsLibrary());
  link.attach(ctx);
  REQUIRE(ctx.openProject(s.dir.str()).ok());
  ctx.setStatus("Before");
  size_t seen = 0;
  for (int i = 0; i < 5000 && link.pluginsLoading() != 0; ++i) {
    const size_t before = link.pluginsLoading();
    const std::string shown = ctx.status();
    (void)link.pumpPlugins();
    if (link.pluginsLoading() != before) {
      CHECK(shown.starts_with("Loading "));  // (what the last frame before the create showed)
      ++seen;
    }
    link.pluginFramePresented();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(seen == 3);
  CHECK(ctx.status() == "Before");
  link.detach();
}

TEST_CASE("BIGSET-1 plugins: the source watch hears once of each plugin that was made; one that is off, or gone before its turn, is not waited for") {
  struct Watch final : app::SourceWatch {
    std::vector<DeviceId> made;
    void onEdit(const StoreEvent&) override {}
    void onListen() override {}
    void onEngine() override {}
    void onPlugins(std::span<const DeviceId>) override {}
    void onTurn() override {}
    void onPluginMade(DeviceId d) override { made.push_back(d); }
  } watch;
  SavedProject s("bigset_ends", 3, false);
  Opened o(s, edited(s.project, SetDeviceActive{s.fx, false}), true);
  o.link->setSourceWatch(&watch);
  CHECK(o.link->pluginsLoading() == 3);
  CHECK_FALSE(o.link->pluginLoading(s.fx));
  REQUIRE(o.store.dispatch(SetDeviceActive{s.synths[0], false}).ok());  // before its turn
  REQUIRE(o.store.dispatch(RemoveDevice{s.synths[1]}).ok());
  CHECK(watch.made.empty());
  CHECK(o.link->pendingPlugins() == std::vector<DeviceId>{s.synths[2]});
  CHECK_FALSE(o.link->pluginLoading(s.synths[0]));
  CHECK_FALSE(o.link->pluginLoading(s.synths[1]));
  CHECK(o.pool().asleep(s.synths[0]));
  CHECK(o.link->pluginLoading(s.synths[2]));
  (void)o.loadAll();
  CHECK(watch.made == std::vector<DeviceId>{s.synths[2]});
  CHECK(o.link->pendingPlugins().empty());
  CHECK_FALSE(o.link->pluginLoading(s.synths[2]));
  o.link->setSourceWatch(nullptr);
}

TEST_CASE("BIGSET-1 plugins: a plugin switched on during playback leaves no gap on the other tracks") {
  // One track plays; the plugin is on another, silent one. What is heard is the first track alone, with and without the switch.
  const auto play = [&](bool switchOn) {
    Doc d;
    const TrackId heard = d.midi("Synth");  // (its note: the first half second)
    (void)d.plugin(heard, refOf(pqt::synthPath(PluginFormat::Clap)), true);
    auto silent = ops::createTrack(*d.store.current(), d.store.ids(), TrackKind::Audio, {}, "Silent");
    test_blocks::dispatchEdit(d.store, silent);
    const DeviceId fx = d.plugin(silent->tracks.at(0), refOf(pqt::fxPath(PluginFormat::Clap)));
    REQUIRE(d.store.dispatch(SetDeviceActive{fx, false}).ok());
    Gated g(d);
    const ListenerId sub = d.store.subscribe([&](const StoreEvent& e) { g.link->onDocumentChange(e); });
    app::PluginPool& pool = *g.link->pluginPool();
    CHECK(pool.asleep(fx));
    g.link->play(0);
    std::vector<float> out = g.run(0.1);
    if (switchOn) {
      REQUIRE(d.store.dispatch(SetDeviceActive{fx, true}).ok());
      for (int i = 0; i < 2000 && pool.pendingCount() != 0; ++i) {
        (void)g.link->pumpPlugins();
        g.link->pluginFramePresented();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      REQUIRE(pool.pendingCount() == 0);
      REQUIRE(pool.find(fx)->instance() != nullptr);
      g.link->flush();
    }
    const std::vector<float> rest = g.run(0.3);
    out.insert(out.end(), rest.begin(), rest.end());
    d.store.unsubscribe(sub);
    return out;
  };
  const std::vector<float> with = play(true), without = play(false);
  REQUIRE(with.size() == without.size());
  REQUIRE(peakOf(without, 4800, without.size()) > 0.01f);
  float worst = 0.0f;
  for (size_t i = 0; i < with.size(); ++i) worst = std::max(worst, std::fabs(with[i] - without[i]));
  CHECK(worst < 1e-4f);
}

TEST_CASE("BIGSET-1 plugins: while plugins arrive the project is compiled about once a second, and once at the end") {
  SavedProject s("bigset_compiles", 8, false);
  SlowLoad slow;
  Opened o(s, true, true);
  o.link->flush();
  const uint64_t before = o.link->stats().compiles;
  const double t0 = secondsNow();
  int steps = 0;
  (void)o.loadAll(&steps);  // (its flush is the last one's compile)
  const double seconds = secondsNow() - t0;
  const uint64_t compiles = o.link->stats().compiles - before;
  CHECK(steps == 9);
  CHECK(compiles >= 1);
  CHECK(double(compiles) <= 2.0 + seconds);  // (before: one for nearly every plugin)
  // (The device runs from the open on, as in the app: the images of both compiles are current before the note. Without a block
  // between them the note would start on the first one, whose slots were still empty.)
  CHECK(o.blocks(8) == 0.0f);
  o.link->play(0);
  CHECK(o.blocks(60) > 1e-3f);  // the last compile names every slot
  o.link->stop();
}

// ---- BIGSET-1: a saved state the plugin refuses ----------------------------------------------------------------------

namespace {

constexpr const char* kRefusedKey = "00000000000000ba";

void writeBytes(const std::filesystem::path& file, const std::vector<uint8_t>& b) {
  std::ofstream f(file, std::ios::binary);
  f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

bool holds(const std::vector<uint8_t>& all, const std::vector<uint8_t>& part) {
  return std::search(all.begin(), all.end(), part.begin(), part.end()) != all.end();
}

// `s` with the effect's state damaged where pq_test_fx looks first ("PQFX"): it refuses it and plays with its defaults.
std::pair<Snapshot, std::vector<uint8_t>> refusedFx(const SavedProject& s) {
  std::vector<uint8_t> blob = bytesOf(s.dir.path / "plugins" / (savedKey(s.project, s.fx) + ".bin"));
  const std::vector<uint8_t> magic{'P', 'Q', 'F', 'X'};
  const auto at = std::search(blob.begin(), blob.end(), magic.begin(), magic.end());
  REQUIRE(at != blob.end());
  *at = 'x';
  writeBytes(s.dir.path / "plugins" / (std::string(kRefusedKey) + ".bin"), blob);
  const std::vector<std::pair<DeviceId, std::string>> keys{{s.fx, kRefusedKey}};
  return {std::make_shared<const Project>(withPluginStates(*s.project, keys)), blob};
}

}  // namespace

TEST_CASE("BIGSET-1 refused state: it stays the plugin's state through capture, save, reload, removal and undo") {
  SavedProject s("bigset_refused", 1, false);
  const auto [project, blob] = refusedFx(s);
  pqt::TempDir out("bigset_refused_out");
  Snapshot saved;
  for (const bool defer : {true, false}) {
    CAPTURE(defer);
    Opened o(s, project, defer);
    (void)o.loadAll();
    plugins::HostedPlugin* h = o.pool().find(s.fx);
    REQUIRE(h->instance() != nullptr);
    CHECK(h->instance()->getParam(1) != doctest::Approx(0.25));  // its default plays
    CHECK(o.pool().keepsRefused());
    CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);
    // What the plugin raises by itself is no change of the user's: its notices, a param edit without an editor.
    h->instance()->requests().raise(plugins::request::kStateDirty | plugins::request::kParamsChanged);
    (void)h->instance()->requests().pushEdit({plugins::ParamEdit::Kind::Value, 1, 0.75});
    (void)o.link->pumpPlugins();
    CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);
    REQUIRE(o.store.dispatch(RemoveDevice{s.fx}).ok());
    REQUIRE(o.store.undo());
    (void)o.loadAll();
    CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);
    const auto keys = o.link->savePluginStates(out.str());
    REQUIRE(keys.ok());
    saved = std::make_shared<const Project>(withPluginStates(*project, *keys));
    CHECK(bytesOf(out.path / "plugins" / (savedKey(saved, s.fx) + ".bin")) == blob);
  }
  app::PluginPool pool(app::PluginPool::Config{});  // reloaded from there: refused again, kept again
  pool.setProjectDir(out.str());
  (void)pool.sync(*saved);
  CHECK(stateIn(pool.captureStates(), s.fx) == blob);
  CHECK(pool.takeRefused().size() == 1);
  CHECK(pool.takeRefused().empty());
}

TEST_CASE("BIGSET-1 refused state: after the user's edit of a param the new state is saved, the refused one behind it") {
  SavedProject s("bigset_refused_edit", 1, false);
  const auto [project, blob] = refusedFx(s);
  pqt::TempDir out("bigset_refused_edit_out");
  Snapshot saved;
  {
    Opened o(s, project, false);
    REQUIRE(o.pool().keepsRefused());
    tweak(*o.link, s.fx, 1, 0.5);
    CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);  // (not told as the user's)
    REQUIRE(o.store.dispatch(SetDeviceParam{s.fx, pluginParamName(1), 0.5}).ok());
    CHECK_FALSE(o.pool().keepsRefused());
    const std::vector<uint8_t> now = stateIn(o.link->capturePluginStates(), s.fx);
    CHECK(now != blob);
    CHECK(holds(now, blob));
    const auto keys = o.link->savePluginStates(out.str());
    REQUIRE(keys.ok());
    saved = std::make_shared<const Project>(withPluginStates(*s.project, *keys));  // (without the document's value)
    CHECK(bytesOf(out.path / "plugins" / (savedKey(saved, s.fx) + ".bin")) == now);
  }
  app::PluginPool pool(app::PluginPool::Config{});
  pool.setProjectDir(out.str());
  (void)pool.sync(*saved);
  REQUIRE(pool.find(s.fx)->instance() != nullptr);
  CHECK(pool.find(s.fx)->instance()->getParam(1) == doctest::Approx(0.5));  // accepted: the plugin never saw what is behind it
  CHECK(pool.takeRefused().empty());
  CHECK_FALSE(pool.keepsRefused());
  CHECK(holds(stateIn(pool.captureStates(), s.fx), blob));  // still there
}

TEST_CASE("BIGSET-1 refused state: a preset the plugin accepts counts; one it refuses changes nothing") {
  SavedProject s("bigset_refused_preset", 1, false);
  const std::vector<uint8_t> good = bytesOf(s.dir.path / "plugins" / (savedKey(s.project, s.fx) + ".bin"));
  const auto [project, blob] = refusedFx(s);
  Opened o(s, project, false);
  (void)o.link->pumpPlugins();  // (no longer just added)
  CHECK_FALSE(o.pool().loadState(s.fx, blob).ok());
  CHECK(stateIn(o.link->capturePluginStates(), s.fx) == blob);
  REQUIRE(o.pool().loadState(s.fx, good).ok());
  const std::vector<uint8_t> now = stateIn(o.link->capturePluginStates(), s.fx);
  CHECK(o.pool().find(s.fx)->instance()->getParam(1) == doctest::Approx(0.25));
  CHECK(now != blob);
  CHECK(holds(now, blob));
  CHECK_FALSE(o.pool().loadState(s.fx, blob).ok());  // into a plugin with settings of its own
  CHECK(stateIn(o.link->capturePluginStates(), s.fx) == now);
}

TEST_CASE("BIGSET-1 refused state: opening the editor is no change; a gesture in it, or a state that moved without notice, is") {
  for (const bool gesture : {true, false}) {
    CAPTURE(gesture);
    SavedProject s("bigset_refused_editor", 1, false);
    std::vector<uint8_t> blob = bytesOf(s.dir.path / "plugins" / (savedKey(s.project, s.synths[0]) + ".bin"));
    REQUIRE(blob.size() > 32);
    app::PluginPool pool(app::PluginPool::Config{});
    pool.setProjectDir(s.dir.str());
    // The synth's own state cut short inside a frame that is whole: VST3's two part sizes, no component bytes.
    const size_t head = 8 + plugins::stateIdentity(blob).size() + 4;
    REQUIRE(blob.size() > head);
    blob.resize(head);
    blob.insert(blob.end(), 8, uint8_t{0});
    writeBytes(s.dir.path / "plugins" / (std::string(kRefusedKey) + ".bin"), blob);
    const std::vector<std::pair<DeviceId, std::string>> keys{{s.synths[0], kRefusedKey}};
    const Project project = withPluginStates(*s.project, keys);
    (void)pool.sync(project);
    REQUIRE(pool.keepsRefused());
    plugins::PluginInstance* inst = pool.find(s.synths[0])->instance();
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 400, 300, nullptr, nullptr, nullptr, nullptr);
    REQUIRE(w != nullptr);
    REQUIRE(inst->openEditor(w).ok());
    inst->requests().raise(plugins::request::kStateDirty);  // (many do while they open)
    (void)pool.pump(&project);
    (void)pool.pump(&project);
    CHECK(stateIn(pool.captureStates(), s.synths[0]) == blob);
    if (gesture) {
      (void)inst->requests().pushEdit({plugins::ParamEdit::Kind::Begin, 1, 0.0});
      (void)inst->requests().pushEdit({plugins::ParamEdit::Kind::End, 1, 0.0});
      (void)pool.pump(&project);
      CHECK_FALSE(pool.keepsRefused());
    } else {
      // The state moves (a browser inside the plugin) and no notice comes.
      auto other = inst->saveState();
      REQUIRE(other.ok());
      other->at(other->size() - 12) ^= 1;  // its counter (the last 4 bytes: the size of the part a single component leaves out)
      REQUIRE(pool.find(s.synths[0])->loadState(*other).ok());
      CHECK(pool.keepsRefused());
    }
    inst->closeEditor();
    DestroyWindow(w);
    const std::vector<uint8_t> now = stateIn(pool.captureStates(), s.synths[0]);
    CHECK(now != blob);
    CHECK(holds(now, blob));
    CHECK_FALSE(pool.keepsRefused());
  }
}

TEST_CASE("BIGSET-1 refused state: the status line names the plugin once, the report lists it") {
  SavedProject s("bigset_refused_told", 1, false);
  const auto [project, blob] = refusedFx(s);
  REQUIRE(saveProject(s.dir.str(), *project).ok());
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.deferPluginCreate = true;
  c.announcePlugins = true;
  IdSource ids;
  auto made = app::ProjectLink::create(c, makeDefaultProject(ids));
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  views::ViewContext ctx(link);
  ctx.store().setDeviceLibrary(&playback_fixture::unitsLibrary());
  link.attach(ctx);
  REQUIRE(ctx.openProject(s.dir.str()).ok());
  for (int i = 0; i < 5000 && link.pluginsLoading() != 0; ++i) {
    (void)link.pumpPlugins();
    link.pluginFramePresented();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const std::string name = link.pluginPool()->find(s.fx)->descriptor().name;
  REQUIRE_FALSE(name.empty());
  CHECK(ctx.status().starts_with("1 plugin did not accept the saved settings"));
  CHECK(ctx.status().find(name) != std::string::npos);
  CHECK(link.describeRefusedPluginStates().find(name) != std::string::npos);
  ctx.setStatus("Later");
  (void)link.pumpPlugins();
  CHECK(ctx.status() == "Later");
  link.detach();
}

TEST_CASE("BR22.M plugins: an echo the plugin reports in no tail plays in a render, after a silent gap") {
  // A 1/8-beat note (62 ms) into the echo: 440 ms of exact silence between the note and its copy.
  auto make = [](double echo) {
    Doc d;
    auto e = ops::createTrack(*d.store.current(), d.store.ids(), TrackKind::Midi, {}, "Synth");
    test_blocks::dispatchEdit(d.store, e);
    const TrackId t = e->tracks.at(0);
    std::vector<Note> n{playback_fixture::note(d.store.ids(), 0, kPpq / 8, 0, 0, 100.0f)};
    REQUIRE(d.store.dispatch(AddClip{t, playback_fixture::clip(d.store.ids(), 0, 2 * kPpq, std::move(n), "c")}).ok());
    (void)d.plugin(t, refOf(pqt::synthPath(PluginFormat::Vst3)), true);
    const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
    d.param(fx, 5, echo);
    auto link = app::makeOfflineLink(d.store.current(), 48000.0, "", 0, false);
    REQUIRE(link.ok());
    REQUIRE((*link)->settleOffline(0, app::kSettleMinSeconds, app::kSettleMaxSeconds).ok());
    engine::BufferSink sink;
    REQUIRE((*link)->renderOffline(0, 48000, sink).ok());
    return std::move(sink.channels[0]);
  };
  const std::vector<float> dry = make(0.0), wet = make(1.0);
  REQUIRE(peakOf(dry, 0, 4000) > 0.01f);
  float worst = 0.0f;
  for (size_t i = 0; i < wet.size(); ++i)
    worst = std::max(worst, std::fabs(wet[i] - dry[i] - (i >= 24000 ? dry[i - 24000] : 0.0f)));
  CHECK(worst < 1e-3f);
}

TEST_CASE("BR22.M plugins: after Stop an echo still plays; then the engine sleeps") {
  Doc d;
  const TrackId t = d.midi("Synth");
  (void)d.plugin(t, refOf(pqt::synthPath(PluginFormat::Vst3)), true);
  const DeviceId fx = d.plugin(t, refOf(pqt::fxPath(PluginFormat::Vst3)));
  d.param(fx, 5, 1.0);
  Gated g(d);
  g.link->play(0);
  REQUIRE(peakOf(g.run(0.1), 0, 4800) > 0.01f);
  g.link->stop();
  const std::vector<float> after = g.run(1.0);
  CHECK(peakOf(after, 20000, 26000) > 0.01f);  // the 0.1 s played, 0.5 s later
  (void)g.run(5.0);
  CHECK_FALSE(g.link->engine().asleep());  // (it may have more to say)
  (void)g.run(7.0);
  CHECK(g.link->engine().asleep());
}

TEST_CASE("BR22.M plugins: request_process and an open editor keep a stopped engine running") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Doc d;
    const TrackId t = d.midi("Synth");
    const DeviceId syn = d.plugin(t, refOf(pqt::synthPath(f)), true);
    Gated g(d);
    plugins::HostedPlugin* h = g.link->pluginPool()->find(syn);
    REQUIRE(h != nullptr);
    REQUIRE(h->instance() != nullptr);
    (void)g.run(13.0);
    REQUIRE(g.link->engine().asleep());
    uint64_t calls = h->slot().calls();
    h->instance()->requests().raise(plugins::request::kProcess);
    (void)g.link->pumpPlugins();
    (void)g.run(0.1);
    CHECK(h->slot().calls() > calls);
    (void)g.run(13.0);
    REQUIRE(g.link->engine().asleep());
    // Its editor, on a window that is never shown.
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 400, 300, nullptr, nullptr, nullptr, nullptr);
    REQUIRE(w != nullptr);
    REQUIRE(h->instance()->openEditor(w).ok());
    (void)g.link->pumpPlugins();
    (void)g.run(13.0);
    CHECK_FALSE(g.link->engine().asleep());
    calls = h->slot().calls();
    const uint64_t idle = h->idleBlocks();
    (void)g.run(0.5);
    CHECK(h->slot().calls() > calls);
    CHECK(h->idleBlocks() == idle);  // called every block: a click on its keys sounds
    h->instance()->closeEditor();
    DestroyWindow(w);
    (void)g.link->pumpPlugins();
    (void)g.run(13.0);
    CHECK(g.link->engine().asleep());
  }
}

// BR22.M (audit, two Resampling tracks): each one's shadow of the master reads the other track, so both of them heard
// their cable: a loop, although nothing was monitored. With a plugin on the master nothing compiled any more.
TEST_CASE("BR22.M Resampling: two tracks record the master, unmonitored, with a plugin on it: the song plays") {
  Doc d;
  (void)d.midi("Synth");
  const TrackId master = d.store.current()->master->id;
  (void)d.plugin(master, refOf(pqt::fxPath(PluginFormat::Vst3)));
  const auto ref = render(d.store.current());
  REQUIRE(peak(ref) > 0.01f);
  for (const char* name : {"Take 1", "Take 2"}) {
    auto e = ops::createTrack(*d.store.current(), d.store.ids(), TrackKind::Audio, {}, name);
    test_blocks::dispatchEdit(d.store, e);
    test_blocks::dispatchEdit(d.store, ops::setAudioFrom(*d.store.current(), d.store.ids(), e->tracks.at(0), AudioFrom::resampling()));
  }
  auto link = liveLink(d.store.current());
  link->flush();
  CHECK_MESSAGE(link->lastError().empty(), link->lastError());
  CHECK(link->stats().compileErrors == 0);
  CHECK(diff(render(d.store.current()), ref) < 1e-6f);  // (the plugin at unity: which copy it plays in is not heard)
}

// BR22.Q (Q?-BR22.M-a): the master ran twice while a track resampled, with ONE instance of each plugin on it, so one of
// the two masters heard no plugin: the speakers or the take, whichever came second.
TEST_CASE("BR22.Q Resampling with a plugin on the master: heard unarmed and exported; armed, the take has a second "
          "instance that follows the first and goes when disarmed") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    KeepLoaded keep(pqt::fxPath(f));
    Doc d;
    (void)d.midi("Synth");
    const auto ref = render(d.store.current());
    REQUIRE(peak(ref) > 0.01f);
    const TrackId master = d.store.current()->master->id;
    const DeviceId fx = d.plugin(master, refOf(pqt::fxPath(f)));
    d.param(fx, 1, 0.25);  // half
    auto e = ops::createTrack(*d.store.current(), d.store.ids(), TrackKind::Audio, {}, "Take");
    test_blocks::dispatchEdit(d.store, e);
    const TrackId take = e->tracks.at(0);
    test_blocks::dispatchEdit(d.store, ops::setAudioFrom(*d.store.current(), d.store.ids(), take, AudioFrom::resampling()));
    CHECK(diff(render(d.store.current()), ref, 0.5f) < 1e-6f);

    pqt::TempDir dir(f == PluginFormat::Vst3 ? "br22q_vst3" : "br22q_clap");
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.blockFrames = kBlock;
    c.unsavedDir = dir.str();
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    app::ProjectLink& link = **made;
    link.setRecordStore(&d.store);
    const ListenerId sub = d.store.subscribe([&](const StoreEvent& ev) { link.onDocumentChange(ev); });
    app::PluginPool& pool = *link.pluginPool();
    plugins::HostedPlugin* first = pool.find(fx);
    REQUIRE(first != nullptr);
    CHECK(pool.findShadow(fx, take) == nullptr);
    std::vector<float> outL, l(kBlock), r(kBlock);
    int64_t time = 0;
    auto run = [&](uint32_t blocks) {
      for (uint32_t k = 0; k < blocks; ++k) {
        float* ch[2] = {l.data(), r.data()};
        {
          RtScope rt;
          DenormalGuard dg;
          link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
        }
        outL.insert(outL.end(), l.begin(), l.end());
        time += kBlock;
        if ((k & 15) == 15) (void)link.recording().pump();
      }
      (void)link.playhead();
    };
    link.flush();
    run(20);
    (void)fxLife(f);

    // Armed and recorded at once: the second instance is there, with the first one's values; the first is untouched.
    test_blocks::dispatchEdit(d.store, ops::armTrack(*d.store.current(), take, true));
    link.record(0);
    plugins::HostedPlugin* second = pool.findShadow(fx, take);
    REQUIRE(second != nullptr);
    REQUIRE(second->instance() != nullptr);
    CHECK(second != first);
    CHECK(pool.find(fx) == first);
    CHECK(pool.shadowSlotOf(fx, take) != kNoPluginSlot);
    CHECK(pool.shadowSlotOf(fx, take) != pool.slotOf(fx));
    CHECK(second->instance()->getParam(1) == doctest::Approx(0.25));
    const size_t e0 = outL.size();
    run(80);
    link.stop();
    run(4);
    uint32_t created = 0, gone = 0;
    for (const PqTestFxLife& x : fxLife(f)) {
      created += x.kind == kPqFxCreate ? 1u : 0u;
      gone += x.kind == kPqFxDestroy ? 1u : 0u;
    }
    CHECK(created == 1);
    CHECK(gone == 0);
    const Track* t = findTrackPtr(*d.store.current(), take);
    REQUIRE(t->clips.size() == 1);
    REQUIRE(t->clips[0].audio != nullptr);
    const SampleRef* s = findSample(*d.store.current(), t->clips[0].audio->sample);
    REQUIRE(s != nullptr);
    const auto w = media::readWav(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s->path.data()), s->path.size())));
    REQUIRE(w.ok());
    const std::vector<float>& got = w->channels.at(0);
    REQUIRE(got.size() > 15000);
    float worst = 0.0f, loud = 0.0f;
    // (From 1500 frames on: the second master begins at Record here, no output is running, and its gains' 2 ms smoothers
    // settle; a running output is waited for.)
    for (size_t i = 1500; i < got.size() && e0 + i + link.outputLatency() < outL.size(); ++i) {
      worst = std::max(worst, std::fabs(got[i] - outL[e0 + i + link.outputLatency()]));
      loud = std::max(loud, std::fabs(got[i]));
    }
    CHECK(loud == doctest::Approx(0.5f * peak(ref)).epsilon(0.05));
    CHECK(worst < 1e-6f);  // what the speakers played

    // A preset loaded inside the first: the second has it once it is still.
    first->instance()->setParam(3, 0.5);
    run(4);
    first->instance()->requests().raise(plugins::request::kStateDirty);
    const auto want = first->instance()->saveState();
    REQUIRE(want.ok());
    bool same = false;
    for (int k = 0; k < 200 && !same; ++k) {
      (void)link.pumpPlugins();
      run(1);
      const auto has = second->instance()->saveState();
      same = has.ok() && *has == *want;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(same);

    // Disarmed: gone, the first still the same.
    test_blocks::dispatchEdit(d.store, ops::armTrack(*d.store.current(), take, false));
    link.flush();
    CHECK(pool.findShadow(fx, take) == nullptr);
    CHECK(pool.shadowSlotOf(fx, take) == kNoPluginSlot);
    CHECK(pool.find(fx) == first);
    run(4);
    d.store.unsubscribe(sub);
  }
}
