// VS.4 / VS.4b: the Visualizer's service and the EQs that are painted on (pq/document/paint_eq.h): an edit of one whose doing is
// known exactly outdates nothing, every column says which EQs it was heard through (VisualizerSource::paint), and what the
// window makes of an older one with that (eq_shape.h) is what the engine plays now. While an edit lands what is heard fills
// only what is not printed. The master's EQ is in no print, and an edit of it touches none. A group of three inputs with one
// steady tone each carries the EQ, so the level of every tone in every printed column is known.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../ui/thread_cpu.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules_imager.h"
#include "pq/document/paint_eq.h"
#include "visualizer_rig.h"

using namespace pq;
using namespace pq::doc;
using namespace visualizer_rig;
using views::visualizer::EqShape;

namespace {

constexpr Ticks kCol = dsp::PrintStore::kColumnTicks;
constexpr uint16_t kTones[] = {0, 2, 4};  // 200, 520, 1370 Hz

double dbOf(double p) { return 10.0 * std::log10(std::max(p, 1e-9)); }

struct Paint : Rig {
  TrackId a, b, c, g;
  Paint() {
    a = tone(kTones[0], "A"), b = tone(kTones[1], "B"), c = tone(kTones[2], "C");
    g = group({a, b, c});
  }
  // Returns the band.
  DeviceId paint(const PaintTarget& t, const ops::PaintBandEdit& e) {
    const auto made = ops::paintBands(*store.current(), store.ids(), t, std::span(&e, 1), "EQ");
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    dispatch(made->command);
    return made->devices.size() > 1 ? made->devices[1] : DeviceId{};
  }
  DeviceId line(const PaintTarget& t, double hz, double q, double db) {
    ops::PaintBandEdit e;
    e.hz = hz, e.q = q, e.gainDb = db;
    return paint(t, e);
  }
  void move(const PaintTarget& t, DeviceId band, double hz) {
    ops::PaintBandEdit e;
    e.band = band, e.hz = hz;
    (void)paint(t, e);
  }
  const views::PaintState& heardAt(TrackId t, uint32_t revision) {
    const auto& log = source(t).paint;
    REQUIRE(log != nullptr);
    REQUIRE(!log->empty());
    REQUIRE(log->front().revision <= revision);
    const views::PaintState* out = &log->front();
    for (const views::PaintState& s : *log)
      if (s.revision <= revision) out = &s;
    return *out;
  }
  // Its one EQ then; null: it had none.
  std::shared_ptr<const PaintEq> eqAt(TrackId t, uint32_t revision) {
    const auto& eqs = heardAt(t, revision).eqs;
    REQUIRE(eqs.size() <= 1);
    return eqs.empty() ? nullptr : eqs[0];
  }
  int loose = 0;  // columns worst() met that were printed while an edit landed
  // Every printed column of the group in [from, to): each tone as loud as the EQ of the column's revision makes it. Returns the
  // farthest off, dB; `n`: by revision, how many there are.
  double worst(Ticks from, Ticks to, std::vector<std::pair<uint32_t, int>>& n) {
    double out = 0.0;
    n.clear();
    loose = 0;
    for (Ticks k = from; k < to; k += kCol) {
      const uint32_t rev = printedAt(g, k);
      if (rev == 0) continue;
      if (rev == app::VisualizerService::kLooseRevision) {
        ++loose;
        continue;
      }
      if (n.empty() || n.back().first != rev) n.push_back({rev, 0});
      ++n.back().second;
      const auto eq = eqAt(g, rev);
      for (const uint32_t ch : kTones) {
        const double is = dbOf(at(g, ch, k, k + kCol)), should = eq == nullptr ? 0.0 : dbOf(gain(*eq, ch));
        const double off = std::fabs(is - should);
        if (off > out) {
          out = off;
          CAPTURE(static_cast<double>(k) / kPpq);
          INFO("revision " << rev << ", channel " << ch << ": " << is << " dB, should be " << should);
          CHECK(off < 1.0);
        }
      }
    }
    return out;
  }
  // At the end of `t`: a block that says it is `frames` late.
  DeviceId late(TrackId t, std::string patch, double frames) {
    const DeviceId d = test_blocks::appendAfter(store, t, std::move(patch));
    test_blocks::dispatchEdit(store, ops::setDeviceSetting(*store.current(), d, "frames", frames));
    return d;
  }
  // … in a group, with a way round it: an echo.
  DeviceId echo(TrackId t, double frames) {
    const DeviceId d = late(t, "atom:latency", frames), one[] = {d};
    test_blocks::dispatchEdit(store, ops::groupDevices(*store.current(), store.ids(), one));
    const DeviceId box = findDevice(*store.current(), d).device->group;
    REQUIRE(box.valid());
    Wire by;
    by.id = store.ids().wire();
    by.from = by.to = box;
    by.port = std::string(kGroupInPort), by.param = std::string(kGroupOutPort);
    by.law = WireLaw::Raw;
    dispatch(AddWire{by});
    return box;
  }
  // What the window multiplies a tone's power by.
  static double gain(const PaintEq& eq, uint32_t ch) {
    const EqShape shape(eq, kSr);
    REQUIRE(shape.still() != nullptr);
    return shape.still()[static_cast<size_t>(dsp::sourceRowOf(static_cast<float>(kHz[ch])))];
  }
};

}  // namespace

TEST_CASE("VS.4 revisions: an edit of the paint EQ alone is told apart, on the track that has it and on no other") {
  Paint x;
  app::RevisionTracker tracker;
  CHECK(tracker.changed(x.store.current()).empty());
  const std::pair<TrackId, const char*> names[] = {{x.a, "a"}, {x.b, "b"}, {x.c, "c"}, {x.g, "g"}};
  // What changed; in brackets what only its paint EQ did.
  auto outdated = [&] {
    const std::vector<uint32_t> all = tracker.changed(x.store.current()), only = tracker.takePaintOnly();
    std::string s;
    for (const uint32_t id : all)
      for (const auto& [t, n] : names)
        if (t.value == id) s += (s.empty() ? "" : " ") + (std::binary_search(only.begin(), only.end(), id) ? "(" + std::string(n) + ")" : std::string(n));
    for (const uint32_t id : only) CHECK(std::binary_search(all.begin(), all.end(), id));
    return s;
  };
  const DeviceId low = x.line(x.a, 200.0, 1.0, -9.0);  // the EQ, with one band
  const DeviceId eq = paintEqOf(*x.store.current(), x.a);
  CHECK(outdated() == "(a) g");                        // (the group's sum is another one, and not by an EQ of its own)
  x.move(x.a, low, 300.0);
  CHECK(outdated() == "(a) g");
  (void)x.line(x.a, 2000.0, 1.0, 4.0);
  CHECK(outdated() == "(a) g");
  (void)x.line(x.g, 500.0, 1.0, 6.0);
  CHECK(outdated() == "(g)");
  x.move(x.a, low, 200.0);
  x.dispatch(SetTrackDelay{x.a, 1.0f});  // both at once
  CHECK(outdated() == "a g");
  x.dispatch(SetTrackDelay{x.b, 1.0f});
  CHECK(outdated() == "b g");
  for (const Command& c : {Command{SetTrackVolume{x.b, -6.0f}}, Command{SetTrackPan{x.b, -0.5f}}}) {  // (VS.34: as exact as the EQ)
    x.dispatch(c);
    CHECK(outdated() == "(b) g");
  }
  x.dispatch(RenameTrack{x.a, "Another"});
  CHECK(outdated() == "");
  // Any other device outdates when it comes. What the EQ before it does then is still told apart where the device lets it pass
  // (VS.46: one that is only late does: the case below); where it does not, the EQ's edits are the track's again.
  const DeviceId own = test_blocks::appendAfter(x.store, x.b, "atom:latency");
  CHECK(own.valid());
  CHECK(outdated() == "b g");
  const DeviceId after = test_blocks::appendAfter(x.store, x.a, "atom:latency");
  CHECK(after.valid());
  CHECK(outdated() == "a g");
  x.move({x.a, eq}, low, 250.0);
  CHECK(outdated() == "(a) g");
  CHECK(test_blocks::addModule(x.store, x.a, "compressor").valid());
  CHECK(outdated() == "a g");
  x.move({x.a, eq}, low, 260.0);
  CHECK(outdated() == "a g");
  // Undone up to where there was no compressor.
  REQUIRE(x.store.undo());
  REQUIRE(x.store.undo());
  CHECK(outdated() == "a g");
  x.move({x.a, eq}, low, 270.0);
  CHECK(outdated() == "(a) g");
}

TEST_CASE("VS.4b revisions: the user's own EQs, two of them, and one before gains; not one before a compressor; never the master's") {
  Paint x;
  app::RevisionTracker tracker;
  CHECK(tracker.changed(x.store.current()).empty());
  auto outdated = [&] {
    const std::vector<uint32_t> all = tracker.changed(x.store.current()), only = tracker.takePaintOnly();
    std::string s;
    for (const uint32_t id : all) s += id == x.a.value ? "a" : id == x.g.value ? "g" : "?";
    return s + "|" + std::string(only.size(), '+');
  };
  const DeviceId first = test_blocks::addModule(x.store, x.a, "eq");
  CHECK(outdated() == "ag|+");
  const DeviceId second = test_blocks::addModule(x.store, x.a, "eq");
  CHECK(outdated() == "ag|+");
  (void)x.line({x.a, first}, 300.0, 1.0, -6.0);
  CHECK(outdated() == "ag|+");
  (void)test_blocks::addModule(x.store, x.a, "utility");
  CHECK(outdated() == "ag|");
  (void)x.line({x.a, second}, 300.0, 1.0, -6.0);
  CHECK(outdated() == "ag|+");
  (void)test_blocks::addModule(x.store, x.a, "compressor");
  CHECK(outdated() == "ag|");
  (void)x.line({x.a, first}, 700.0, 1.0, -6.0);
  CHECK(outdated() == "ag|");
  // The master's: made, moved, automated, deleted.
  const TrackId master = x.store.current()->master->id;
  const DeviceId band = x.line(master, 1000.0, 1.0, -6.0);
  CHECK(outdated() == "|");
  x.move(master, band, 2000.0);
  CHECK(outdated() == "|");
  ops::PaintBandEdit stroke;
  stroke.band = band;
  ops::PaintStretch down;
  down.gain = {{0, 0.5f, 0.0f, {}}, {kPpq, 0.2f, 0.0f, {}}, {2 * kPpq, 0.5f, 0.0f, {}}};
  stroke.stretches = {down};
  (void)x.paint(master, stroke);
  CHECK(outdated() == "|");
  REQUIRE(x.store.undo());
  REQUIRE(x.store.undo());
  REQUIRE(x.store.undo());
  CHECK(outdated() == "|");
}

TEST_CASE("VS.46 revisions: behind the EQ: what is late, pans or widens lets its edits be told apart; what echoes or answers to the level does not") {
  using Build = std::function<void(Paint&)>;
  const auto module = [](std::string_view key) { return Build([key](Paint& x) { REQUIRE(test_blocks::addModule(x.store, x.a, key).valid()); }); };
  const std::tuple<std::string, Build, bool> cases[] = {
      {"late", [](Paint& x) { (void)x.late(x.a, "atom:latency", 4800.0); }, true},
      {"pan, width, mid/side", module("utility"), true},
      {"an imager", module("stereo_imager"), true},
      {"it says it is late, and is not", [](Paint& x) { (void)x.late(x.a, "atom:lead", 4800.0); }, false},
      {"an echo made of what is late and what is not", [](Paint& x) { (void)x.echo(x.a, 4800.0); }, false},
      {"a delay line", [](Paint& x) { REQUIRE(test_blocks::appendAfter(x.store, x.a, "atom:delay").valid()); }, false},
      {"a delay", module("delay_tap"), false},
      {"a reverb", module("reverb"), false},
      {"a chorus", module("chorus"), false},
      {"a compressor", module("compressor"), false},
  };
  for (const auto& [name, build, apart] : cases) {
    CAPTURE(name);
    Paint x;
    const DeviceId band = x.line(x.a, 520.0, 1.4, -6.0);
    const DeviceId eq = paintEqOf(*x.store.current(), x.a);
    build(x);
    app::RevisionTracker tracker;
    CHECK(tracker.changed(x.store.current()).empty());
    x.move({x.a, eq}, band, 600.0);
    CHECK(tracker.changed(x.store.current()) == std::vector<uint32_t>{x.a.value, x.g.value});
    CHECK(tracker.takePaintOnly() == (apart ? std::vector<uint32_t>{x.a.value} : std::vector<uint32_t>{}));
  }
}

namespace {

// Three tones, each on a side of its own, through an EQ and what is put behind it. It plays, a stroke and a line of the EQ are changed,
// and it plays again: how far the first print, times what the window makes of it (the EQ of now over the EQ of then, at each
// column's own ticks), is from the second. dB, column by column and tone by tone, falling.
struct Again {
  std::vector<double> off;
  double most() const { return off.front(); }
  double beyond(double share) const { return off[static_cast<size_t>(share * static_cast<double>(off.size()))]; }
};
Again playedAgain(const std::function<void(Paint&)>& behind, double readLate = 0.0) {
  Paint x;
  x.dispatch(SetTrackPan{x.a, -0.8f}), x.dispatch(SetTrackPan{x.c, 0.6f});
  const DeviceId still = x.line(x.g, 260.0, 1.0, -9.0), moves = x.line(x.g, 700.0, 0.7, 0.0);
  const DeviceId eq = paintEqOf(*x.store.current(), x.g);
  const auto stroke = [&](double beat) {  // half a beat, 14 dB down
    const auto at = [&](double b) { return static_cast<Ticks>(std::lround(b * static_cast<double>(kPpq))); };
    const auto none = static_cast<float>(paintPosition(BandRole::Gain, 0.0)), down = static_cast<float>(paintPosition(BandRole::Gain, -14.0));
    ops::PaintBandEdit e;
    e.band = moves;
    ops::PaintStretch s;
    s.gain = {{0, none, 0.0f, {}}, {at(beat - 0.05), none, 0.0f, {}}, {at(beat), down, 0.0f, {}}, {at(beat + 0.5), down, 0.0f, {}}, {at(beat + 0.55), none, 0.0f, {}}, {at(6.0), none, 0.0f, {}}};
    e.stretches = {s};
    (void)x.paint({x.g, eq}, e);
  };
  stroke(1.5);
  behind(x);
  x.start();
  x.svc->look(true);
  x.beats(1.0);
  const auto play = [&] {
    x.link->play(0);
    x.beats(5.0);
    x.link->stop();
    x.beats(1.0);
    x.rest();
  };
  constexpr Ticks kFrom = kPpq / 2, kTo = 4 * kPpq;
  std::vector<double> was;
  play();
  for (Ticks k = kFrom; k < kTo; k += kCol)
    for (const uint32_t ch : kTones) was.push_back(dbOf(x.at(x.g, ch, k, k + kCol)));
  const PaintEq then = paintEq(*x.store.current(), {x.g, eq}).value();
  stroke(2.5);
  x.move({x.g, eq}, still, 420.0);
  const PaintEq now = paintEq(*x.store.current(), {x.g, eq}).value();
  x.landed();
  x.beats(1.0);
  play();
  const EqShape a(then, kSr), b(now, kSr);
  alignas(32) std::array<float, views::visualizer::kRows> ga, gb;
  Again out;
  size_t i = 0;
  for (Ticks k = kFrom; k < kTo; k += kCol) {
    const double t = static_cast<double>(k) - readLate;
    (void)a.over(t, t + static_cast<double>(kCol), ga.data());
    (void)b.over(t, t + static_cast<double>(kCol), gb.data());
    for (const uint32_t ch : kTones) {
      const auto row = static_cast<size_t>(dsp::sourceRowOf(static_cast<float>(kHz[ch])));
      out.off.push_back(std::fabs(was[i++] + dbOf(gb[row]) - dbOf(ga[row]) - dbOf(x.at(x.g, ch, k, k + kCol))));
    }
  }
  std::sort(out.off.begin(), out.off.end(), std::greater<>());
  return out;
}

Again say(const std::string& what, Again a) {
  MESSAGE(what << ": the farthest column " << a.most() << " dB off, 1 % beyond " << a.beyond(0.01) << ", 5 % beyond " << a.beyond(0.05) << ", half beyond " << a.beyond(0.5));
  return a;
}

}  // namespace

TEST_CASE("VS.46 service: strokes and lines before what is late or pans: the print of then times the EQ of now is what plays now, as with nothing behind" * doctest::test_suite("slow")) {
  const Again alone = say("nothing behind", playedAgain([](Paint&) {}));
  CHECK(alone.most() < 5.0);  // (where a stroke begins and ends: a window of 43 ms hears both sides)
  CHECK(alone.beyond(0.05) < 1.0);
  // The print has the latency taken out, and so have the lanes: the EQ's curve at the print's own time.
  const Again late = say("4800 frames late", playedAgain([](Paint& x) { (void)x.late(x.g, "atom:latency", 4800.0); }));
  CHECK(late.most() == doctest::Approx(alone.most()).epsilon(0.02));
  CHECK(late.beyond(0.05) == doctest::Approx(alone.beyond(0.05)).epsilon(0.02));
  CHECK(say("... with the curve of then, 4800 frames before", playedAgain([](Paint& x) { (void)x.late(x.g, "atom:latency", 4800.0); }, 0.2 * static_cast<double>(kPpq))).most() > 10.0);
  const Again panned = say("a Utility", playedAgain([](Paint& x) {
    const DeviceId u = test_blocks::addModule(x.store, x.g, "utility");
    for (const auto& [name, at] : {std::pair{"Balance", 0.8}, std::pair{"Width", 0.2}}) {
      const DeviceId d = test_blocks::member(*x.store.current(), u, name);
      REQUIRE_MESSAGE(d.valid(), std::string(name));
      x.dispatch(SetDeviceParam{d, std::string(kValueParam), at});
    }
  }));
  CHECK(panned.most() < alone.most() + 0.1);
  CHECK(panned.beyond(0.05) < alone.beyond(0.05) + 0.1);
}

// The numbers in pq/document/paint_eq.h "the picture".
TEST_CASE("VS.46 service: ... before an imager: how far off, and what is outdated for being farther" * doctest::test_suite("slow")) {
  const auto imager = [](double wide, double mode) {
    return [wide, mode](Paint& x) {
      const DeviceId m = test_blocks::addModule(x.store, x.g, "stereo_imager");
      test_blocks::dispatchEdit(x.store, ops::setImagerPreset(*x.store.current(), m, ImagerPreset::Tilt));
      x.dispatch(SetDeviceParam{test_blocks::member(*x.store.current(), m, "Wide"), std::string(kValueParam), wide});
      for (const DevicePtr& d : findTrackPtr(*x.store.current(), x.g)->devices)
        if (isMetaDevice(*d) && metaDeviceType(*d) == "imager_eq") x.dispatch(SetDeviceSetting{d->id, "mode", mode});
    };
  };
  for (const double mode : {1.0, 0.0}) {  // (0: linear phase, 21 ms late)
    const Again a = say(mode == 0.0 ? "an imager, linear phase" : "an imager", playedAgain(imager(0.4, mode)));
    CHECK(a.most() < 6.0);
    CHECK(a.beyond(0.05) < 1.0);
  }
  // Its side comes 8 ms late, the curve does not.
  const Again wide = say("an imager that widens", playedAgain(imager(0.9, 1.0)));
  CHECK(wide.most() < 9.0);
  CHECK(wide.beyond(0.05) < 2.5);
  CHECK(say("a lead", playedAgain([](Paint& x) { (void)x.late(x.g, "atom:lead", 4800.0); })).most() > 10.0);
  CHECK(say("an echo", playedAgain([](Paint& x) { (void)x.echo(x.g, 4800.0); })).beyond(0.05) > 3.0);
  CHECK(say("a Delay", playedAgain([](Paint& x) { REQUIRE(test_blocks::addModule(x.store, x.g, "delay_tap").valid()); })).beyond(0.05) > 10.0);
}

TEST_CASE("VS.4b service: an edit of the master's EQ while it plays: every column is printed, none is outdated") {
  Paint x;
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  const TrackId master = x.store.current()->master->id;
  const uint32_t g0 = x.revision(x.g), a0 = x.revision(x.a);
  x.link->play(0);
  x.beats(1.0);
  const DeviceId band = x.line(master, 520.0, 1.4, -12.0);
  x.beats(0.5);
  for (int i = 1; i <= 24; ++i) {
    x.move(master, band, 520.0 + i * 20.0);
    x.beats(1.0 / 24.0);
  }
  x.beats(1.0);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  CHECK(x.revision(x.g) == g0);
  CHECK(x.revision(x.a) == a0);
  for (Ticks k = 0; k < 3 * kPpq; k += kCol) {
    CAPTURE(static_cast<double>(k) / kPpq);
    REQUIRE(x.printedAt(x.g, k) == g0);
    REQUIRE(x.printedAt(x.a, k) == a0);
  }
  for (const uint32_t ch : kTones) CHECK(std::fabs(dbOf(x.at(x.g, ch, kPpq, 3 * kPpq))) < 0.5);  // (its cut is not in them)
}

TEST_CASE("VS.4b service: a loop that is tuned while it plays: what was never printed fills up loosely, what was stays") {
  Paint x;
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  const DeviceId band = x.line(x.g, 520.0, 1.4, -12.0);
  x.landed();
  x.beats(0.5);  // (the first columns' analysis windows reach back)
  const uint32_t r0 = x.revision(x.g);
  auto pass = [&](Ticks to, bool turning) {
    x.link->play(0);
    const int steps = static_cast<int>(to * 8 / kPpq);
    for (int i = 0; i < steps; ++i) {
      if (turning) x.move(x.g, band, 500.0 + 10.0 * (i % 7));
      x.beats(0.125);
    }
    x.link->stop();
    x.beats(0.5);
    x.rest();
  };
  pass(kPpq, false);  // the first beat is printed, the others are not
  const uint32_t printed = x.printedAt(x.g, kPpq / 2);
  CHECK(printed >= r0);
  pass(4 * kPpq, true);
  CHECK(x.revision(x.g) == r0);
  int loose = 0;
  for (Ticks k = 0; k < 4 * kPpq - kPpq / 8; k += kCol) {
    const uint32_t r = x.printedAt(x.g, k);
    CAPTURE(static_cast<double>(k) / kPpq);
    REQUIRE(r != 0);
    if (k < kPpq - kPpq / 4) CHECK(r == printed);  // (its last quarter ran into the stop)
    else if (r == app::VisualizerService::kLooseRevision) ++loose;
  }
  CHECK(loose > 100);
  CHECK(app::VisualizerService::kLooseRevision < r0);  // so it is outdated
  // What is heard there, not a guess: as loud as the band makes it on its way between 500 and 560 Hz.
  PaintEq turned = paintEq(*x.store.current(), x.g).value();
  for (const uint32_t ch : kTones) {
    double lo = 1e9, hi = -1e9;
    for (int i = 0; i < 7; ++i) {
      turned.bands.at(0).frequency.position = paintPosition(BandRole::Frequency, 500.0 + 10.0 * i);
      const double db = dbOf(Paint::gain(turned, ch));
      lo = std::min(lo, db), hi = std::max(hi, db);
    }
    const double is = dbOf(x.at(x.g, ch, 2 * kPpq, 3 * kPpq));
    CAPTURE(ch);
    CHECK(is > lo - 0.5);
    CHECK(is < hi + 0.5);
  }
  // A pass without edits prints it properly.
  x.landed();
  pass(4 * kPpq, false);
  std::vector<std::pair<uint32_t, int>> n;
  CHECK(x.worst(kPpq / 4, 4 * kPpq - kPpq / 8, n) < 0.5);
  CHECK(x.loose == 0);
}

TEST_CASE("VS.4b service: an EQ before a limiter: its edits outdate, and the columns say what it was") {
  Paint x;
  const DeviceId eq = test_blocks::addModule(x.store, x.g, "eq");
  (void)test_blocks::addModule(x.store, x.g, "saturator");
  const DeviceId band = x.line({x.g, eq}, 520.0, 1.4, -12.0);
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  const uint32_t r0 = x.revision(x.g);
  x.link->play(0);
  x.beats(1.0);
  ops::PaintBandEdit e;
  e.band = band, e.gainDb = -3.0;
  (void)x.paint({x.g, eq}, e);
  x.landed();
  const uint32_t r1 = x.revision(x.g);
  CHECK(r1 > r0);
  REQUIRE(x.heardAt(x.g, r0).eqs.size() == 1);
  CHECK(x.heardAt(x.g, r0).eqs[0]->place == EqPlace::Under);
  CHECK(x.heardAt(x.g, r0).eqs[0]->bands.size() == 5);
  CHECK_FALSE(*x.heardAt(x.g, r0).eqs[0] == *x.heardAt(x.g, r1).eqs[0]);
  CHECK(*x.heardAt(x.g, r1).eqs[0] == *paintEq(*x.store.current(), {x.g, eq}));
}

TEST_CASE("VS.4 service: lines drawn while it plays: nothing is outdated, and every column says through which EQ it was heard") {
  Paint x;
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  const uint32_t r0 = x.revision(x.g), a0 = x.revision(x.a);
  REQUIRE(x.source(x.g).paint != nullptr);
  CHECK(x.source(x.g).paint->size() == 1);
  CHECK(x.eqAt(x.g, r0) == nullptr);
  x.link->play(0);
  x.beats(3.0);
  const DeviceId band = x.line(x.g, 520.0, 1.4, -12.0);
  x.beats(0.05);
  x.flush();  // (a new EQ is compiled)
  x.beats(2.0);
  // A drag of the line that takes a beat: a knob, nothing is compiled.
  for (int i = 1; i <= 24; ++i) {
    x.move(x.g, band, 520.0 + i * 20.0);
    x.beats(1.0 / 24.0);
  }
  x.beats(2.0);
  (void)x.line(x.g, 200.0, 0.8, 6.0);
  x.beats(0.05);
  x.flush();
  x.beats(2.0);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  std::vector<std::pair<uint32_t, int>> n;
  const double worst = x.worst(kPpq / 4, 10 * kPpq - kPpq / 8, n);
  std::string stretches;
  for (const auto& [r, k] : n) stretches += " r" + std::to_string(r) + ": " + std::to_string(k);
  MESSAGE("columns by revision:" << stretches << "; farthest from what its EQ says: " << worst << " dB");
  CHECK(worst < 0.5);
  CHECK(x.revision(x.g) == r0);  // not outdated
  CHECK(x.revision(x.a) == a0);
  REQUIRE(n.size() >= 4);
  CHECK(n.front().first == r0);
  CHECK(std::is_sorted(n.begin(), n.end()));
  int total = 0;
  for (const auto& [r, k] : n) total += k;
  // Loosely printed only: the beat of the drag, and at each of the three edits what an analysis window sees of both sides (a
  // quarter of a beat) with the landing and the settling, half a beat in all.
  CHECK(total > (480 - 18) - 48 - 3 * 24);
  CHECK(total + x.loose == 480 - 18);
  CHECK(x.count(x.a, 0, 10 * kPpq) == 480);  // the tracks in the group were printed all through
  // The picture now: the first beats' print times the EQ is the last beats'.
  const PaintEq now = paintEq(*x.store.current(), x.g).value();
  REQUIRE(x.source(x.g).paint->back().eqs.size() == 1);
  CHECK(*x.source(x.g).paint->back().eqs[0] == now);
  for (const uint32_t ch : kTones) {
    CAPTURE(ch);
    const double before = x.at(x.g, ch, kPpq, 2 * kPpq), after = x.at(x.g, ch, 9 * kPpq, 10 * kPpq - kPpq / 4);
    CHECK(std::fabs(dbOf(before * Paint::gain(now, ch)) - dbOf(after)) < 0.5);  // (a print has steps of 0.5 dB)
  }
  CHECK(std::fabs(dbOf(Paint::gain(now, kTones[0]))) > 3.0);
  // The track itself is changed: all of it is outdated, whatever its EQ was.
  x.link->play(0);
  x.beats(0.5);
  x.dispatch(SetTrackDelay{x.g, 1.0f});
  x.landed();
  CHECK(x.revision(x.g) > n.back().first);
  CHECK(x.eqAt(x.g, x.revision(x.g)) != nullptr);
}

TEST_CASE("VS.4 service: a long drag leaves one state, not one for every step") {
  Paint x;
  x.start();
  x.svc->look(true);
  x.link->play(0);
  x.beats(2.0);
  const uint32_t r0 = x.revision(x.g);
  const DeviceId band = x.line(x.g, 520.0, 1.4, -12.0);
  x.landed();
  x.beats(1.0);
  const size_t before = x.source(x.g).paint->size();
  // More steps than there are states, each of them compared; nothing is printed meanwhile.
  const uint64_t asked = x.svc->stats().compared;
  for (int i = 1; i <= 300; ++i) {
    x.move(x.g, band, 520.0 + 2.0 * i);
    x.run(8);
    (void)x.svc->work();
  }
  CHECK(x.svc->stats().compared - asked > VisualizerService::kPaintStates);
  x.landed();
  x.beats(1.0);
  x.link->stop();
  x.beats(0.5);
  x.rest();
  CHECK(x.source(x.g).paint->size() == before + 1);
  CHECK(x.revision(x.g) == r0);  // what was printed before the first line is still known, and drawn through the EQ of now
  CHECK(x.eqAt(x.g, x.printedAt(x.g, kPpq)) == nullptr);
  std::vector<std::pair<uint32_t, int>> n;
  CHECK(x.worst(kPpq / 4, static_cast<Ticks>(4 * kPpq), n) < 0.5);
  // Dragged and put back in the same go: nothing new at all.
  const auto log = x.source(x.g).paint;
  x.move(x.g, band, 2000.0);
  (void)x.svc->work();
  x.move(x.g, band, 520.0 + 2.0 * 300);
  (void)x.svc->work();
  x.landed();
  x.rest();
  CHECK(x.source(x.g).paint->size() == log->size());
}

TEST_CASE("VS.4 service: undone, bypassed, drawn while the window is closed: the print of then is still told right") {
  Paint x;
  x.start();
  x.svc->look(true);
  auto play = [&](Ticks from) {
    x.landed();
    x.link->play(from);
    x.beats(1.0);
    x.link->stop();
    x.beats(0.5);
    x.rest();
  };
  play(0);
  const uint32_t r0 = x.revision(x.g);
  (void)x.line(x.g, 520.0, 1.4, -12.0);
  play(kPpq);
  const DeviceId eq = paintEqOf(*x.store.current(), x.g);
  x.dispatch(SetDeviceActive{eq, false});
  play(2 * kPpq);
  REQUIRE(x.store.undo());
  play(3 * kPpq);
  // Closed: nobody listens, and nobody asks what changed.
  x.svc->look(false);
  (void)x.line(x.g, 1370.0, 1.0, 9.0);
  x.landed();
  x.svc->look(true);
  play(4 * kPpq);
  REQUIRE(x.store.undo());
  REQUIRE(x.store.undo());  // no EQ any more
  CHECK_FALSE(paintEqOf(*x.store.current(), x.g).valid());
  play(5 * kPpq);
  CHECK(x.revision(x.g) == r0);
  std::vector<uint32_t> revisions;
  for (int b = 0; b < 6; ++b) {
    CAPTURE(b);
    std::vector<std::pair<uint32_t, int>> n;
    CHECK(x.worst(b * kPpq + kPpq / 4, (b + 1) * kPpq - kPpq / 8, n) < 0.5);
    REQUIRE(n.size() == 1);
    revisions.push_back(n[0].first);
  }
  CHECK(std::is_sorted(revisions.begin(), revisions.end()));
  CHECK(std::adjacent_find(revisions.begin(), revisions.end()) == revisions.end());
  CHECK(x.eqAt(x.g, revisions[5]) == nullptr);
  const auto off = x.eqAt(x.g, revisions[2]);
  REQUIRE(off != nullptr);
  CHECK(!(off->active));
}

TEST_CASE("VS.4b service: a loop shorter than the gap an edit leaves: once nothing is turned any more, no loose column stays") {
  for (const Ticks length : {kPpq / 4, kPpq / 2, 2 * kPpq}) {
    CAPTURE(static_cast<double>(length) / kPpq);
    Paint x;
    x.start();
    x.svc->look(true);
    x.beats(0.5);
    const DeviceId band = x.line(x.g, 520.0, 1.4, -12.0);
    x.landed();
    x.link->setLoop({kPpq, kPpq + length, true});
    x.link->play(kPpq);
    for (int i = 0; i < 64; ++i) {
      x.move(x.g, band, 500.0 + 10.0 * (i % 7));
      x.beats(0.0625);
    }
    int loose = 0, blank = 0;
    const auto count = [&] {
      loose = blank = 0;
      for (Ticks k = kPpq; k < kPpq + length; k += kCol) {
        const uint32_t r = x.printedAt(x.g, k);
        blank += r == 0 ? 1 : 0, loose += r == app::VisualizerService::kLooseRevision ? 1 : 0;
      }
    };
    count();
    MESSAGE("while it is turned: " << loose << " loose, " << blank << " blank of " << length / kCol);
    CHECK(blank == 0);
    x.landed();
    x.beats(3.0 * static_cast<double>(length) / kPpq + 1.0);
    count();
    CHECK(loose == 0);
    CHECK(blank == 0);
    CHECK(x.revision(x.g) <= x.printedAt(x.g, kPpq + length / 2));
    // Stopped in the middle of an edit: the last bit is loose, and the next pass replaces it.
    for (int i = 0; i < 8; ++i) {
      x.move(x.g, band, 700.0 + 10.0 * i);
      x.beats(0.0625);
    }
    x.link->stop();
    x.beats(0.5);
    x.rest();
    x.link->play(kPpq);
    x.beats(3.0 * static_cast<double>(length) / kPpq + 1.0);
    count();
    CHECK(loose == 0);
    CHECK(blank == 0);
    x.link->stop();
  }
}

// ---- live, with the JIT ------------------------------------------------------------------------------------------------------
// Every tone of the rig is a multiple of 10 Hz: what plays repeats every 4800 frames, so the first sample an edit changes,
// and the last one before what it settles on, are found exactly.

namespace {

struct Live : Paint {
  static constexpr size_t kPeriod = 4800;
  std::vector<float> out;  // the left output since start
  void go(uint32_t blocks) {
    for (uint32_t k = 0; k < blocks; ++k) {
      block();
      out.insert(out.end(), l.begin(), l.end());
      if ((k & 255) == 255) link->collect();
    }
  }
  // As a device asks for it, `seconds` long; every `step` seconds `edit` (0: never).
  void realTime(double seconds, double step = 0.0, const std::function<void(int)>& edit = {}) {
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t0 = Clock::now();
    const size_t begin = out.size();
    int edits = 0;
    for (;;) {
      const double at = std::chrono::duration<double>(Clock::now() - t0).count();
      if (at >= seconds) return;
      if (step > 0.0 && at >= (edits + 1) * step) edit(edits++);
      if (static_cast<double>(out.size() - begin) < at * kSr) go(1);
      else std::this_thread::yield();
    }
  }
  static double peak(const std::vector<float>& v, size_t from, size_t to) {
    double p = 0.0;
    for (size_t i = from; i < to; ++i) p = std::max(p, std::fabs(static_cast<double>(v[i])));
    return p;
  }
  // The first sample from `edit` on that is not what played in the period before it.
  size_t heardAt(size_t edit) const {
    const double much = 0.01 * peak(out, edit - kPeriod, edit);
    for (size_t i = edit; i < out.size(); ++i)
      if (std::fabs(static_cast<double>(out[i]) - out[edit - kPeriod + (i - edit) % kPeriod]) > much) return i;
    return out.size();
  }
  // From where on it is what plays in the last period.
  size_t settledAt(size_t edit) const {
    const size_t last = out.size() - kPeriod;
    const double much = 0.03 * peak(out, last, out.size());
    for (size_t i = last; i > edit; --i)
      if (std::fabs(static_cast<double>(out[i - 1]) - out[last + (kPeriod - (last - (i - 1)) % kPeriod) % kPeriod]) > much) return i;
    return edit;
  }
  // The loudest of what is above 9 kHz (36 dB per octave), where the tones have nothing and a click has.
  static double high(const std::vector<float>& v, size_t from, size_t to) {
    const double w = 6.283185307179586 * 9000.0 / kSr, al = std::sin(w) / (2.0 * 0.7071), co = std::cos(w), a0 = 1.0 + al;
    double s1[3] = {}, s2[3] = {}, p = 0.0;
    for (size_t i = from < 9600 ? 0 : from - 9600; i < to; ++i) {
      double x = v[i];
      for (int k = 0; k < 3; ++k) {
        const double y = (1.0 + co) / 2.0 / a0 * x + s1[k];
        s1[k] = -(1.0 + co) / a0 * x + 2.0 * co / a0 * y + s2[k];
        s2[k] = (1.0 + co) / 2.0 / a0 * x - (1.0 - al) / a0 * y;
        x = y;
      }
      if (i >= from) p = std::max(p, std::fabs(x));
    }
    return p;
  }
  // The quietest and the loudest 20 ms in [from, to), dB.
  static std::pair<double, double> levels(const std::vector<float>& v, size_t from, size_t to) {
    double lo = 1e9, hi = -1e9;
    for (size_t i = from; i + 960 <= to; i += 240) {
      double e = 0.0;
      for (size_t k = i; k < i + 960; ++k) e += static_cast<double>(v[k]) * v[k];
      lo = std::min(lo, dbOf(e / 960.0)), hi = std::max(hi, dbOf(e / 960.0));
    }
    return {lo, hi};
  }
};

}  // namespace

TEST_CASE("VS.4 live: the first line, which adds the EQ, on a track, a group and the master: no gap and no click, whichever image it plays first" * doctest::test_suite("slow")) {
  for (const float budget : {0.25f, 1e-9f})  // the interpreted image at once | the old one until the JIT's is built
    for (const char* place : {"track", "group", "master", "instrument"}) {
      CAPTURE(budget);
      CAPTURE(place);
      Live x;
      const std::string p = place;
      const bool instrument = p == "instrument";
      const TrackId keys = instrument ? x.notes({{0, 4 * kBar}}) : TrackId{};
      if (instrument) x.level = [](uint32_t, int64_t) { return 0.0; };
      x.config = [&](LinkConfig& c) { c.jit = true, c.interpretBudget = budget; };
      x.start();
      REQUIRE(x.link->waitForJit(120.0));
      x.link->play(0);
      x.go(1125);  // 1.5 s
      const PaintTarget t = p == "track" ? x.b : p == "group" ? x.g : instrument ? keys : x.store.current()->master->id;
      const size_t edit = x.out.size();
      const Ticks before = x.link->playhead().tick;
      REQUIRE(x.store.beginGesture("EQ Line").ok());
      (void)x.line(t, instrument ? 261.6 : 520.0, 1.4, -12.0);
      REQUIRE(x.store.commitGesture().ok());
      x.link->flush();
      x.go(375);
      REQUIRE(x.link->waitForJit(120.0));
      x.go(750);
      const auto was = Live::levels(x.out, edit - 24000, edit), now = Live::levels(x.out, x.out.size() - 24000, x.out.size()),
                 between = Live::levels(x.out, edit, x.out.size());
      const double floor = std::max(Live::high(x.out, edit - 24000, edit), Live::high(x.out, x.out.size() - 24000, x.out.size()));
      const double click = Live::high(x.out, edit, x.out.size());
      MESSAGE(p << ", budget " << budget << ": level " << was.first << " -> " << now.first << " dB, between at least " << between.first
                    << "; above 9 kHz " << 2.0 * dbOf(floor) << " dBFS steady, at most " << 2.0 * dbOf(click) << " at the change");
      CHECK(now.first < was.first - 0.3);  // (it is heard)
      CHECK(between.first > std::min(was.first, now.first) - 1.0);
      CHECK(between.second < std::max(was.second, now.second) + 1.0);
      CHECK(click < std::max(2.0 * floor, 0.001));  // -60 dBFS
      const double ticks = static_cast<double>(x.link->playhead().tick - before), beats = static_cast<double>(x.out.size() - edit) / kBeat;
      CHECK(ticks / kPpq == doctest::Approx(beats).epsilon(0.001));  // the song went on
    }
}

TEST_CASE("VS.4 live perf: how long after it is drawn a line is heard, among 24 instruments" * doctest::test_suite("perf")) {
  Live x;
  std::vector<TrackId> others;
  for (int i = 0; i < 24; ++i) others.push_back(x.notes({{0, 4 * kBar}}));
  for (const TrackId t : others) x.dispatch(SetTrackVolume{t, kMinVolumeDb});  // (they run; what is heard are the tones)
  x.config = [](LinkConfig& c) { c.jit = true, c.compileThread = true; };
  x.start();
  REQUIRE(x.link->waitForJit(120.0));
  x.link->play(0);
  x.realTime(0.5);
  const auto ms = [](size_t frames) { return 1e3 * static_cast<double>(frames) / kSr; };
  const auto measure = [&](const char* what, const std::function<void()>& edit, const std::function<void(int)>& drag = {}, double limit = 0.25) {
    x.link->locate(0);
    x.realTime(0.4);
    const size_t at = x.out.size();
    const auto t0 = std::chrono::steady_clock::now();
    edit();
    const double call = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (drag) x.realTime(0.5, 1.0 / 144.0, drag);
    x.realTime(1.0);
    REQUIRE(x.link->waitForJit(120.0));
    x.realTime(0.3);
    const size_t heard = x.heardAt(at), settled = x.settledAt(at);
    // (The audio here stands still during the call and makes up for it only for what comes after: its time counts too.)
    MESSAGE(std::string(what) << ": heard " << call + ms(heard - at) << " ms after the press, all of it after " << call + ms(settled - at) << " ms, of which the edit's call "
                              << call << " ms; above 9 kHz at most " << 2.0 * dbOf(Live::high(x.out, at, x.out.size())) << " dBFS");
    CHECK(call + ms(heard - at) < 1e3 * limit);
  };
  const TrackId master = x.store.current()->master->id;
  const std::pair<const char*, PaintTarget> places[] = {{"track", x.b}, {"group", x.g}, {"master", master}};
  for (const auto& [name, t] : places) {
    DeviceId band;
    measure((std::string(name) + ", the first line (adds the EQ)").c_str(), [&] { band = x.line(t, 520.0, 1.4, -12.0); });
    measure((std::string(name) + ", the second line (a band more)").c_str(), [&] { (void)x.line(t, 540.0, 1.4, -6.0); });
    measure((std::string(name) + ", a line moved").c_str(), [&] { x.move(t, band, 700.0); });
  }
  // For comparison: another module added to a track (it changes no sound: only its call and the compile count).
  {
    const auto t0 = std::chrono::steady_clock::now();
    (void)test_blocks::addModule(x.store, x.b, "utility");
    MESSAGE("a Utility added to a track: the call took " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() << " ms");
    x.realTime(0.5);
    REQUIRE(x.link->waitForJit(120.0));
  }
  // As it is drawn: pressed, and the pointer moves on at once.
  const TrackId d = x.c;
  DeviceId band;
  measure("another track, the first line, dragged from the press on", [&] { band = x.line(d, 1370.0, 1.4, -12.0); },
          [&](int i) { x.move(d, band, 1370.0 + 10.0 * (i % 5)); });
}

TEST_CASE("VS.4 live perf: a line on an Operator: heard when, and no gap" * doctest::test_suite("perf")) {
  Live x;
  x.level = [](uint32_t, int64_t) { return 0.0; };
  const TrackId op = x.store.ids().track();
  Batch b{"op", {}};
  b.commands.push_back(AddTrack{std::make_shared<const Track>(makeTrack(op, TrackKind::Midi, "Op")), {}, kAppend});
  b.commands.push_back(AddClip{op, playback_fixture::clip(x.store.ids(), 0, 8 * kBar, {playback_fixture::note(x.store.ids(), 0, 8 * kBar, 0)}, "note"), nullptr, {}});
  x.dispatch(b);
  playback_fixture::wireSeries(x.store);
  (void)test_blocks::addModule(x.store, op, "operator", 0);
  x.config = [](LinkConfig& c) { c.jit = true, c.compileThread = true; };
  x.start();
  REQUIRE(x.link->waitForJit(120.0));
  x.link->play(0);
  x.realTime(2.0);
  for (const char* what : {"the first line", "the second line"}) {
    const size_t at = x.out.size();
    const uint64_t held = x.link->stats().heldForJit;
    const auto was = Live::levels(x.out, at - 24000, at);
    (void)x.line(op, 261.6, 1.4, -6.0);
    x.realTime(1.0);
    REQUIRE(x.link->waitForJit(120.0));
    x.realTime(0.5);
    const auto now = Live::levels(x.out, x.out.size() - 12000, x.out.size());
    size_t heard = at;
    while (heard + 960 <= x.out.size() && Live::levels(x.out, heard, heard + 960).first > was.first - 1.0) heard += 48;
    MESSAGE(std::string(what) << ": " << was.first << " -> " << now.first << " dB, 1 dB lower over the 20 ms from " << 1e3 * static_cast<double>(heard - at) / kSr
                              << " ms on; held for the JIT: " << x.link->stats().heldForJit - held << "; above 9 kHz at most "
                              << 2.0 * dbOf(Live::high(x.out, at, x.out.size())) << " dBFS, before " << 2.0 * dbOf(Live::high(x.out, at - 24000, at)));
    CHECK(now.first < was.first - 3.0);
    CHECK(Live::levels(x.out, at, x.out.size()).first > now.first - 1.0);
    CHECK(heard < at + 48000);
  }
}

TEST_CASE("VS.4 live perf: what an EQ without lines costs, playing and in silence" * doctest::test_suite("perf")) {
  constexpr int kTracks = 32, kKinds = 3;  // no EQ | one without lines | one with a line, on every track
  for (const bool sounds : {true, false}) {
    std::unique_ptr<Rig> rigs[kKinds];
    for (int kind = 0; kind < kKinds; ++kind) {
      rigs[kind] = std::make_unique<Rig>();
      Rig& x = *rigs[kind];
      std::vector<TrackId> tracks;
      for (int i = 0; i < kTracks; ++i) tracks.push_back(x.tone(static_cast<uint16_t>(i % 8), "T" + std::to_string(i)));
      for (const TrackId t : tracks) {
        if (kind == 1) {
          x.apply(ops::ensurePaintEq(*x.store.current(), x.store.ids(), t));
          REQUIRE(paintEq(*x.store.current(), t)->bands.empty());
        } else if (kind == 2) {
          ops::PaintBandEdit e;
          e.hz = 500.0, e.q = 1.0, e.gainDb = -6.0;
          x.apply(ops::paintBands(*x.store.current(), x.store.ids(), t, std::span(&e, 1), "EQ"));
        }
      }
      if (!sounds) x.level = [](uint32_t, int64_t) { return 0.0; };
      x.config = [](LinkConfig& c) { c.jit = true, c.parallelMinMicros = 1000000; };  // (all of it on this thread, whose own time is taken)
      x.start();
      REQUIRE(x.link->waitForJit(240.0));
      x.link->play(0);
      x.beats(2.0);
    }
    std::vector<std::vector<float>> in(kInputs, std::vector<float>(kBlock));
    const float* ins[kInputs];
    for (uint32_t c = 0; c < kInputs; ++c) ins[c] = in[c].data();
    double best[kKinds] = {1e9, 1e9, 1e9};  // % of a core at 48 kHz
    for (int run = 0; run < 60; ++run)
      for (int kind = 0; kind < kKinds; ++kind) {
        Rig& x = *rigs[kind];
        float* outs[2] = {x.l.data(), x.r.data()};
        double us = 0.0;
        for (int b = 0; b < 100; ++b) {
          for (uint32_t c = 0; c < kInputs; ++c)
            for (uint32_t f = 0; f < kBlock; ++f)
              in[c][f] = sounds ? static_cast<float>(kAmp * std::sin(6.283185307179586 * kHz[c] / kSr * static_cast<double>(x.time + f))) : 0.0f;
          DenormalGuard dg;
          const double t0 = pq::test::threadCpuUs();
          x.link->engine().process(engine::AudioBlock{ins, kInputs, outs, 2, kBlock, x.time});
          us += pq::test::threadCpuUs() - t0;
          x.time += kBlock;
        }
        best[kind] = std::min(best[kind], 1e-4 * us / (100.0 * kBlock / kSr));
      }
    const double empty = (best[1] - best[0]) / kTracks, line = (best[2] - best[0]) / kTracks;
    MESSAGE(std::string(sounds ? "playing: " : "silent: ") << kTracks << " tracks " << best[0] << " % of a core; an EQ without lines on each adds " << empty
                                                << " % per EQ, one with a line " << line << " %");
    CHECK(empty < 0.02);
  }
}
