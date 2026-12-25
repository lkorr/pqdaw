// VS.54: the Visualizer while a song's plugins are still being made (PluginPool "deferred": one per presented frame, on the UI thread,
// each followed by a compile). What no plugin on its way touches has its picture at once; a track that waits for one, and all that hears
// it, is not printed before what plays has the plugin.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "pq/app/plugin_pool.h"
#include "pq/document/edit_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"
#include "visualizer_rig.h"

using namespace visualizer_rig;
using pq::plugins::PluginFormat;

namespace {

constexpr double kHalved = 0.25;  // pq_test_fx's gain param (0.5: unity): a quarter of the power

struct Arriving : Rig {
  Arriving() {
    config = [](LinkConfig& c) { c.deferPluginCreate = true; };
  }
  DeviceId fx(TrackId t, double gain = kHalved, bool installed = true) {
    plugins::PluginDescriptor d = pqt::describeOne(pqt::fxPath(PluginFormat::Clap));
    REQUIRE_FALSE(d.uid.empty());
    if (!installed) d.path += ".gone", d.uid += ".gone";
    auto e = ops::addPluginDevice(*store.current(), store.ids(), t, app::pluginRefOf(d), false, kAppend);
    apply(e);
    const DeviceId id = e->devices.at(0);
    dispatch(SetDeviceParam{id, pluginParamName(1), gain});
    return id;
  }
  size_t pending() const { return link->pluginPool()->pendingCount(); }
  // The app's pump makes the next plugin (a frame was presented since the last one), and asks for a compile.
  void arrive() {
    const size_t before = pending();
    REQUIRE(before > 0);
    link->pluginFramePresented();
    for (int i = 0; i < 4000 && pending() == before; ++i) {
      (void)link->pumpPlugins();
      if (pending() == before) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(pending() == before - 1);
  }
  // The UI thread is inside a plugin: audio plays, the compile thread and the analysis go on, nobody pumps the service.
  void away(double beats) {
    for (uint32_t k = 0, n = static_cast<uint32_t>(std::lround(beats * kBeat / kBlock)); k < n; ++k) block();
  }
};

}  // namespace

TEST_CASE("VS.54 service: while ten plugins arrive one after the other, a track without one is printed as if there were none") {
  constexpr int kPlugins = 10;
  struct First {
    int64_t column = -1;     // of Plain, of its first picture
    std::vector<int> after;  // plugins that had arrived when a track's first column was there (Plain, then those with one)
  };
  const auto open = [&](bool plugins) {
    Arriving x;
    std::vector<TrackId> tracks{x.tone(0, "Plain")};
    for (int i = 0; i < kPlugins; ++i) {
      tracks.push_back(x.tone(static_cast<uint16_t>(1 + i % 7), "With " + std::to_string(i)));
      if (plugins) (void)x.fx(tracks.back());
    }
    x.start();
    REQUIRE(x.pending() == (plugins ? kPlugins : 0));
    x.link->play(0);
    x.svc->look(true);
    First out;
    out.after.assign(tracks.size(), -1);
    const auto look = [&](int arrived) {
      for (size_t i = 0; i < tracks.size(); ++i)
        if (out.after[i] < 0 && x.count(tracks[i], 0, 16 * kBar) > 0) out.after[i] = arrived;
    };
    for (int k = 1; k <= kPlugins; ++k) {
      if (plugins) x.arrive();  // … and the compile it asked for waits (debounceMs)
      x.beats(0.05);            // the one turn of the UI thread before the next one is made
      look(k);
      x.away(0.15);
      x.flush();  // meanwhile the compile ends
      x.away(0.05);
    }
    x.beats(1.0);
    look(kPlugins + 1);
    REQUIRE(x.count(tracks[0], 0, 16 * kBar, &out.column) > 0);
    return out;
  };
  const First with = open(true), without = open(false);
  std::string all;
  for (const int f : with.after) all += " " + std::to_string(f);
  MESSAGE("first pictures after so many plugins (Plain, then the tracks in the order they are made):" << all << "; none in the song: " << without.after[0]);
  CHECK(with.after[0] == without.after[0]);
  CHECK(with.column == without.column);
  for (int i = 0; i < kPlugins; ++i) {
    CHECK(with.after[static_cast<size_t>(1 + i)] > 0);
    // Their own plugin's compile, and what an analysis takes; not those of the tracks after them.
    CHECK(with.after[static_cast<size_t>(1 + i)] <= std::min(i + 2 + without.after[0], kPlugins + 1));
  }
}

namespace {

// The columns of [from, to) that carry a revision: how many, and the least and the most of channel c's power in them. What is up to date
// holds nothing of another sound. What an edit outdated may, at its end: it has landed a moment before that is known, and a column's
// windows reach beyond it (`end`: so many columns say nothing about the power).
constexpr int kReach = 16;  // a sixth of a second
struct Told {
  int64_t columns = 0, clean = 0;
  double least = 1e9, most = 0.0;
};
Told told(Rig& x, TrackId t, uint32_t c, uint32_t revision, Ticks from, Ticks to, int end = 0) {
  static constexpr Ticks kColumn = dsp::PrintStore::kColumnTicks;
  Told out;
  for (Ticks k = from; k < to; k += kColumn) {
    if (x.printedAt(t, k) != revision) continue;
    ++out.columns;
    bool clean = true;
    for (int j = 1; j <= end && clean; ++j) clean = x.printedAt(t, k + j * kColumn) == revision;
    if (!clean) continue;
    ++out.clean;
    const double p = x.at(t, c, k, k + kColumn);
    out.least = std::min(out.least, p), out.most = std::max(out.most, p);
  }
  return out;
}
// How many are up to date (an edit whose doing is known exactly raises what is printed next, not what must be there).
int64_t upToDate(Rig& x, TrackId t) {
  const uint32_t revision = x.revision(t);
  int64_t n = 0;
  for (Ticks k = 0; k < 16 * kBar; k += dsp::PrintStore::kColumnTicks) n += x.printedAt(t, k) >= revision ? 1 : 0;
  return n;
}
// The print of a track, for a check that fails: "from-to: revision, least to most power".
std::string line(Rig& x, TrackId t, uint32_t c) {
  static constexpr Ticks kColumn = dsp::PrintStore::kColumnTicks;
  std::string out;
  uint32_t was = 0;
  int64_t from = 0;
  double least = 1e9, most = 0.0;
  for (int64_t k = 0; k <= 4 * kBar / kColumn; ++k) {
    const uint32_t is = k < 4 * kBar / kColumn ? x.printedAt(t, k * kColumn) : 0;
    const double p = is != 0 ? x.at(t, c, k * kColumn, (k + 1) * kColumn) : 0.0;
    if (is != was) {
      if (was != 0) out += " [" + std::to_string(from) + "-" + std::to_string(k) + ": r" + std::to_string(was) + " " + std::to_string(least) + " to " + std::to_string(most) + "]";
      was = is, from = k, least = 1e9, most = 0.0;
    }
    least = std::min(least, p), most = std::max(most, p);
  }
  return out;
}
int64_t printed(Rig& x, uint32_t source) {
  const auto v = x.svc->prints().view();
  int64_t n = 0;
  for (int64_t c = 0; c < 16 * kBar / dsp::PrintStore::kColumnTicks; ++c) n += v.revision(source, c) != 0 ? 1 : 0;
  return n;
}

}  // namespace

TEST_CASE("VS.54 service: a track whose plugin is not made yet is not printed, nor what hears it; from the plugin's first sound on it is") {
  Arriving x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C"), d = x.tone(3, "D");
  const TrackId with = x.group({b, c}), without = x.group({d});
  (void)x.fx(b);
  x.start();
  REQUIRE(x.pending() == 1);
  x.link->play(0);
  x.svc->look(true);
  const uint32_t in = x.svc->chain(with, false)->before, other = x.svc->chain(without, false)->before;
  const uint32_t all = x.svc->chain(x.store.current()->master->id, false)->before;
  x.beats(2.0);
  for (const TrackId t : {a, c, d, without}) CHECK(x.count(t, 0, 4 * kBar) > 40);
  CHECK(printed(x, other) > 40);
  for (const TrackId t : {b, with}) CHECK(x.count(t, 0, 4 * kBar) == 0);
  CHECK(printed(x, in) == 0);
  CHECK(printed(x, all) == 0);
  x.arrive();  // it is made, and what plays does not have it yet
  x.beats(1.0);
  for (const TrackId t : {b, with}) CHECK(x.count(t, 0, 4 * kBar) == 0);
  CHECK(printed(x, in) == 0);
  x.flush();
  x.beats(2.0);
  const Told now = told(x, b, 1, x.revision(b), 0, 4 * kBar);
  CHECK(now.columns > 40);
  CHECK(now.columns == x.count(b, 0, 4 * kBar));
  CHECK(now.least > 0.9 * kHalved);
  CHECK(now.most < 1.1 * kHalved);
  CHECK(x.count(with, 0, 4 * kBar) > 40);
  CHECK(printed(x, in) > 40);
  CHECK(printed(x, all) > 40);
  // Nobody asks any more: another turn posts nothing, and A has no hole.
  int64_t first = 0;
  const int64_t n = x.count(a, 0, 4 * kBar, &first);
  CHECK(n >= 4 * 48);
  for (int64_t k = first; k < first + n; ++k) REQUIRE(x.printedAt(a, k * dsp::PrintStore::kColumnTicks) != 0);
}

TEST_CASE("VS.54 service: a plugin added to a track that plays outdates its print once more when it is made") {
  Arriving x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B");
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(0);
  x.beats(2.0);
  const uint32_t a0 = x.revision(a), b0 = x.revision(b);
  (void)x.fx(b);
  REQUIRE(x.pending() == 1);
  x.landed();
  x.beats(1.0);  // passed by: what is heard is the sound from before the edit
  CHECK(x.revision(b) > b0);
  x.arrive();
  x.beats(0.5);
  x.landed();
  x.beats(2.0);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  const Told was = told(x, b, 1, b0, kPpq / 4, 8 * kPpq, kReach), now = told(x, b, 1, x.revision(b), 0, 8 * kPpq - kPpq / 8);
  CAPTURE(line(x, b, 1));
  CHECK(was.columns > 3 * 48);
  CHECK(was.clean > 2 * 48);
  CHECK(was.least > 0.8);
  CHECK(now.clean > 24);
  CHECK(now.most < 1.1 * kHalved);
  CHECK(was.columns + now.columns == x.count(b, kPpq / 4, 8 * kPpq - kPpq / 8));  // (no third one)
  CHECK(x.revision(a) == a0);
}

TEST_CASE("VS.54 service: an edit of a track while plugins arrive is printed as before until it plays, and then at once") {
  Arriving x;
  const TrackId a = x.tone(0, "A");
  const DeviceId own = x.fx(a);
  for (uint16_t c = 1; c < 5; ++c) (void)x.fx(x.tone(c, "With " + std::to_string(c)));
  x.start();
  REQUIRE(x.pending() == 5);
  x.svc->look(true);
  x.arrive();  // A's: the oldest
  x.landed();
  x.link->play(0);
  x.beats(1.0);
  const uint32_t r0 = x.revision(a);
  x.dispatch(SetDeviceActive{own, false});
  x.arrive();
  x.beats(1.0);  // neither plays yet
  const uint32_t r1 = x.revision(a);
  CHECK(r1 > r0);
  CHECK(told(x, a, 0, r1, 0, 4 * kBar).columns == 0);
  x.flush();   // both do
  x.arrive();  // … and the next one does not
  x.beats(1.5);
  CHECK_FALSE(x.link->editsLanded());
  CHECK(told(x, a, 0, r1, 0, 4 * kBar).columns > 40);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  const Told was = told(x, a, 0, r0, kPpq / 4, 3 * kPpq, kReach), now = told(x, a, 0, r1, 0, 3 * kPpq + kPpq / 4);
  CAPTURE(line(x, a, 0));
  CHECK(was.clean > 30);
  CHECK(now.clean > 24);
  CHECK(was.most < 1.1 * kHalved);
  CHECK(now.least > 0.8);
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
};

}  // namespace

TEST_CASE("VS.54 service: what waits for a JIT image holds back what was edited since, not a track nothing was done to") {
  Gate gate;  // (outlives the link)
  Arriving x;
  x.config = [&](LinkConfig& c) {
    c.deferPluginCreate = true;
    c.jit = true;
    c.interpretBudget = 1e-9f;  // every unit counts as heavy: an edit keeps the old JIT image playing until its own is built
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = &gate;
  };
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B");
  const DeviceId lat = test_blocks::appendAfter(x.store, a, "atom:latency");
  (void)x.fx(b);
  x.start();
  const bool ready = x.link->waitForJit(120.0);
  gate.set(false);
  const uint64_t held = x.link->stats().heldForJit;
  x.arrive();
  x.flush();
  const bool waits = x.link->stats().heldForJit > held;
  x.link->play(0);
  x.svc->look(true);
  x.beats(1.5);
  const int64_t a1 = x.count(a, 0, 4 * kBar), b1 = x.count(b, 0, 4 * kBar);
  const uint32_t r0 = x.revision(a);
  x.dispatch(SetDeviceSetting{lat, "frames", 480.0});
  x.flush();
  x.beats(1.5);
  const uint32_t r1 = x.revision(a);
  const int64_t early = told(x, a, 0, r1, 0, 4 * kBar).columns;
  gate.set(true);  // (before a check can end the case: the link waits for its JIT thread)
  REQUIRE(ready);
  REQUIRE(waits);
  CHECK(a1 > 40);
  CHECK(b1 == 0);
  CHECK(r1 > r0);
  CHECK(early == 0);
  REQUIRE(x.link->waitForJit(120.0));
  x.beats(1.5);
  CHECK(x.link->editsLanded());
  CHECK(told(x, a, 0, r1, 0, 4 * kBar).columns > 40);
  const Told now = told(x, b, 1, x.revision(b), 0, 4 * kBar);
  CHECK(now.columns > 40);
  CHECK(now.most < 1.1 * kHalved);
}

TEST_CASE("VS.54 service: a plugin that is switched off, or in a group or on a track that is, is not waited for; nor one that did not load") {
  Arriving x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C"), d = x.tone(3, "D"), gone = x.tone(4, "Gone");
  const TrackId in = x.group({c, d});
  const DeviceId off = x.fx(a);
  x.dispatch(SetDeviceActive{off, false});
  auto grouped = ops::groupDevices(*x.store.current(), x.store.ids(), std::vector<DeviceId>{x.fx(b)});
  x.apply(grouped);
  x.dispatch(SetDeviceActive{grouped->devices.at(0), false});
  (void)x.fx(c);
  x.dispatch(SetTrackActive{c, false});
  x.start();
  x.link->play(0);
  x.svc->look(true);
  x.beats(1.5);
  for (const TrackId t : {a, b, d, in, gone}) CHECK(x.count(t, 0, 4 * kBar) > 40);
  const uint32_t a0 = x.revision(a), b0 = x.revision(b), in0 = x.revision(in);
  while (x.pending() > 0) x.arrive(), x.flush(), x.beats(0.5);  // (or they are not made at all before they are switched on)
  x.beats(1.0);
  CHECK(x.revision(a) == a0);
  CHECK(x.revision(b) == b0);
  CHECK(x.revision(in) == in0);
  CHECK(told(x, a, 0, a0, 0, 4 * kBar).least > 0.9);
  x.dispatch(SetDeviceActive{off, true});
  while (x.pending() > 0) x.arrive();
  x.landed();
  x.beats(1.5);
  CHECK(x.revision(a) > a0);
  const Told on = told(x, a, 0, x.revision(a), 0, 4 * kBar);
  CHECK(on.columns > 40);
  CHECK(on.most < 1.1 * kHalved);
  // One that is not installed: while nobody has tried the track waits, then it sounds without it.
  (void)x.fx(gone, kHalved, false);
  REQUIRE(x.pending() == 1);
  x.landed();
  x.beats(0.5);
  const uint32_t without = x.revision(gone);
  CHECK(told(x, gone, 4, without, 0, 4 * kBar).columns == 0);
  x.arrive();
  x.landed();
  x.beats(1.5);
  CHECK(x.link->pluginPool()->missing().size() == 1);
  const Told now = told(x, gone, 4, x.revision(gone), 0, 4 * kBar);
  CHECK(now.columns > 40);
  CHECK(now.least > 0.9);
}

TEST_CASE("VS.54 service: a compile that fails holds back what it is for, not the other tracks; and those until one works") {
  enum { Open, Opened, Another } window = Open;
  bool refused = false;  // it is made, and the engine does not take it
  SUBCASE("the window was open") {}
  SUBCASE("the window was open, the program is refused") { refused = true; }
  SUBCASE("it is opened afterwards") { window = Opened; }
  SUBCASE("it is opened for the first time") { window = Another; }
  SUBCASE("it is opened for the first time, the program was refused") { window = Another, refused = true; }
  Arriving x;
  const TrackId a = x.tone(0, "A"), b = x.tone(1, "B"), c = x.tone(2, "C");
  const TrackId in = x.group({b});
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  x.link->play(0);
  x.beats(1.0);
  const uint32_t b0 = x.revision(b), in0 = x.revision(in);
  if (refused) x.link->failNextPublish();
  else x.link->failNextCompile();
  const DeviceId more = test_blocks::appendAfter(x.store, b, "atom:latency");
  x.flush();
  REQUIRE_FALSE(x.link->editsLanded());
  x.beats(1.0);
  const uint32_t b1 = x.revision(b);
  CHECK(b1 > b0);
  CHECK(told(x, b, 1, b1, 0, 4 * kBar).columns == 0);
  CHECK(told(x, b, 1, b0, kPpq + kPpq / 2, 4 * kBar).columns > 10);  // (what plays on is printed on, as what it is)
  CHECK(told(x, in, 1, in0, kPpq + kPpq / 2, 4 * kBar).columns > 10);
  if (window == Opened) {
    x.svc->look(false);
    x.beats(0.5);
    x.svc->look(true);
  } else if (window == Another) {
    x.svc.reset();
    VisualizerService::Options o;
    o.thread = false;
    x.svc = std::make_unique<VisualizerService>(*x.link, x.store.current(), o);
    x.svc->look(true);
  }
  x.beats(0.5);
  // An edit of another track that needs no compile plays at once, and is printed at once.
  const int64_t c0 = upToDate(x, c);
  x.dispatch(SetTrackVolume{c, 6.0f});
  x.beats(1.5);
  CHECK(told(x, a, 0, x.revision(a), 0, 4 * kBar).columns > 60);
  CAPTURE(line(x, c, 2));
  CHECK(upToDate(x, c) > c0 + 40);
  CHECK(told(x, b, 1, x.revision(b), 0, 4 * kBar).columns == 0);
  x.dispatch(SetDeviceSetting{more, "frames", 480.0});  // the next one works, and lands all
  x.landed();
  x.beats(1.5);
  CHECK(told(x, b, 1, x.revision(b), 0, 4 * kBar).columns > 40);
  CHECK(told(x, in, 1, x.revision(in), 0, 4 * kBar).columns > 40);
}

TEST_CASE("VS.54 link: what a compile holds back for its JIT image has not landed, whenever it is asked, also with the next compile on its way" * doctest::test_suite("slow")) {
  Gate gate;  // (outlives the link)
  Arriving x;
  x.config = [&](LinkConfig& c) {
    c.compileThread = true;
    c.debounceMs = 0.0f;
    c.jit = true;
    c.interpretBudget = 1e-9f;
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = &gate;
  };
  const DeviceId a = test_blocks::appendAfter(x.store, x.tone(0, "A"), "atom:latency"), b = test_blocks::appendAfter(x.store, x.tone(1, "B"), "atom:latency");
  x.start();
  REQUIRE(x.link->waitForJit(120.0));
  x.run(16);
  using Clock = std::chrono::steady_clock;
  int wrong = 0, both = 0;
  for (int i = 0; i < 40; ++i) {
    CAPTURE(i);
    for (const auto until = Clock::now() + std::chrono::seconds(20); !x.link->editsLanded() && Clock::now() < until; std::this_thread::sleep_for(std::chrono::milliseconds(1)))
      x.flush(), x.run(4);  // (its image is handed over by another thread, and taken by a block)
    REQUIRE(x.link->editsLanded());
    const uint64_t before = x.link->stats().compiles;
    gate.set(false);
    x.dispatch(SetDeviceSetting{a, "frames", 100.0 + i});
    const uint64_t ask = x.link->compilesAsked();
    // The next one is asked for at another moment of the first one each time.
    for (const auto until = Clock::now() + std::chrono::microseconds(100 * i); Clock::now() < until;) wrong += x.link->landedUpTo() >= ask ? 1 : 0;
    x.dispatch(SetDeviceSetting{b, "frames", 100.0 + i});
    for (const auto until = Clock::now() + std::chrono::milliseconds(20); Clock::now() < until;) wrong += x.link->landedUpTo() >= ask ? 1 : 0;
    x.link->flush();
    wrong += x.link->landedUpTo() >= ask ? 1 : 0;
    both += x.link->stats().compiles - before >= 2 ? 1 : 0;
    gate.set(true);
    REQUIRE(x.link->waitForJit(120.0));
    x.run(16);
  }
  MESSAGE("said too early " << wrong << " times; the second compile was asked for while the first one ran, or after it: " << both << " of 40");
  CHECK(wrong == 0);
  CHECK(both > 0);  // (how often depends on what else the PC does)
}
