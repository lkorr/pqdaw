// VS.52: only what the effects of a group or of the master add is heard (VisualizerPort::hearAdded), through the playback link: who goes
// into the chain and how late is the service's to know, also after an edit; as loud as in the mix; what it does not touch, and what ends
// it. What it does to a sound: tests/dsp/test_chain_solo.cpp; its fades and its limit: tests/engine/test_added_solo.cpp.

#include <doctest/doctest.h>

#include <cmath>
#include <condition_variable>
#include <mutex>
#include <vector>

#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "visualizer_rig.h"

using namespace pq;
using namespace pq::doc;
using namespace visualizer_rig;

namespace {

// Within that part of `v` itself. (Approx alone adds 1 to it first: of something this quiet, silence would pass.)
doctest::Approx about(double v, double part) { return doctest::Approx(v).epsilon(part).scale(0.0); }

struct Alone : Rig {
  std::vector<float> heard;  // left, of the last listen()
  TrackId master() const { return store.current()->master->id; }
  void look() {
    start();
    svc->look(true);
    beats(1.0);
  }
  void listen(double b) {
    heard.clear();
    for (auto n = static_cast<uint32_t>(std::lround(b * kBeat / kBlock)); n > 0; --n) {
      block();
      heard.insert(heard.end(), l.begin(), l.end());
      if (n % 16 == 0) (void)svc->work();
    }
  }
  // The level of `hz` in there; 1 = a tone of the rig.
  double level(double hz) const {
    double re = 0.0, im = 0.0;
    const auto n = static_cast<double>(heard.size());
    for (size_t i = 0; i < heard.size(); ++i) {
      const double w = 1.0 - std::cos(6.283185307179586 * static_cast<double>(i) / n), a = 6.283185307179586 * hz / kSr * static_cast<double>(i);
      re += w * heard[i] * std::cos(a), im += w * heard[i] * std::sin(a);
    }
    return 2.0 * std::sqrt(re * re + im * im) / n / kAmp;
  }
  double all() const {
    double p = 0.0;
    for (const float x : heard) p += static_cast<double>(x) * x;
    return std::sqrt(2.0 * p / static_cast<double>(heard.size())) / kAmp;
  }
  // Heard alone from now on, and it has faded over: until AddedSolo::kLearnSeconds of the rings are there (the master's can be new:
  // nobody looked at it), the mix is heard.
  void alone(TrackId t) {
    svc->hearAdded(t);
    CHECK(svc->addedHeard() == t);
    beats(0.8);  // (0.4 s)
    listen(1.0);
  }
};

}  // namespace

TEST_CASE("VS.52 service: a group that adds nothing is silent, however late its members and its chain are; then the mix is back") {
  Alone x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  double volume = 0.0;
  SUBCASE("nothing in it") {}
  SUBCASE("a volume") { volume = -9.0; }
  SUBCASE("a latent block and a volume") {
    volume = -9.0;
    const DeviceId lat = test_blocks::appendAfter(x.store, g, "atom:latency");
    x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 4801.0));
  }
  SUBCASE("members that arrive at different times") {
    const DeviceId lat = test_blocks::appendAfter(x.store, a, "atom:latency");
    x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 4801.0));
  }
  if (volume != 0.0) x.dispatch(SetTrackVolume{g, static_cast<float>(volume)});
  x.look();
  const uint32_t revision = x.revision(a), ofGroup = x.revision(g);
  x.listen(1.0);
  const double was[3] = {x.level(kHz[0]), x.level(kHz[4]), x.level(kHz[6])};
  CHECK(was[0] == about(std::pow(10.0, volume / 20.0), 0.02));
  CHECK(was[2] == about(1.0, 0.02));
  x.alone(g);
  CHECK(x.all() < 0.003);
  // The master has nothing in it either.
  x.alone(x.master());
  CHECK(x.all() < 0.003);
  x.svc->hearAdded({});
  CHECK_FALSE(x.svc->addedHeard().valid());
  x.beats(0.5);
  x.listen(1.0);
  CHECK(x.level(kHz[0]) == about(was[0], 0.002));
  CHECK(x.level(kHz[4]) == about(was[1], 0.002));
  CHECK(x.level(kHz[6]) == about(was[2], 0.002));
  CHECK(x.revision(a) == revision);  // (no print is outdated by it)
  CHECK(x.revision(g) == ofGroup);
  (void)b, (void)c;
}

TEST_CASE("VS.52 service: a drive's harmonics alone, as loud as the master's fader leaves them; the tracks beside the group are not heard") {
  Alone x;
  const TrackId a = x.tone(0, "A"), c = x.tone(6, "C");
  const TrackId g = x.group({a});
  (void)test_blocks::addModule(x.store, g, "saturator");
  x.dispatch(SetTrackVolume{a, 6.0f});  // (hot into it: a third harmonic there is something to measure of)
  x.dispatch(SetTrackVolume{x.master(), -6.0f});
  x.look();
  x.listen(1.0);
  const double third = x.level(3.0 * kHz[0]), own = x.level(kHz[0]), other = x.level(kHz[6]);
  REQUIRE(third > 0.003);
  x.alone(g);
  MESSAGE("the third harmonic " << 20.0 * std::log10(x.level(3.0 * kHz[0]) / third) << " dB of what it was, the tone itself " << 20.0 * std::log10(x.level(kHz[0]) / own) << " dB");
  CHECK(x.level(3.0 * kHz[0]) == about(third, 0.1));
  CHECK(x.level(kHz[0]) < 0.02 * own);
  CHECK(x.level(kHz[6]) < 0.005 * other);
  (void)c;
}

TEST_CASE("VS.52 service: the chain gets later, a member goes, while it is heard: silent again; the group goes: the mix") {
  Alone x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  x.look();
  x.alone(g);
  CHECK(x.all() < 0.003);
  const DeviceId lat = test_blocks::appendAfter(x.store, g, "atom:latency");
  x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 2000.0));
  x.landed();
  CHECK(x.svc->addedHeard() == g);
  x.beats(1.0);
  x.listen(1.0);
  CHECK(x.all() < 0.003);
  x.dispatch(RemoveTrack{b});
  x.landed();
  x.beats(1.0);
  x.listen(1.0);
  CHECK(x.svc->addedHeard() == g);
  CHECK(x.all() < 0.003);
  x.dispatch(RemoveTrack{g});
  x.landed();
  CHECK_FALSE(x.svc->addedHeard().valid());
  x.beats(0.5);
  x.listen(1.0);
  CHECK(x.level(kHz[6]) == about(1.0, 0.02));
  (void)a, (void)c;
}

TEST_CASE("VS.52 service: an edit that does not play yet leaves what is heard alone as it is, from the edit on; and once it plays it is right") {
  Alone x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  const DeviceId drive = test_blocks::addModule(x.store, g, "saturator");
  x.dispatch(SetTrackVolume{a, 6.0f}), x.dispatch(SetTrackVolume{b, 6.0f});
  x.look();
  x.listen(1.0);
  const double dryB = x.level(kHz[4]), dryC = x.level(kHz[6]);
  x.alone(g);
  const double third = x.level(3.0 * kHz[0]);  // of what the drive adds
  REQUIRE(third > 0.003);
  REQUIRE(x.level(kHz[4]) < 0.1 * dryB);
  bool same = false;  // what it adds, also when the edit plays
  SUBCASE("a loud track leaves the group") { x.dispatch(MoveTrack{b, {}}); }
  SUBCASE("a track comes into the group") { x.dispatch(MoveTrack{c, g}); }
  SUBCASE("a new track beside the group") { (void)x.tone(2, "New"), same = true; }
  SUBCASE("the drive is switched off, while a track beside the group needs a longer ring") {
    x.dispatch(SetTrackDelay{c, 1000.0f});
    x.flush();  // (that plays; its ring is made with the service's next turn, and then the group waits already)
    x.dispatch(SetDeviceActive{drive, false});
    x.beats(2.0);  // (the ring has to fill, and it learns anew)
  }
  for (int k = 0; k < 4; ++k) {  // nothing is compiled before flush(); not even a gap
    CAPTURE(k);
    x.listen(1.0);
    CHECK(x.level(3.0 * kHz[0]) == about(third, 0.1));
    CHECK(x.level(kHz[4]) < 0.1 * dryB);
    CHECK(x.level(kHz[6]) < 0.01 * dryC);
  }
  x.landed();
  x.beats(2.0);
  x.listen(2.0);
  CHECK(x.svc->addedHeard() == g);
  if (same) CHECK(x.level(3.0 * kHz[0]) == about(third, 0.1));
  CHECK(x.level(kHz[4]) < 0.1 * dryB);
  CHECK(x.level(kHz[6]) < 0.1 * dryC);
}

TEST_CASE("VS.52 service: S while an edit is on its way: what goes in is what plays, and it learns once more when the edit has landed") {
  Alone x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  x.look();
  SUBCASE("a track has left the group, which is not heard yet") {
    x.dispatch(MoveTrack{b, {}});
    x.alone(g);
    CHECK(x.all() < 0.003);
    x.landed();
    x.beats(1.0);
  }
  SUBCASE("the chain has just got later, and the service has not had its turn yet") {
    x.alone(x.master());  // (so that all the rings are there, and full of what was before)
    const DeviceId lat = test_blocks::appendAfter(x.store, g, "atom:latency");
    x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 2000.0));
    x.flush();
    for (int k = 0; k < 64; ++k) x.block();
    x.svc->hearAdded(g);
    x.beats(2.0);
  }
  SUBCASE("a group that does not play yet: the mix until then") {
    const TrackId fresh = x.group({c});
    x.svc->hearAdded(fresh);
    CHECK(x.svc->addedHeard() == fresh);
    x.beats(0.8);
    x.listen(1.0);
    for (const int k : {0, 4, 6}) CHECK(x.level(kHz[k]) == about(1.0, 0.02));
    x.landed();
    x.beats(1.0);
  }
  x.listen(1.0);
  CHECK(x.svc->addedHeard().valid());
  CHECK(x.all() < 0.003);
  (void)a;
}

namespace {

struct Gate {  // JIT builds wait here while it is shut
  std::mutex m;
  std::condition_variable cv;
  bool open = true;
  static void wait(void* self) {
    Gate& g = *static_cast<Gate*>(self);
    std::unique_lock lock(g.m);
    g.cv.wait(lock, [&] { return g.open; });
  }
  void set(bool on) {
    {
      std::lock_guard lock(m);
      open = on;
    }
    cv.notify_all();
  }
  void holds(LinkConfig& c) {
    c.jit = true;
    c.interpretBudget = 1e-9f;  // every unit counts as heavy: an edit keeps the old JIT image playing until its own is built
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = this;
  }
};

}  // namespace

TEST_CASE("VS.52 service: a track leaves the group in a compile that holds an image: once that is there the track is not heard, without another edit") {
  Gate gate;  // (outlives the link)
  Alone x;
  x.config = [&](LinkConfig& c) { gate.holds(c); };
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  (void)test_blocks::addModule(x.store, g, "saturator");
  const DeviceId lat = test_blocks::appendAfter(x.store, c, "atom:latency");
  x.dispatch(SetTrackVolume{a, 6.0f}), x.dispatch(SetTrackVolume{b, 6.0f});
  x.look();
  const bool ready = x.link->waitForJit(120.0);
  x.beats(1.0);
  x.listen(1.0);
  const double dryB = x.level(kHz[4]);
  x.alone(g);
  const double third = x.level(3.0 * kHz[0]);
  gate.set(false);
  const uint64_t held = x.link->stats().heldForJit;
  x.dispatch(MoveTrack{b, {}}), x.dispatch(SetDeviceSetting{lat, "frames", 480.0});  // (one compile)
  x.flush();
  x.beats(1.0);
  const bool waits = x.link->stats().heldForJit > held;
  const bool landed = x.link->editsLanded();
  gate.set(true);  // (before a check can end the case: the link waits for its JIT thread)
  REQUIRE(ready);
  REQUIRE(third > 0.003);
  REQUIRE(waits);
  REQUIRE_FALSE(landed);
  REQUIRE(x.link->waitForJit(120.0));
  x.beats(1.5);
  CHECK(x.link->editsLanded());
  x.listen(2.0);
  CHECK(x.svc->addedHeard() == g);
  CHECK(x.level(3.0 * kHz[0]) > 0.003);
  CHECK(x.level(kHz[4]) < 0.1 * dryB);
}

TEST_CASE("VS.52 service: the group gets later in a compile that holds its image, and a track beside it is set back meanwhile: as before until that is there") {
  Gate gate;  // (outlives the link)
  Alone x;
  x.config = [&](LinkConfig& c) { gate.holds(c); };
  bool drives = false;
  SUBCASE("it adds nothing") {
    x.signal = [](uint32_t c, int64_t t) {  // noise: of a tone that stands still nobody hears how late it is
      auto h = static_cast<uint32_t>(t) * 2654435761u + c * 40503u;
      h ^= h >> 15, h *= 2246822519u, h ^= h >> 13;
      return static_cast<double>(h) / 2147483648.0 - 1.0;
    };
  }
  SUBCASE("a drive is in it") { drives = true; }
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  if (drives) (void)test_blocks::addModule(x.store, g, "saturator"), x.dispatch(SetTrackVolume{a, 6.0f});
  const DeviceId lat = test_blocks::appendAfter(x.store, g, "atom:latency");
  x.look();
  const bool ready = x.link->waitForJit(120.0);
  x.beats(1.0);
  const auto adds = [&] { return drives ? x.level(3.0 * kHz[0]) : x.all(); };
  x.alone(g);
  const double before = adds();
  gate.set(false);
  const uint64_t held = x.link->stats().heldForJit;
  x.dispatch(SetDeviceSetting{lat, "frames", 480.0});
  x.flush();
  x.beats(1.0);
  x.dispatch(SetTrackDelay{c, 1000.0f});  // (plays at once: the latencies are planned anew, with the one that is not heard yet, and C's ring is too short)
  x.flush();
  x.beats(2.0);
  x.listen(1.0);
  const double during = adds();
  const bool waits = x.link->stats().heldForJit > held, landed = x.link->editsLanded(), planned = x.link->sourceLatency(x.slot(g)) == 480.0;
  gate.set(true);  // (before a check can end the case)
  REQUIRE(ready);
  REQUIRE(waits);
  REQUIRE_FALSE(landed);
  REQUIRE(planned);
  REQUIRE(x.link->waitForJit(120.0));
  x.beats(2.0);
  CHECK(x.link->editsLanded());
  x.listen(1.0);
  CHECK(x.svc->addedHeard() == g);
  if (drives) {
    REQUIRE(before > 0.003);
    CHECK(during == about(before, 0.1));
    CHECK(adds() == about(before, 0.1));
  } else {
    CHECK(before < 0.003);
    CHECK(during < 0.003);
    CHECK(adds() < 0.003);
  }
}

TEST_CASE("VS.52 service: Track Delays of a second, of the group itself and of the one it is in: the rings reach far enough") {
  Alone x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({a, b});
  bool later = false;
  SUBCASE("the group") { x.dispatch(SetTrackDelay{g, 1000.0f}); }
  SUBCASE("in a group that is late too") {
    const TrackId outer = x.group({g, c});
    x.dispatch(SetTrackDelay{g, 1000.0f}), x.dispatch(SetTrackDelay{outer, 1000.0f});
  }
  SUBCASE("set while it is heard") { later = true; }
  x.look();
  x.beats(5.0);
  x.listen(1.0);
  CHECK(x.level(kHz[0]) == about(1.0, 0.02));
  x.svc->hearAdded(g);
  if (later) {
    x.beats(1.0);
    x.dispatch(SetTrackDelay{g, 1000.0f});
    x.landed();
  }
  x.beats(8.0);  // (rings that are new have to fill)
  x.listen(1.0);
  CHECK(x.svc->addedHeard() == g);
  CHECK(x.all() < 0.003);
}

TEST_CASE("VS.52 service: once it has faded out nothing is left of it: the master is listened to no more") {
  Alone x;
  const TrackId a = x.tone(0, "A");
  const TrackId g = x.group({a});
  x.look();
  x.link->play(0);
  x.beats(1.0);
  const auto transforms = [&] {  // in a beat
    const uint64_t was = x.svc->stats().transforms;
    x.beats(1.0);
    return x.svc->stats().transforms - was;
  };
  const uint64_t never = transforms();
  REQUIRE(never > 0);
  x.alone(g);
  CHECK(transforms() > never);  // (what leaves the master as well)
  x.svc->hearAdded({});
  x.beats(1.0);
  CHECK(transforms() == never);
}

TEST_CASE("VS.52 service: only a group's or the master's, only while somebody looks; it does not come back by itself") {
  Alone x;
  const TrackId a = x.tone(0, "A"), b = x.tone(4, "B");
  const TrackId g = x.group({a});
  x.start();
  x.svc->hearAdded(g);  // nobody looks
  CHECK_FALSE(x.svc->addedHeard().valid());
  x.svc->look(true);
  x.beats(1.0);
  x.svc->hearAdded(b);
  CHECK_FALSE(x.svc->addedHeard().valid());
  const auto mix = [&] {
    CHECK_FALSE(x.svc->addedHeard().valid());
    x.beats(0.5);
    x.listen(1.0);
    CHECK(x.level(kHz[4]) == about(1.0, 0.02));
  };
  SUBCASE("the window closes") {
    x.alone(g);
    CHECK(x.all() < 0.003);
    (void)x.svc->work();
    int told = 0;  // (the window of a tab that is put away still listens: its sign goes out)
    x.svc->changed = [&] { ++told; };
    x.svc->look(false);
    bool worked = false;
    SUBCASE("and opens again at once") {}
    SUBCASE("and the service's turn comes meanwhile") { worked = true; }
    if (worked) {
      (void)x.svc->work();
      CHECK(told == 1);
      mix();
    }
    x.svc->look(true);
    CHECK(told > 0);
    mix();
    x.svc->changed = nullptr;
  }
  SUBCASE("another device") {
    x.alone(g);
    REQUIRE(x.link->setSampleRate(96000.0).ok());
    x.flush();
    x.beats(0.5);
    CHECK_FALSE(x.svc->addedHeard().valid());
  }
}
