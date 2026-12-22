// BR22.M: what the playback link owes the program after a structural change that is not an ordinary edit.
//   voices     a unit that starts or stops having voices (an instrument plugin added, undone) gets a new voice context
//   continue   a plugin instrument plays on, without a hole, through a topology change of other tracks
//   slots      event / param / meta slots are freed only when a compile that drops them has published
//   reset      the compile after a Reset continues no unit (the same project opened again: new displays, new objects)
//   refused    after a refused publish the next compile continues no unit, and the song follows the edits again
//   shown      a failed compile and a refused publish are named in the status line until the next good publish
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/tap_ring.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/plugin_devices.h"
#include "pq/engine/offline_render.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
using pq::plugins::PluginFormat;

namespace {

constexpr uint32_t kBlock = 256;

struct Rig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub = 0;
  int64_t time = 0;
  Rig() { store.setDeviceLibrary(&playback_fixture::unitsLibrary()); }
  ~Rig() {
    if (sub != 0) store.unsubscribe(sub);
  }
  void start(app::LinkConfig c = {}) {
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.sampleRate = 48000.0;
    c.blockFrames = kBlock;
    auto made = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(*made);
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  void interpreted() {
    app::LinkConfig c;
    c.jit = false;
    start(c);
  }
  TrackId midi(const char* name, Ticks length = 64 * kPpq) {
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, name);
    test_blocks::dispatchEdit(store, e);
    const TrackId t = e->tracks.at(0);
    std::vector<Note> n{playback_fixture::note(store.ids(), 0, length, 0, 0, 100.0f)};
    REQUIRE(store.dispatch(AddClip{t, playback_fixture::clip(store.ids(), 0, length, std::move(n), name)}).ok());
    return t;
  }
  TrackId audio(const char* name) {
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, name);
    test_blocks::dispatchEdit(store, e);
    return e->tracks.at(0);
  }
  DeviceId synthPlugin(TrackId t, PluginFormat f) {
    const plugins::PluginDescriptor d = pqt::describeOne(pqt::synthPath(f));
    REQUIRE(!d.uid.empty());
    auto e = ops::addPluginDevice(*store.current(), store.ids(), t, app::pluginRefOf(d), true, kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    test_blocks::dispatchEdit(store, e);
    return e->devices.at(0);
  }
  // The peak of each block; `out`: the left channel, appended.
  std::vector<float> run(uint32_t blocks, std::vector<float>* out = nullptr) {
    std::vector<float> peaks, l(kBlock), r(kBlock);
    for (uint32_t k = 0; k < blocks; ++k) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
      }
      time += kBlock;
      float p = 0.0f;
      for (const float v : l) p = std::max(p, std::fabs(v));
      peaks.push_back(p);
      if (out != nullptr) out->insert(out->end(), l.begin(), l.end());
    }
    return peaks;
  }
};

float top(const std::vector<float>& v) { return *std::max_element(v.begin(), v.end()); }
float bottom(const std::vector<float>& v) { return *std::min_element(v.begin(), v.end()); }

const char* fmt(PluginFormat f) { return f == PluginFormat::Vst3 ? "vst3" : "clap"; }

}  // namespace

// Audit session-growth-3. The default synth (voices) -> a plugin instrument (a plain unit) -> undo: the voice image was
// published into the plain unit (0 voices: silence), and the next track was refused and with it every later edit.
TEST_CASE("BR22.M link: undo of an added instrument plugin plays the synth again, and later edits are heard") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    Rig g;
    const TrackId t = g.midi("Synth");
    g.interpreted();
    g.link->play(0);
    REQUIRE(top(g.run(20)) > 0.01f);
    (void)g.synthPlugin(t, f);
    g.link->flush();
    (void)g.run(10);
    REQUIRE(g.store.undo());
    g.link->flush();
    g.link->play(0);
    CHECK(top(g.run(40)) > 0.01f);
    const TrackId other = g.midi("Other");
    g.link->flush();
    CHECK(g.link->stats().compileErrors == 0);
    // ... and an edit after that one is heard: both tracks muted by removal.
    const TrackId both[] = {t, other};
    test_blocks::dispatchEdit(g.store, ops::deleteTracks(*g.store.current(), both));
    g.link->flush();
    (void)g.run(40);
    CHECK(top(g.run(10)) < 1e-3f);  // (the master's DC filter settles)
    CHECK(g.link->stats().compileErrors == 0);
  }
}

// Audit session-growth-6: the plugin's unit was replaced at every topology change: two blocks of nothing (the new unit's
// second call in a block is a repeat, written over the first one's output), and the states behind it gone.
TEST_CASE("BR22.M link: a plugin instrument plays on without a hole when another track is added or removed") {
  for (const PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(fmt(f));
    auto play = [&](bool edit) {
      Rig g;
      const TrackId t = g.midi("Lead");
      const DeviceId syn = g.synthPlugin(t, f);
      (void)test_blocks::addModule(g.store, t, "reverb");
      g.interpreted();
      g.link->play(0);
      std::vector<float> out;
      (void)g.run(20, &out);
      plugins::HostedPlugin* h = g.link->pluginPool()->find(syn);
      REQUIRE(h != nullptr);
      const uint64_t repeated = h->slot().repeated();
      if (edit) {
        const TrackId a = g.audio("Empty");
        g.link->flush();
        CHECK(bottom(g.run(30, &out)) > 0.0f);
        const TrackId del[] = {a};
        test_blocks::dispatchEdit(g.store, ops::deleteTracks(*g.store.current(), del));
        g.link->flush();
        CHECK(bottom(g.run(30, &out)) > 0.0f);
      } else {
        (void)g.run(60, &out);
      }
      CHECK(h->slot().repeated() == repeated);
      CHECK(g.link->stats().compileErrors == 0);
      return out;
    };
    const std::vector<float> plain = play(false), edited = play(true);
    REQUIRE(top(plain) > 0.01f);
    REQUIRE(plain.size() == edited.size());
    float d = 0.0f;
    for (size_t i = 0; i < plain.size(); ++i) d = std::max(d, std::fabs(plain[i] - edited[i]));
    CHECK(d < 1e-6f);
  }
}

// Audit session-growth-5: the change freed the slots at once; delete and undo within one compile gave the track and the
// device new numbers, while their unit (the same text) kept reading the old ones.
TEST_CASE("BR22.M link: a deletion undone before it was compiled leaves the track and its knobs working") {
  SUBCASE("the track") {
    Rig g;
    const TrackId t = g.midi("Lead");
    (void)g.midi("Other", kPpq / 4);
    g.interpreted();
    const TrackId del[] = {t};
    test_blocks::dispatchEdit(g.store, ops::deleteTracks(*g.store.current(), del));
    REQUIRE(g.store.undo());
    g.link->flush();
    g.link->play(0);
    (void)g.run(200);  // Other is over
    CHECK(bottom(g.run(20)) > 0.01f);
  }
  SUBCASE("a device: its knob is heard") {
    auto play = [](bool detour) {
      Rig g;
      const TrackId t = g.midi("Lead");
      const DeviceId gain = test_blocks::addModule(g.store, t, "utility");
      g.interpreted();
      if (detour) {
        const DeviceId del[] = {gain};
        test_blocks::dispatchEdit(g.store, ops::deleteDevices(*g.store.current(), del));
        REQUIRE(g.store.undo());
        g.link->flush();
      }
      g.link->play(0);
      (void)g.run(20);
      DeviceId knob;
      forEachDevice(*g.store.current(), [&](const Device& d, const Track&) {
        if (d.group == gain && d.name == "Gain" && d.param(kValueParam) != nullptr) knob = d.id;
      });
      REQUIRE(knob.valid());
      REQUIRE(g.store.dispatch(SetDeviceParam{knob, std::string(kValueParam), 0.0}).ok());
      g.link->flush();
      (void)g.run(40);
      return top(g.run(10));
    };
    const float plain = play(false), detour = play(true);
    MESSAGE("after the knob: " << plain << ", with the detour " << detour);
    CHECK(detour == doctest::Approx(plain).epsilon(1e-4));
  }
}

// Audit lifetimes-3: a Reset frees every meta slot and hands the numbers out again; a unit whose text is the same kept
// its image and with it the old objects, while the displays read the new ones.
TEST_CASE("BR22.M link: the open project opened again feeds its displays") {
  Rig g;
  const TrackId a = g.audio("Audio");  // (no MIDI track: its tuning's table would rebuild the unit)
  auto e = ops::addMetaDevice(*g.store.current(), g.store.ids(), a, "oscilloscope");
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  test_blocks::dispatchEdit(g.store, e);
  const DeviceId scope = e->devices.at(0);
  g.interpreted();
  auto fed = [&] {
    const std::shared_ptr<TapRing> tap = g.link->deviceAnalysisTap(scope);
    REQUIRE(tap != nullptr);
    tap->addReader();
    const uint64_t w0 = tap->written();
    (void)g.run(20);
    tap->removeReader();
    return tap->written() - w0;
  };
  g.link->play(0);
  CHECK(fed() >= 20 * kBlock);
  const std::shared_ptr<TapRing> before = g.link->deviceAnalysisTap(scope);
  const ChangeSet none;
  g.link->onDocumentChange(StoreEvent{StoreEventKind::Reset, g.store.current(),
                                      std::make_shared<const Project>(*g.store.current()), none});
  g.link->flush();
  g.link->play(0);
  (void)g.run(20);
  REQUIRE(g.link->deviceAnalysisTap(scope) != before);
  CHECK(fed() >= 20 * kBlock);
}

// Audit lifetimes-4: a JIT build of the images before a Reset resolves the old objects; it must not be published into a
// unit of the project opened again (whose images hold the new ones only).
TEST_CASE("BR22.M link: a JIT build that began before the project was opened again is dropped") {
  struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool open = false;
    int waiting = 0;
    static void wait(void* self) {
      Gate& g = *static_cast<Gate*>(self);
      std::unique_lock lock(g.m);
      ++g.waiting;
      g.cv.notify_all();
      g.cv.wait(lock, [&] { return g.open; });
    }
  } gate;
  Rig g;
  const TrackId a = g.audio("Audio");
  auto e = ops::addMetaDevice(*g.store.current(), g.store.ids(), a, "oscilloscope");
  REQUIRE(e.ok());
  test_blocks::dispatchEdit(g.store, e);
  app::LinkConfig c;
  c.jit = true;
  c.jitBeforeCompile = &Gate::wait;
  c.jitUser = &gate;
  g.start(c);
  {
    std::unique_lock lock(gate.m);
    REQUIRE(gate.cv.wait_for(lock, std::chrono::seconds(30), [&] { return gate.waiting >= 1; }));
  }
  const ChangeSet none;
  g.link->onDocumentChange(StoreEvent{StoreEventKind::Reset, g.store.current(),
                                      std::make_shared<const Project>(*g.store.current()), none});
  g.link->flush();
  {
    std::lock_guard lock(gate.m);
    gate.open = true;
  }
  gate.cv.notify_all();
  (void)g.run(20);
  REQUIRE(g.link->waitForJit(120.0));
  CHECK(g.link->jitStats().stale >= 1);
  CHECK(g.link->jitStats().errors == 0);
}

// After a refused publish the compiler describes a project the program does not run: nothing may be continued.
TEST_CASE("BR22.M link: after a refused publish the next edit is heard, with everything before it") {
  Rig g;
  (void)g.midi("Lead");
  g.interpreted();
  g.link->play(0);
  REQUIRE(top(g.run(20)) > 0.01f);
  g.link->failNextPublish();
  const TrackId two = g.midi("Two");
  g.link->flush();
  CHECK(g.link->stats().compileErrors == 1);
  CHECK(top(g.run(20)) > 0.01f);  // the old circuit plays on
  const TrackId three = g.midi("Three");
  g.link->flush();
  CHECK(g.link->stats().compileErrors == 1);
  g.link->play(0);
  CHECK(top(g.run(20)) > 0.01f);
  // Every track of the document is in the running program: removing them all silences it.
  std::vector<TrackId> del{two, three};
  test_blocks::dispatchEdit(g.store, ops::deleteTracks(*g.store.current(), del));
  g.link->flush();
  g.link->play(0);
  CHECK(top(g.run(40)) > 0.01f);
  CHECK(g.link->stats().compileErrors == 1);
}

// Audit "a failed compile or refused publish is never shown": it went to stderr and the F12 text only.
TEST_CASE("BR22.M link: a change the engine cannot play is named in the status line until the next one that plays") {
  Rig g;
  (void)g.midi("Lead");
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  auto made = app::ProjectLink::create(c, g.store.current());
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  views::ViewContext ctx(link);
  ctx.store().reset(g.store.current());
  link.attach(ctx);
  link.flush();
  DocumentStore& st = ctx.store();
  auto addTrack = [&] {
    test_blocks::dispatchEdit(st, ops::createTrack(*st.current(), st.ids(), TrackKind::Audio, {}, "A"));
    link.flush();
  };
  for (const bool publish : {false, true}) {
    CAPTURE(publish);
    if (publish) link.failNextPublish();
    else link.failNextCompile();
    addTrack();
    CHECK(ctx.status().find("not played") != std::string::npos);
    CHECK(ctx.status().find(publish ? "failNextPublish" : "failNextCompile") != std::string::npos);
    CHECK_FALSE(link.lastError().empty());
    addTrack();  // plays: the message goes, and the F12 report does not carry an old error
    CHECK(ctx.status().find("not played") == std::string::npos);
    CHECK(link.lastError().empty());
  }
  // A message of its own that came after it stays.
  link.failNextCompile();
  addTrack();
  ctx.setStatus("Something else");
  addTrack();
  CHECK(ctx.status() == "Something else");
  link.detach();
}
