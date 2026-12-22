// BR22.F (tickets 2026-12-21_22-33-16 and _21-33-32; pq/core/tap_activity.h): a visible display needs its signal — through
// the real lowering, the link and the engine's idle gate, block by block, stopped, under RtScope:
//   unheard    a Phase Accumulator that reaches no output: looked at, its tap keeps moving for as long as somebody looks
//              (the output stays exactly silent); not looked at any more, the engine sleeps within seconds; never looked
//              at, it sleeps at once. Looked at again: the look alone wakes it.
//   still      a constant behind a tap: read while stopped, without a play; the engine sleeps after the hold; a knob moved
//              while stopped arrives; a skipped idle unit goes on at the constant, not at 0
//   heard      the same notes and the same oscillator, looked at or not: bit for bit the same output
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "effect_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/tap_ring.h"
#include "pq/core/voice_tap.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/panel.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr uint32_t kBlock = 512;
constexpr double kRate = 48000.0;

struct Song {
  DocumentStore store;
  TrackId track;
  Song() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    track = edit(ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
  }
  ops::Edit edit(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  // Blocks placed on the track, connected to nothing.
  DeviceId place(const BlockSet& set) { return edit(ops::pasteBlocks(*store.current(), store.ids(), track, set)).devices.at(0); }
};

struct Player {
  std::unique_ptr<app::ProjectLink> link;
  int64_t t = 0;
  std::vector<float> out;
  explicit Player(DocumentStore& s) {
    app::LinkConfig c;
    c.compileThread = false;
    c.jit = false;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, s.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    REQUIRE(link->waitForMetaTables());
    link->flush();
  }
  void block() {
    float L[kBlock], R[kBlock];
    float* ch[2] = {L, R};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
    }
    t += kBlock;
    out.insert(out.end(), L, L + kBlock);
    out.insert(out.end(), R, R + kBlock);
  }
  bool asleep() const { return link->engine().asleep(); }
  // Blocks until it sleeps (−1: not within `seconds`); `each` before every block.
  template <class F>
  double secondsToSleep(double seconds, F&& each) {
    for (double s = 0.0; s < seconds; s += kBlock / kRate) {
      if (asleep()) return s;
      each();
      block();
    }
    return -1.0;
  }
};

BlockSet phaseAcc(IdSource& ids) {
  PhaseAccumulatorOptions o;
  o.freq = 2.0;
  return phaseAccumulatorBlocks(ids, o);
}
// The voice tap of the Phase Accumulator's orbit (its one signal display).
std::shared_ptr<VoiceTap> orbitTap(const Song& s, const app::ProjectLink& link, DeviceId group) {
  for (const PanelTap& t : panelTaps(*findDevice(*s.store.current(), group).device->panel))
    if (t.kind == ElementTap::Voice) return link.metaVoiceTap(t.device, tapPath(ElementTap::Voice, t.port), 0);
  return nullptr;
}

}  // namespace

TEST_CASE("BR22.F visible taps: a Phase Accumulator that reaches no output keeps moving while it is looked at, silently; "
          "not looked at the engine sleeps; a look wakes it") {
  Song s;
  IdSource ids;
  const DeviceId acc = s.place(phaseAcc(ids));
  Player p(s.store);
  const std::shared_ptr<VoiceTap> tap = orbitTap(s, *p.link, acc);
  REQUIRE(tap != nullptr);
  const double unseen = p.secondsToSleep(5.0, [] {});
  MESSAGE("nobody looks: asleep after " << unseen << " s");
  REQUIRE(unseen >= 0.0);
  CHECK(unseen < 1.0);

  VoiceTapReader reader(tap);
  double now = 100.0;
  reader.look(now);  // the face is painted: nothing else happens
  p.block();
  CHECK_FALSE(p.asleep());
  auto look = [&] { reader.look(now += kBlock / kRate); };
  double last = -1.0;
  uint32_t moved = 0, blocks = 0;
  for (double t = 0.0; t < 30.0; t += kBlock / kRate, ++blocks) {
    look();
    p.block();
    (void)reader.poll(now);
    REQUIRE(reader.voice(0).active);
    moved += reader.voice(0).value != last ? 1 : 0;
    last = reader.voice(0).value;
  }
  CHECK_FALSE(p.asleep());
  CHECK(moved == blocks);  // the phase of 2 Hz, every block of 30 s
  // The reader stays registered (a face scrolled away keeps its reader object), nobody looks: it sleeps.
  const double gone = p.secondsToSleep(20.0, [] {});
  MESSAGE("no longer looked at: asleep after " << gone << " s");
  CHECK(gone >= 0.0);
  CHECK(gone < 2.0);
  reader.look(now += 60.0);  // back on screen
  p.block();
  CHECK_FALSE(p.asleep());
  CHECK(*std::max_element(p.out.begin(), p.out.end()) == 0.0f);
  CHECK(*std::min_element(p.out.begin(), p.out.end()) == 0.0f);
}

TEST_CASE("BR22.F visible taps: a constant is read while stopped, before any play; the engine then sleeps; a knob moved "
          "while stopped arrives; an idle unit's tap goes on at it") {
  Song s;
  const DeviceId g = s.edit(ops::addDevice(*s.store.current(), s.store.ids(), s.track, std::string(kGroupDevice), DeviceKind::AudioEffect,
                                           ops::kOffPath)).devices.at(0);
  auto add = [&](std::string patch) {
    const DeviceId d = s.edit(ops::addDevice(*s.store.current(), s.store.ids(), s.track, std::move(patch), DeviceKind::AudioEffect,
                                             ops::kOffPath)).devices.at(0);
    REQUIRE(s.store.dispatch(SetDeviceGroup{d, g}).ok());
    return d;
  };
  const DeviceId knob = add(std::string(kValueDevice)), twice = add(std::string(kAtomDevicePrefix) + "add");
  REQUIRE(s.store.dispatch(SetParamCurve{knob, std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0), true}).ok());
  REQUIRE(s.store.dispatch(SetDeviceParam{knob, std::string(kValueParam), 0.67}).ok());
  for (const char* in : {"a", "b"})
    s.edit(ops::connectWire(*s.store.current(), s.store.ids(), knob, std::string(kValueOutput), twice, in));
  Panel panel;
  panel.width = panel.height = 50.0f;
  PanelElement e;
  e.id = 1;
  e.kind = "scope";
  e.w = e.h = 50.0f;
  e.bindings = {signalBinding(twice, "out"), signalBinding(twice, "out")};
  panel.elements = {e};
  REQUIRE(s.store.dispatch(SetGroupPanel{g, std::make_shared<const Panel>(std::move(panel))}).ok());
  const std::vector<PanelTap> taps = panelTaps(*findDevice(*s.store.current(), g).device->panel);
  REQUIRE(taps.size() == 1);

  Player p(s.store);
  [[maybe_unused]] const ListenerId sub = s.store.subscribe([&](const StoreEvent& ev) { p.link->onDocumentChange(ev); });
  const std::shared_ptr<TapRing> tap = p.link->metaSignalTap(taps[0].device, traceTapPath(taps[0]), 0);
  REQUIRE(tap != nullptr);
  REQUIRE(p.secondsToSleep(5.0, [] {}) >= 0.0);
  CHECK(tap->written() == 0);
  auto newest = [&] {
    float x = NAN;
    REQUIRE(tap->written() > 0);
    REQUIRE(tap->read(1, tap->written() - 1, 1, &x) == 1);
    return x;
  };
  tap->addReader();  // a display appears: the values there are, without a play
  p.block();
  CHECK(newest() == doctest::Approx(1.34).epsilon(1e-4));
  const double still = p.secondsToSleep(30.0, [&] { tap->look(); });
  MESSAGE("a picture that stands still: asleep after " << still << " s");
  CHECK(still > 9.0);
  CHECK(still < 12.0);
  CHECK(newest() == doctest::Approx(1.34).epsilon(1e-4));  // (its unit was idle by then: the constant, not 0)
  engine::ProjectProgram& program = *p.link->engine().program();
  uint64_t idle = 0;
  for (uint32_t u = 0; u < program.numUnits(); ++u) idle += program.unitStats(u).idleBlocks;
  CHECK(idle > 100);

  REQUIRE(s.store.dispatch(SetDeviceParam{knob, std::string(kValueParam), 0.25}).ok());  // the knob, while stopped
  p.link->flush();
  for (int i = 0; i < 40; ++i) p.block();
  CHECK(newest() == doctest::Approx(0.5).epsilon(1e-4));
  tap->removeReader();
  s.store.unsubscribe(sub);
}

TEST_CASE("BR22.F visible taps: looked at or not, the output is bit for bit the same") {
  auto play = [](bool looked) {
    Song s;
    IdSource ids;
    IdSource local;
    effect_fixture::SourceKit kit(local);
    const DeviceId src = s.place(kit.finish(effect_fixture::Source::Noise));
    s.edit(ops::insertOnPath(*s.store.current(), s.store.ids(), src, 0));
    const DeviceId acc = s.place(phaseAcc(ids));
    Player p(s.store);
    std::unique_ptr<VoiceTapReader> r;
    if (looked) r = std::make_unique<VoiceTapReader>(orbitTap(s, *p.link, acc));
    p.link->play(0);
    for (int i = 0; i < 200; ++i) {
      if (r) r->look(1.0 + i * kBlock / kRate);
      p.block();
    }
    return p.out;
  };
  const std::vector<float> a = play(false), b = play(true);
  REQUIRE(a.size() == b.size());
  CHECK(*std::max_element(a.begin(), a.end()) > 0.05f);
  CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}
