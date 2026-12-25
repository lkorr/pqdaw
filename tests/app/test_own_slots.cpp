// VS.49: an edit that changes a device's circuit and its values at once is heard when its graph is there, and no sooner in part: until then
// the graph that plays goes on with the values it was made with (ProjectLink, "slots of a graph's own"). A tone goes through the track, its
// level is followed; the engine is run by hand and compiles when it is told to, so a graph that takes a quarter of a second is a quarter of
// a second of sound.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <functional>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/paint_eq.h"

using namespace pq;
using namespace pq::doc;
using app::ProjectLink;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kSr = 48000.0, kTone = 1000.0, kT = static_cast<double>(kPpq);
constexpr double kEnd = 200.0;  // beats: later than any of this plays

std::vector<Breakpoint> held(double db, double hold = kEnd) {
  const auto at = [](double v) { return static_cast<float>(paintPosition(BandRole::Gain, v)); };
  return {{0, at(db), 0.0f, {}}, {static_cast<Ticks>(hold * kT), at(db), 0.0f, {}}};
}
BrushFit bell(double db, double hz, double half) {
  BrushFit fit;
  fit.from = 0, fit.to = static_cast<Ticks>(kEnd * kT), fit.boost = db > 0.0;
  BrushTrack t;
  t.frequency = {{fit.from, static_cast<float>(paintPosition(BandRole::Frequency, hz)), 0.0f, {}}};
  t.q = {{fit.from, static_cast<float>(paintPosition(BandRole::Q, bellQ(half))), 0.0f, {}}};
  t.gain = held(db);
  fit.tracks.push_back(std::move(t));
  return fit;
}

struct Rig {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  std::unique_ptr<ProjectLink> link;
  TrackId track;
  int64_t time = 0;
  std::vector<float> out;
  double still = 0.0;
  bool jit = false;  // machine code only: a graph waits for it, and the one before plays on
  std::vector<const engine::ProgramImage*> images;  // what each unit plays
  size_t landed = 0;                                // where in `out` one began to play another graph, for the first time since it was set to 0

  explicit Rig(bool thread = false, bool withJit = false, uint32_t lanes = 0) : jit(withJit) {
    track = input("In");
    app::LinkConfig c;
    c.compileThread = thread, c.jit = jit, c.sleepAfterMs = 0.0f;
    if (lanes != 0) c.maxAutomationLanes = lanes;
    if (jit) c.interpretBudget = 1e-9f;
    auto made = ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(*made);
    (void)store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    if (jit) REQUIRE(link->waitForJit(120.0));
    link->play(0);
    run(0.3);
    still = level(out.size() - 480);
    REQUIRE(still > -14.0);  // (0.25 is -12 dBFS)
  }
  TrackId input(const char* name) {  // a track that hears the tone
    const auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, name);
    REQUIRE(t.ok());
    must(t->command);
    must(SetTrackAudioInput{t->tracks.at(0), AudioInput{0, 1}});
    must(SetTrackMonitor{t->tracks.at(0), MonitorMode::In});
    playback_fixture::wireSeries(store);
    return t->tracks.at(0);
  }
  void must(Command c) {
    const Status st = store.dispatch(std::move(c));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  void send(const ops::EditResult& r) {
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    must(r->command);
  }
  void run(double seconds) {
    std::vector<float> in(kBlock), l(kBlock), r(kBlock);
    for (auto n = static_cast<int64_t>(seconds * kSr / kBlock); n > 0; --n) {
      for (uint32_t f = 0; f < kBlock; ++f) in[f] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * kTone / kSr * static_cast<double>(time + f)));
      const float* ins[1] = {in.data()};
      float* outs[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{ins, 1, outs, 2, kBlock, time});
      }
      if (const engine::ProjectProgram* p = link->engine().program(); p != nullptr) {
        images.resize(p->numUnits(), nullptr);
        for (uint32_t u = 0; u < p->numUnits(); ++u)
          if (const auto* i = p->current(u); std::exchange(images[u], i) != i && landed == 0) landed = out.size();
      }
      time += kBlock;
      out.insert(out.end(), l.begin(), l.end());
    }
  }
  // The tone's level over the 5 ms from there on, dB over what goes in (dBFS before `still` is known).
  double level(size_t f) const {
    constexpr size_t kWin = 240;
    std::complex<double> sum = 0.0;
    double weight = 0.0;
    for (size_t k = 0; k < kWin; ++k) {
      const double v = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * (static_cast<double>(k) + 0.5) / kWin);
      sum += v * static_cast<double>(out.at(f + k)) * std::polar(1.0, -2.0 * std::numbers::pi * kTone / kSr * static_cast<double>(f + k));
      weight += v;
    }
    return 20.0 * std::log10(2.0 * std::abs(sum) / weight + 1e-12) - still;
  }
  std::pair<double, double> range(size_t from, size_t to) const {
    double lo = 1e9, hi = -1e9;
    for (size_t f = from; f + 240 <= to; f += 48) lo = std::min(lo, level(f)), hi = std::max(hi, level(f));
    return {lo, hi};
  }
  double now() const { return level(out.size() - 480); }
  void settle() {
    link->flush();
    if (jit) REQUIRE(link->waitForJit(120.0));
    run(0.15);
  }
  // A while of the UI's timer, which gives back the slots of graphs that are over.
  void ticks(int n) {
    for (int i = 0; i < n; ++i) {
      (void)link->playhead();
      run(0.02);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
  // `edit`, whose graph takes a quarter of a second: until then what was heard goes on; then it is between the two; then the new one.
  void heard(const std::string& name, double was, double is, const std::function<void()>& edit) {
    CAPTURE(name);
    settle();
    const size_t from = out.size();
    CHECK(level(from - 480) == doctest::Approx(was).epsilon(0.02).scale(10.0));
    landed = 0;
    edit();
    run(0.25);
    CHECK(landed == 0);  // (its compile begins with the flush)
    link->flush();
    if (jit) {  // (held until its machine code is there: a while, or at once where it has been made before)
      run(0.1);
      REQUIRE(link->waitForJit(120.0));
    }
    run(0.15);
    REQUIRE(landed != 0);
    const size_t lands = landed;
    const auto [low, high] = range(from - 240, lands - 240);
    CHECK(low > was - 0.1);
    CHECK(high < was + 0.1);
    const auto [least, most] = range(lands - 240, out.size());
    CHECK(least > std::min(was, is) - 1.0);
    CHECK(most < std::max(was, is) + 1.0);
    CHECK(level(out.size() - 480) == doctest::Approx(is).epsilon(0.02).scale(10.0));
    CHECK(link->lastError().empty());
  }
  void undo() { REQUIRE(store.undo()); }
  void redo() { REQUIRE(store.redo()); }

  const Project& doc() const { return *store.current(); }
  PaintEq eq() const { return *paintEq(doc(), track); }
  void stroke(double db, double hz = kTone, double half = 0.15) { send(ops::paintStroke(doc(), store.ids(), track, bell(db, hz, half))); }
  // Two bands of -6 dB on the tone: one goes, the other one has its work.
  void two() {
    stroke(-6.0), stroke(-6.0);
    REQUIRE(eq().bands.size() == 2);
  }
  ops::EditResult one(double db) {
    const PaintEq e = eq();
    std::vector<ops::PaintBandEdit> edits(2);
    edits[0].band = e.bands.at(1).id, edits[0].remove = true;
    edits[1].band = e.bands.at(0).id;
    edits[1].stretches.emplace_back().gain = held(db);
    return ops::paintBands(doc(), store.ids(), {track, e.id}, edits, "one of two");
  }
  // A Utility on the path; its Gain, dB.
  DeviceId utility(double db) {
    const auto e = ops::addDevice(doc(), store.ids(), track, "module:utility", DeviceKind::AudioEffect, kAppend);
    REQUIRE(e.ok());
    must(e->command);
    gain(e->devices.at(0), db);
    return e->devices.at(0);
  }
  Command gainOf(DeviceId module, double db) const {
    return playback_fixture::inUnits(store, SetDeviceParam{test_blocks::member(doc(), module, "Gain"), std::string(kValueParam), db});
  }
  void gain(DeviceId module, double db) { must(gainOf(module, db)); }
};

}  // namespace

TEST_CASE("VS.49 slots of a graph's own: a band goes and another one has its work, back and again") {
  Rig x;
  x.two();
  x.heard("one of two goes", -12.0, -12.0, [&] { x.send(x.one(-12.0)); });
  x.heard("Undo", -12.0, -12.0, [&] { x.undo(); });
  x.heard("Redo", -12.0, -12.0, [&] { x.redo(); });
  x.heard("to another level", -12.0, -18.0, [&] {
    x.stroke(-6.0);
  });
  x.heard("Undo", -18.0, -12.0, [&] { x.undo(); });
}

// A guard: this was right before the slots, too (the band that comes or goes is alone, its lanes are no other band's work).
TEST_CASE("VS.49 slots of a graph's own: a stroke's Undo, the eraser, a stroke in the band of one that is over") {
  Rig x;
  x.heard("the first stroke", 0.0, -12.0, [&] { x.stroke(-12.0); });
  x.heard("Undo", -12.0, 0.0, [&] { x.undo(); });
  x.heard("Redo", 0.0, -12.0, [&] { x.redo(); });
  x.heard("the eraser over all of it", -12.0, 0.0, [&] {
    BrushMask m(eraserBrush(kT, 1.0, 0.5));
    for (int i = 0; i <= 60; ++i) m.moveTo(kEnd * kT * i / 60.0, kTone);
    EraseJob job(x.store.current(), paintEq(x.doc(), x.track), m, 100.0);
    REQUIRE(job.step(1e9));
    x.send(ops::eraseStrokes(x.doc(), x.store.ids(), x.track, job.take()));
  });
  x.heard("Undo", 0.0, -12.0, [&] { x.undo(); });
}

TEST_CASE("VS.49 slots of a graph's own: the knobs of a module, not only lanes; one that is turned meanwhile is heard at once") {
  Rig x;
  const DeviceId a = x.utility(-6.0), b = x.utility(-6.0);
  const auto lone = [&] {  // b leaves the path, a has its work
    const auto gone = ops::takeOffPath(x.doc(), x.store.ids(), &x.link->devices(), std::vector<DeviceId>{b});
    REQUIRE(gone.ok());
    x.must(Batch{"one of two", {gone->command, x.gainOf(a, -12.0)}});
  };
  x.heard("one of two goes", -12.0, -12.0, lone);
  x.heard("Undo", -12.0, -12.0, [&] { x.undo(); });
  x.settle();
  const auto now = [&] { return x.now(); };
  SUBCASE("a knob the edit leaves alone") {
    x.stroke(-6.0);
    x.gain(a, -9.0);
    x.run(0.15);
    CHECK(now() == doctest::Approx(-15.0).epsilon(0.02).scale(10.0));  // (without the stroke, which waits)
    x.settle();
    CHECK(now() == doctest::Approx(-21.0).epsilon(0.02).scale(10.0));
  }
  SUBCASE("the knob the edit has set") {
    lone();
    x.gain(a, -20.0);
    x.run(0.15);
    CHECK(now() == doctest::Approx(-26.0).epsilon(0.02).scale(10.0));  // (b is there still)
    x.settle();
    CHECK(now() == doctest::Approx(-20.0).epsilon(0.02).scale(10.0));
  }
}

TEST_CASE("VS.49 slots of a graph's own: more than one edit on its way, a compile that fails, and the slots come back") {
  Rig x;
  x.two();
  x.settle();
  const auto now = [&] { return x.now(); };
  // Until the UI's timer has seen that the graphs of before are over. (Without a compile thread a result that found no room is published at the
  // next flush; the thread of the app does that by itself.)
  const auto wait = [&] {
    for (int i = 0; i < 100 && x.link->oldParamSlots() != 0; ++i) x.link->flush(), x.ticks(1);
    return x.link->oldParamSlots();
  };
  const uint32_t keys = x.link->stats().paramSlots;
  SUBCASE("taken back before its compile begins: nothing was done") {
    x.send(x.one(-12.0));
    CHECK(x.link->oldParamSlots() > 0);
    x.undo();
    CHECK(x.link->oldParamSlots() == 0);
    x.run(0.1);
    CHECK(now() == doctest::Approx(-12.0).epsilon(0.02).scale(10.0));
  }
  SUBCASE("a second edit while the first one's graph waits") {
    x.send(x.one(-12.0));
    x.link->flush();  // (compiled; nothing plays it yet)
    x.undo();
    const size_t from = x.out.size();
    x.link->flush();
    x.run(0.3);
    const auto [low, high] = x.range(from - 240, x.out.size());
    CHECK(low > -13.0);
    CHECK(high < -11.0);
  }
  SUBCASE("many, one after the other: no more slots than for what plays and the graphs that wait for their turn") {
    size_t most = 0;
    for (int i = 0; i < 40; ++i) {
      if (i % 2 == 0 && i % 10 != 0) x.undo(), x.redo();
      if (paintEq(x.doc(), x.track)->bands.size() == 2) x.send(x.one(i % 4 == 0 ? -12.0 : -9.0));
      else x.undo();
      if (i % 3 == 0) x.link->flush();
      if (i % 9 == 0) x.run(0.02);
      most = std::max(most, x.link->oldParamSlots());
    }
    MESSAGE("old slots at the most: " << most);
    CHECK(most <= 40);  // (three lanes a band; of the graphs that wait to be played, each has its own)
    x.settle();
  }
  SUBCASE("a compile that fails: the sound of before goes on, and a lane that is moved then is heard in it") {
    x.link->failNextCompile();
    const PaintEq e = x.eq();
    x.send(x.one(-20.0));
    x.settle();
    CHECK(now() == doctest::Approx(-12.0).epsilon(0.02).scale(10.0));
    CHECK(!x.link->lastError().empty());
    ops::PaintBandEdit move;  // (its gain has a lane: other points of it are no other graph)
    move.band = e.bands.at(0).id;
    move.stretches.emplace_back().gain = held(-16.0);
    const uint64_t asked = x.link->compilesAsked();
    x.send(ops::paintBands(x.doc(), x.store.ids(), {x.track, e.id}, std::span(&move, 1), "moved"));
    REQUIRE(x.link->compilesAsked() == asked);
    x.run(0.15);
    CHECK(now() == doctest::Approx(-22.0).epsilon(0.02).scale(10.0));  // (the other band is there still)
    x.stroke(-1.0, 5000.0);  // … the next graph comes
    x.settle();
    CHECK(now() == doctest::Approx(-16.0).epsilon(0.02).scale(10.0));
    CHECK(x.link->lastError().empty());
  }
  CHECK(wait() == 0);
  CHECK(x.link->stats().paramSlots >= keys);
  // What was given back is taken again: the next edit is as sound as the first one.
  if (paintEq(x.doc(), x.track)->bands.size() == 2) x.heard("after all that", now(), -12.0, [&] { x.send(x.one(-12.0)); });
}

TEST_CASE("VS.49 slots of a graph's own: the amount of a cable in the edit that changes the circuit") {
  Rig x;
  const DeviceId a = x.utility(-12.0), b = x.utility(0.0);  // b's Gain moves a's
  const DeviceId from = test_blocks::member(x.doc(), b, "Gain"), to = test_blocks::member(x.doc(), a, "Gain");
  x.send(ops::connectDepthWire(x.doc(), x.store.ids(), from, "y", to, std::string(kValueParam), 0.05));
  WireId wire;
  for (const Wire& w : wiresOf(x.doc()))
    if (w.from == from && w.to == to) wire = w.id;
  REQUIRE(wire.valid());
  x.settle();
  const double was = x.now();
  const size_t slots = x.link->oldParamSlots();
  const auto amount = ops::setWireAmount(x.doc(), wire, 0.15);
  const auto stroke = ops::paintStroke(x.doc(), x.store.ids(), x.track, bell(-6.0, kTone, 0.15));
  REQUIRE(amount.ok());
  REQUIRE(stroke.ok());
  x.must(Batch{"amount and circuit", {amount->command, stroke->command}});
  CHECK(x.link->oldParamSlots() > slots);
  x.settle();
  const double is = x.now();
  REQUIRE(std::fabs(is + 6.0 - was) > 3.0);  // (what the amount does)
  x.heard("Undo", is, was, [&] { x.undo(); });
  x.heard("Redo", was, is, [&] { x.redo(); });
}

TEST_CASE("VS.49 slots of a graph's own: a controller that moved a knob just before the edit that sets it") {
  Rig x;
  const DeviceId a = x.utility(-6.0);
  x.link->setRecordStore(&x.store);
  x.link->setLivePorts({"Ctl"}, {2.0f});
  ControlMapping map = controlMappingFor(test_blocks::member(x.doc(), a, "Gain"), kValueParam, "Ctl", 0, ControlSourceKind::Cc, 21);
  map.takeover = ControlTakeover::None;
  x.must(SetControlMapping{map});
  x.settle();
  engine::RawMidi m;
  m.status = 0xB0, m.d1 = 21, m.d2 = 90;
  REQUIRE(x.link->livePorts()->push(0, m));
  x.run(0.15);
  const double moved = x.now();
  REQUIRE(std::fabs(moved + 6.0) > 2.0);
  REQUIRE(std::fabs(moved + 20.0) > 2.0);
  // The audio thread has written it, the UI does not know it yet; the edit moves the knob's param to another slot.
  const auto far = ops::paintStroke(x.doc(), x.store.ids(), x.track, bell(-1.0, 6000.0, 0.15));
  REQUIRE(far.ok());
  x.must(Batch{"knob and circuit", {x.gainOf(a, -20.0), far->command}});
  CHECK(x.link->pollControls());
  x.run(0.15);
  CHECK(x.now() == doctest::Approx(moved).epsilon(0.02).scale(10.0));
  x.settle();
  CHECK(x.now() == doctest::Approx(moved).epsilon(0.02).scale(10.0));
  x.link->setRecordStore(nullptr);
}

TEST_CASE("VS.49 slots of a graph's own: a publish that is refused after its first unit: what that unit plays is not given away") {
  Rig x;
  const TrackId one = x.track, other = x.input("In 2");
  const auto both = [&](const std::function<ops::EditResult()>& edit) {
    Batch b{"both", {}};
    for (const TrackId t : {one, other}) {
      x.track = t;
      const ops::EditResult e = edit();
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      b.commands.push_back(e->command);
    }
    x.track = one;
    x.must(b);
  };
  for (const TrackId t : {other, one}) x.track = t, x.two();
  x.settle();
  const double was = x.now();
  x.link->failNextPublish(1);
  both([&] { return x.one(-12.0); });
  x.link->flush();
  CHECK(x.link->stats().compileErrors == 1);
  x.run(0.15);
  CHECK(x.now() == doctest::Approx(was).epsilon(0.02).scale(10.0));  // (one track by the new graph, one by the old, each with its own values)
  // The next edit moves the same params on, with a module more: until its graph is there nobody else gets what the first track plays. (Alone the
  // lanes would be heard at once: after a compile that failed, what plays follows them.)
  Batch next{"deeper, and a module more", {}};
  for (const TrackId t : {one, other}) {
    x.track = t;
    ops::PaintBandEdit deeper;
    deeper.band = x.eq().bands.at(0).id;
    deeper.stretches.emplace_back().gain = held(-20.0);
    const auto e = ops::paintBands(x.doc(), x.store.ids(), {t, x.eq().id}, std::span(&deeper, 1), "deeper");
    REQUIRE(e.ok());
    next.commands.push_back(e->command);
  }
  x.track = one;
  const auto more = ops::addDevice(x.doc(), x.store.ids(), one, "module:utility", DeviceKind::AudioEffect, kAppend);
  REQUIRE(more.ok());
  next.commands.push_back(more->command);
  x.must(next);
  const size_t kept = x.link->oldParamSlots();
  CHECK(kept > 0);
  x.ticks(30);
  CHECK(x.link->oldParamSlots() == kept);
  // Whoever wants a slot now takes one that was given back first: the bands' Q knobs, with yet another module. (In a bell's middle its width does
  // not matter.) Had the slot been given back that the first track's Gain is read from, it would play the other one's Q as its level.
  Batch wider{"wider, and another module", {}};
  for (const TrackId t : {one, other}) {
    x.track = t;
    ops::PaintBandEdit wide;
    wide.band = x.eq().bands.at(0).id;
    wide.q = bellQ(0.6);
    const auto e = ops::paintBands(x.doc(), x.store.ids(), {t, x.eq().id}, std::span(&wide, 1), "wider");
    REQUIRE(e.ok());
    wider.commands.push_back(e->command);
  }
  x.track = one;
  const auto another = ops::addDevice(x.doc(), x.store.ids(), one, "module:utility", DeviceKind::AudioEffect, kAppend);
  REQUIRE(another.ok());
  wider.commands.push_back(another->command);
  x.must(wider);
  CHECK(x.link->oldParamSlots() == kept + 2);
  x.run(0.15);
  CHECK(x.now() == doctest::Approx(was).epsilon(0.02).scale(10.0));
  x.settle();
  CHECK(x.now() == doctest::Approx(was - 8.0).epsilon(0.02).scale(10.0));
  x.ticks(30);
  CHECK(x.link->oldParamSlots() == 0);
}

TEST_CASE("VS.49 slots of a graph's own: with no room left for lanes the document's own come first") {
  const auto lanes = [](const Rig& x) { return static_cast<uint32_t>(findTrackPtr(x.doc(), x.track)->lanes.size()); };
  uint32_t n = 0;
  {
    Rig x;
    x.two();
    n = lanes(x);
    REQUIRE(n >= 2);
  }
  Rig x(false, false, n);  // just the lanes that two bands have
  x.two();
  REQUIRE(lanes(x) == n);
  const auto lower = [&] {  // both bands deeper, and one more module: the lanes that play now would come on top
    const PaintEq e = x.eq();
    std::vector<ops::PaintBandEdit> edits(2);
    for (size_t i = 0; i < 2; ++i) edits[i].band = e.bands.at(i).id, edits[i].stretches.emplace_back().gain = held(-9.0);
    const auto deeper = ops::paintBands(x.doc(), x.store.ids(), {x.track, e.id}, edits, "deeper");
    const auto more = ops::addDevice(x.doc(), x.store.ids(), x.track, "module:utility", DeviceKind::AudioEffect, kAppend);
    REQUIRE(deeper.ok());
    REQUIRE(more.ok());
    x.must(Batch{"deeper", {deeper->command, more->command}});
  };
  x.heard("both deeper", -12.0, -18.0, lower);
  x.heard("Undo", -18.0, -12.0, [&] { x.undo(); });
}

TEST_CASE("VS.49 slots of a graph's own: with machine code, which a graph waits for" * doctest::test_suite("slow")) {
  Rig x(false, true);
  x.two();
  const uint64_t held = x.link->stats().heldForJit;
  x.heard("one of two goes", -12.0, -12.0, [&] { x.send(x.one(-12.0)); });
  CHECK(x.link->stats().heldForJit > held);
  x.heard("Undo", -12.0, -12.0, [&] { x.undo(); });
  x.heard("to another level", -12.0, -18.0, [&] { x.stroke(-6.0); });
  CHECK(x.link->jitStats().errors == 0);
}

TEST_CASE("VS.49 slots of a graph's own: a graph that takes a second, on its thread, and an edit in the middle of it" * doctest::test_suite("slow")) {
  Rig x(true);
  x.two();
  x.link->flush();
  x.run(0.2);
  x.link->slowCompiles(1.0);
  const auto pace = [&](double seconds) {  // as a device does, with a UI that looks 60 times a second
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 1; i <= static_cast<int>(seconds * 60.0); ++i) {
      x.run(1.0 / 60.0);
      (void)x.link->playhead();
      std::this_thread::sleep_until(t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(i / 60.0)));
    }
  };
  const size_t from = x.out.size();
  x.send(x.one(-12.0));
  pace(0.5);  // (its compile has begun)
  x.undo();
  pace(3.0);
  // (Asked more than once: for some time after a compile its thread tidies up every 100 ms, and what has landed is not known while it does.)
  bool landed = x.link->editsLanded();
  for (int i = 0; i < 30 && !landed; ++i) pace(1.0 / 60.0), landed = x.link->editsLanded();
  CHECK(landed);
  const auto [low, high] = x.range(from - 240, x.out.size());
  CHECK(low > -13.0);
  CHECK(high < -11.0);
  CHECK(x.link->oldParamSlots() == 0);
}
