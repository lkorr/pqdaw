// VS.12: the sums of the Visualizer's service (pq/app/visualizer_service.h, "sums"): what a group's or the master's members put
// into its chain is analysed as one sound, beside what leaves the chain, its gain and what it adds.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <numeric>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../ui/thread_cpu.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_panels.h"
#include "pq/document/eq_brush.h"
#include "pq/document/paint_eq.h"
#include "visualizer_rig.h"

using namespace pq;
using namespace pq::doc;
using namespace visualizer_rig;
using views::VisualizerChain;

namespace {

constexpr Ticks kCol = dsp::PrintStore::kColumnTicks;

double dbOf(double p) { return 10.0 * std::log10(std::max(p, 1e-9)); }

struct Sums : Rig {
  TrackId master() const { return store.current()->master->id; }
  const VisualizerChain& chain(TrackId t, bool after = true) {
    const VisualizerChain* c = svc->chain(t, after);
    REQUIRE(c != nullptr);
    return *c;
  }
  // The mean power of a print in [from, to) between two frequencies; 1 = a tone of the rig.
  double power(uint32_t source, Ticks from, Ticks to, double lo = 20.0, double hi = 20000.0) {
    dsp::PrintStore::Region region;
    region.from = from, region.to = to;
    region.fLo = static_cast<float>(lo), region.fHi = static_cast<float>(hi);
    const auto v = svc->prints().view();
    return v.energy(source, std::span(&region, 1)) / static_cast<double>(to - from) / (kAmp * kAmp);
  }
  double tone(uint32_t source, double hz, Ticks from, Ticks to) { return power(source, from, to, hz / 1.09, hz * 1.09); }
  // The mean gain a chain's print of it says at `hz`, dB.
  double gainDb(uint32_t source, double hz, Ticks from, Ticks to) {
    const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz)) + 0.5f);
    double sum = 0.0;
    int n = 0;
    svc->prints().view().blocks(source, from / kCol, to / kCol, 0, [&](const dsp::PrintStore::Block& b) {
      for (uint32_t i = 0; i < b.columns; ++i) {
        const int64_t c = b.column + i;
        if (c < from / kCol || c >= to / kCol || b.revisions[i].load() == 0) continue;
        sum += (b.cells ? dsp::PrintStore::levelDb(b.levels[size_t{i} * dsp::PrintStore::kRows + row]) : -90.0f) - VisualizerChain::kGainDb;  // (no cells: nothing comes through)
        ++n;
      }
    });
    REQUIRE(n > 0);
    return sum / n;
  }
  int64_t printed(uint32_t source, Ticks from, Ticks to) {
    const auto v = svc->prints().view();
    int64_t n = 0;
    for (int64_t c = from / kCol; c < to / kCol; ++c) n += v.revision(source, c) != 0 ? 1 : 0;
    return n;
  }
  bool jit = false;  // what plays is the JIT's code
  void look() {
    if (jit) config = [](LinkConfig& c) { c.jit = true; };
    start();
    svc->look(true);
    if (jit) built();
    beats(0.5);
  }
  // The JIT's code of the newest edit plays. (An image waits for the audio thread to make room: here that is this thread.)
  void built() {
    REQUIRE(link->waitForJit(120.0));
    for (int i = 0; i < 100 && !link->editsLanded(); ++i) beats(0.1), flush();
    REQUIRE(link->editsLanded());
    beats(0.25);
  }
  void play(double b, Ticks from = 0) {
    link->play(from);
    beats(b);
    link->stop();
    beats(1.0);
    rest();
  }
};

double sine(double hz, int64_t n) { return std::sin(6.283185307179586 * hz / kSr * static_cast<double>(n)); }

}  // namespace

TEST_CASE("VS.12 sums: two tracks in antiphase: both are in their own prints, their sum is silence") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(1, "B");
  const TrackId g = x.group({a, b});
  x.signal = [](uint32_t c, int64_t n) { return c == 0 ? sine(200.0, n) : c == 1 ? -sine(200.0, n) : 0.0; };
  x.look();
  const VisualizerChain ofGroup = x.chain(g, false), ofMaster = x.chain(x.master(), false);
  CHECK(ofGroup.members == std::vector<uint32_t>{x.slot(a), x.slot(b)});
  CHECK(ofMaster.members == std::vector<uint32_t>{x.slot(g)});
  x.beats(0.5);
  x.play(4.0);
  CHECK(x.tone(x.slot(a), 200.0, kPpq, 3 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.tone(x.slot(b), 200.0, kPpq, 3 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.printed(ofGroup.before, 0, 4 * kPpq) == 4 * 48);
  CHECK(x.printed(ofMaster.before, 0, 4 * kPpq) == 4 * 48);
  CHECK(x.power(ofGroup.before, kPpq, 3 * kPpq) < 1e-6);
  CHECK(x.power(ofMaster.before, kPpq, 3 * kPpq) < 1e-6);
}

TEST_CASE("VS.12 sums: two partials 2 Hz apart beat, each track's own print stands still") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(1, "B");
  x.signal = [](uint32_t c, int64_t n) { return c == 0 ? sine(200.0, n) : c == 1 ? sine(202.0, n) : 0.0; };
  x.look();
  const uint32_t sum = x.chain(x.master(), false).before;
  x.play(6.0);
  double lo = 1e9, hi = 0.0, loOwn = 1e9, hiOwn = 0.0;
  for (Ticks k = kPpq; k < 5 * kPpq; k += kCol) {
    const double p = x.tone(sum, 201.0, k, k + kCol), own = x.tone(x.slot(a), 200.0, k, k + kCol);
    lo = std::min(lo, p), hi = std::max(hi, p), loOwn = std::min(loOwn, own), hiOwn = std::max(hiOwn, own);
  }
  CHECK(hi == doctest::Approx(4.0).epsilon(0.1));  // twice the level
  CHECK(lo < 0.12);
  CHECK(hiOwn / loOwn < 1.1);
  CHECK(x.tone(sum, 201.0, kPpq, 5 * kPpq) == doctest::Approx(2.0).epsilon(0.05));  // over whole beats: the sum of the powers
  (void)b;
}

TEST_CASE("VS.12 sums: a group with nothing in it, and one with a volume and an EQ: before, after, the gain, nothing added") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(4, "B"), c = x.Rig::tone(6, "C");
  const TrackId g = x.group({a, b});
  double volume = 0.0;
  SUBCASE("nothing") {}
  SUBCASE("a volume") {
    volume = -9.0;
    x.dispatch(SetTrackVolume{g, -9.0f});
  }
  SUBCASE("a latent block and a volume") {
    volume = -9.0;
    const DeviceId lat = test_blocks::appendAfter(x.store, g, "atom:latency");
    x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 4801.0));
    x.dispatch(SetTrackVolume{g, -9.0f});
  }
  SUBCASE("members that arrive at different times") {
    const DeviceId lat = test_blocks::appendAfter(x.store, a, "atom:latency");
    x.apply(ops::setDeviceSetting(*x.store.current(), lat, "frames", 4801.0));
  }
  // (each tone sounds in turn with the other: the gain is told from what is there)
  x.look();
  const VisualizerChain ch = x.chain(g), all = x.chain(x.master());
  CHECK(ch.after == x.slot(g));
  CHECK(all.after == x.slot(x.master()));
  x.beats(1.0);
  x.play(6.0);
  const double p = std::pow(10.0, volume / 10.0);
  for (const uint32_t t : {0u, 4u}) {
    CAPTURE(t);
    CHECK(x.tone(ch.before, kHz[t], 2 * kPpq, 5 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
    CHECK(x.tone(ch.after, kHz[t], 2 * kPpq, 5 * kPpq) == doctest::Approx(p).epsilon(0.05));
    CHECK(x.gainDb(ch.gain, kHz[t], 2 * kPpq, 5 * kPpq) == doctest::Approx(volume).epsilon(0.03).scale(1.0));
    CHECK(x.tone(all.before, kHz[t], 2 * kPpq, 5 * kPpq) == doctest::Approx(p).epsilon(0.05));
  }
  CHECK(x.tone(all.before, kHz[6], 2 * kPpq, 5 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.gainDb(all.gain, kHz[6], 2 * kPpq, 5 * kPpq) == doctest::Approx(0.0).epsilon(0.03).scale(1.0));
  // Whole, but for the first moments of the averages.
  CHECK(x.printed(ch.before, 0, 6 * kPpq) == 6 * 48);
  CHECK(x.printed(ch.gain, 0, 6 * kPpq) == 6 * 48);
  CHECK(x.printed(ch.added, 0, 6 * kPpq) == 6 * 48);
  CHECK(x.power(ch.added, kPpq, 5 * kPpq) < 1e-6);
  CHECK(x.power(all.added, kPpq, 5 * kPpq) < 1e-6);
  (void)c;
}

TEST_CASE("VS.12 sums: what a drive adds is there, what an EQ does is not") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A");
  const TrackId g = x.group({a});
  bool drive = false;
  SUBCASE("an EQ") {
    ops::PaintBandEdit e;
    e.hz = 200.0, e.q = 1.0, e.gainDb = -12.0;
    const auto made = ops::paintBands(*x.store.current(), x.store.ids(), g, std::span(&e, 1), "EQ");
    REQUIRE(made.ok());
    x.dispatch(made->command);
  }
  SUBCASE("a drive") {
    drive = true;
    (void)test_blocks::addModule(x.store, g, "saturator");
  }
  x.look();
  const VisualizerChain ch = x.chain(g);
  x.beats(1.0);
  x.play(6.0);
  const double added = x.power(ch.added, 2 * kPpq, 5 * kPpq), third = x.tone(ch.added, 600.0, 2 * kPpq, 5 * kPpq);
  CHECK(x.tone(ch.before, 200.0, 2 * kPpq, 5 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.tone(ch.before, 600.0, 2 * kPpq, 5 * kPpq) < 1e-6);
  MESSAGE("added " << dbOf(added) << " dB, the third harmonic " << dbOf(third) << " dB, of " << dbOf(x.tone(ch.after, 600.0, 2 * kPpq, 5 * kPpq)));
  if (drive) {
    CHECK(third == doctest::Approx(x.tone(ch.after, 600.0, 2 * kPpq, 5 * kPpq)).epsilon(0.1));
  } else {
    CHECK(added < 1e-5);
    CHECK(x.gainDb(ch.gain, 200.0, 2 * kPpq, 5 * kPpq) == doctest::Approx(-12.0).epsilon(0.03));
  }
}

TEST_CASE("VS.12 sums: solo: a sum that would miss something is not printed, what was printed stays") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B"), c = x.Rig::tone(4, "C");
  const TrackId g = x.group({a, b});
  x.look();
  const VisualizerChain ch = x.chain(g), all = x.chain(x.master());
  x.beats(0.5);
  x.play(4.0);
  // Half as loud now: whatever is printed shows.
  x.level = [](uint32_t, int64_t) { return 0.5; };
  bool ofGroup = false;
  SUBCASE("a member") { x.dispatch(SetTrackSolo{a, true}); }
  SUBCASE("the group") {
    ofGroup = true;  // (all of it is heard)
    x.dispatch(SetTrackSolo{g, true});
  }
  SUBCASE("another track") { x.dispatch(SetTrackSolo{c, true}); }
  x.beats(0.5);
  x.play(4.0);
  for (const uint32_t s : {all.before, all.after, all.gain, all.added}) CHECK(x.printed(s, 0, 4 * kPpq) == 4 * 48);
  for (const uint32_t t : {0u, 2u, 4u}) {
    CHECK(x.tone(all.before, kHz[t], kPpq, 3 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
    CHECK(x.tone(all.after, kHz[t], kPpq, 3 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  }
  for (const uint32_t t : {0u, 2u}) CHECK(x.tone(ch.before, kHz[t], kPpq, 3 * kPpq) == doctest::Approx(ofGroup ? 0.25 : 1.0).epsilon(0.05));
  // The solo is let go: all of it again.
  for (const TrackId t : {a, g, c}) x.dispatch(SetTrackSolo{t, false});
  x.beats(0.5);
  x.play(4.0);
  for (const uint32_t t : {0u, 2u, 4u}) CHECK(x.tone(all.after, kHz[t], kPpq, 3 * kPpq) == doctest::Approx(0.25).epsilon(0.05));
}

TEST_CASE("VS.12 sums: an edit of a member outdates the sum, one of the group's EQ only what comes after it") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B"), c = x.Rig::tone(4, "C");
  const TrackId g = x.group({a, b});
  x.look();
  (void)x.chain(g), (void)x.chain(x.master());
  x.beats(0.5);
  x.play(3.0);
  struct Of {
    uint32_t before, after;
  };
  auto of = [&](TrackId t) { return Of{x.chain(t).beforeRevision, x.chain(t).afterRevision}; };
  auto paint = [&](TrackId t) {
    ops::PaintBandEdit e;
    e.hz = 520.0, e.q = 1.0, e.gainDb = -12.0;
    const auto made = ops::paintBands(*x.store.current(), x.store.ids(), t, std::span(&e, 1), "EQ");
    REQUIRE(made.ok());
    x.dispatch(made->command);
    x.beats(0.05);
    x.landed();
    x.beats(0.5);  // (heard for a while: a state that nothing is printed at is not kept)
  };
  const Of g0 = of(g), m0 = of(x.master());
  const auto v = [&](uint32_t s) { return x.svc->prints().view().revision(s, 48); };
  CHECK(v(x.chain(g).before) == g0.before);
  CHECK(v(x.chain(g).after) == g0.after);
  CHECK(v(x.chain(g).gain) == g0.after);
  CHECK(v(x.chain(x.master()).before) == m0.before);
  CHECK(v(x.chain(x.master()).added) == m0.after);
  paint(b);
  const Of g1 = of(g), m1 = of(x.master());
  CHECK(g1.before > g0.before);
  CHECK(g1.after > g0.after);
  CHECK(m1.before > m0.before);
  CHECK(m1.after > m0.after);
  paint(g);
  const Of g2 = of(g), m2 = of(x.master());
  CHECK(g2.before == g1.before);
  CHECK(g2.after == g1.after);  // (an EQ at the end: what it does to the print is known)
  CHECK(m2.before > m1.before);
  const size_t states = x.chain(x.master()).paint == nullptr ? 0 : x.chain(x.master()).paint->size();
  paint(x.master());
  const Of m3 = of(x.master());
  CHECK(of(g).before == g2.before);
  CHECK(of(g).after == g2.after);
  CHECK(m3.before == m2.before);
  CHECK(m3.after == m2.after);
  REQUIRE(x.chain(x.master()).paint != nullptr);
  CHECK(x.chain(x.master()).paint->size() == states + 1);
  x.beats(0.5);
  x.play(3.0);
  CHECK(v(x.chain(g).before) == g2.before);
  for (const TrackId t : {g, x.master()}) {
    CHECK(v(x.chain(t).gain) == x.chain(t).paint->back().revision);
    CHECK(v(x.chain(t).after) == x.chain(t).paint->back().revision);
    CHECK(v(x.chain(t).after) > x.chain(t).afterRevision);
  }
  (void)c;
}

namespace {

// Three tracks, two of them in a group, whose EQs change. What is said of the columns that were printed before.
struct Still : Sums {
  TrackId a, b, c, g;
  Still() {
    a = Rig::tone(0, "A"), b = Rig::tone(2, "B"), c = Rig::tone(4, "C");
    g = group({a, b});
  }
  DeviceId paint(TrackId t, const ops::PaintBandEdit& e) {
    const auto made = ops::paintBands(*store.current(), store.ids(), t, std::span(&e, 1), "EQ");
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    dispatch(made->command);
    return made->devices.size() > 1 ? made->devices[1] : DeviceId{};
  }
  DeviceId bell(TrackId t, double db, DeviceId band = {}) {
    ops::PaintBandEdit e;
    e.band = band, e.hz = 520.0, e.q = 1.0, e.gainDb = db;
    return paint(t, e);
  }
  DeviceId stroke(TrackId t, Ticks from, Ticks to) {  // a brush's: nothing outside of it
    ops::PaintBandEdit e;
    e.hz = 520.0, e.q = 1.0, e.gainDb = 0.0;
    ops::PaintStretch s;
    s.gain = {{from, 0.5f, 0.0f, {}}, {(from + to) / 2, 0.2f, 0.0f, {}}, {to, 0.5f, 0.0f, {}}};  // (0.5: 0 dB)
    e.stretches = {s};
    return paint(t, e);
  }
  void settled() {
    beats(0.05);
    landed();
    rest();
  }
  // Which of the first `beats` sixteenths are out of date, as a row of letters: '.' right, 'x' not, '-' never printed.
  std::string row(uint32_t print, uint32_t revision, const std::shared_ptr<const views::StillRights>& still, int sixteenths = 16) {
    std::string s;
    const auto v = svc->prints().view();
    for (int k = 0; k < sixteenths; ++k) {
      const Ticks from = k * kPpq / 4;
      bool any = false, old = false;
      for (Ticks t = from; t < from + kPpq / 4; t += kCol)
        if (const uint32_t p = v.revision(print, t / kCol); p != 0) any = true, old = old || views::outdatedPrint(p, revision, still.get(), static_cast<double>(t), static_cast<double>(t + kCol));
      s += !any ? '-' : old ? 'x' : '.';
    }
    return s;
  }
  std::string before(TrackId t) { return row(chain(t).before, chain(t).beforeRevision, chain(t).beforeStill); }
  std::string after(TrackId t) { return row(chain(t).after, chain(t).afterRevision, chain(t).afterStill); }
  std::string added(TrackId t) { return row(chain(t).added, chain(t).afterRevision, chain(t).afterStill); }
  std::string own(TrackId t) { return row(source(t).source, source(t).revision, source(t).still); }
  void ready(double before = 0.5) {  // (a Track Delay: that long more, until what was played with the edit before is through it)
    look();
    (void)chain(g), (void)chain(master());
    beats(before);
    play(4.0);
  }
};

const std::string kRight(16, '.'), kOld(16, 'x');

}  // namespace

TEST_CASE("VS.12 revisions: what changed by the exact EQs of those heard in it alone is told apart, and who is heard in what") {
  Still x;
  auto made = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Return, {}, "R");
  REQUIRE(made.ok());
  x.dispatch(made->command);
  const TrackId r = made->tracks.at(0);
  playback_fixture::wireSeries(x.store);
  x.dispatch(SetSendLevel{x.c, r, -6.0f});
  app::RevisionTracker tracker;
  (void)tracker.changed(x.store.current());
  using Master = app::RevisionTracker::Master;
  Master m = tracker.takeMaster();
  const std::pair<TrackId, char> names[] = {{x.a, 'a'}, {x.b, 'b'}, {x.c, 'c'}, {x.g, 'g'}, {r, 'r'}};
  auto outdated = [&] {  // changed | by its own EQs alone | by those of others alone
    const std::vector<uint32_t> all = tracker.changed(x.store.current()), own = tracker.takePaintOnly(), fed = tracker.takeFed();
    m = tracker.takeMaster();
    std::string s[3];
    for (const auto& [t, n] : names) {
      const bool mine = std::binary_search(own.begin(), own.end(), t.value), others = std::binary_search(fed.begin(), fed.end(), t.value);
      if (std::binary_search(all.begin(), all.end(), t.value)) s[mine ? 1 : others ? 2 : 0] += n;
      else { CHECK(!mine); CHECK(!others); }
    }
    return s[0] + "|" + s[1] + "|" + s[2];
  };
  const auto heard = [&](TrackId from, TrackId to) {
    const auto& e = tracker.edges();
    return std::find(e.begin(), e.end(), std::pair{from.value, to.value}) != e.end();
  };
  CHECK(heard(x.a, x.g)); CHECK(heard(x.b, x.g)); CHECK(heard(x.g, x.master())); CHECK(heard(x.c, r)); CHECK(heard(x.c, x.master())); CHECK(heard(r, x.master()));
  CHECK_FALSE(heard(x.a, x.master())); CHECK_FALSE(heard(x.c, x.g)); CHECK_FALSE(heard(x.a, r));
  const DeviceId band = x.bell(x.b, -6.0);
  CHECK(outdated() == "|b|g");
  CHECK(m == Master::Fed);
  (void)x.bell(x.b, -9.0, band), (void)x.bell(x.g, 3.0);
  CHECK(outdated() == "|b|g");  // (its own as well: its members' decide)
  (void)x.bell(x.c, -9.0);
  CHECK(outdated() == "|c|r");
  CHECK(m == Master::Fed);
  (void)x.bell(x.master(), -9.0);
  CHECK(outdated() == "||");
  CHECK(m == Master::PaintOnly);
  // Anything else on the way, and it is no longer the EQs alone.
  (void)x.bell(x.b, -12.0, band), x.dispatch(SetTrackDelay{x.a, 1.0f});
  CHECK(outdated() == "ag|b|");
  CHECK(m == Master::Changed);
  (void)x.bell(x.b, -6.0, band), x.dispatch(SetTrackDelay{x.g, 1.0f});
  CHECK(outdated() == "g|b|");
  CHECK(m == Master::Changed);
  // (VS.34: the volume and the pan are as exact as an EQ)
  (void)x.bell(x.b, -9.0, band), x.dispatch(SetTrackVolume{x.a, -6.0f}), x.dispatch(SetTrackPan{x.a, -0.5f});
  CHECK(outdated() == "|ab|g");
  CHECK(m == Master::Fed);
  CHECK(outdated() == "||");
  CHECK(m == Master::Same);
}

TEST_CASE("VS.12 still right: an EQ edit of a member and its undo: what was printed before it is right again, everywhere it is heard") {
  Still x;
  x.ready();
  const TrackId m = x.master();
  for (const TrackId t : {x.g, m}) { CHECK(x.before(t) == kRight); CHECK(x.after(t) == kRight); CHECK(x.added(t) == kRight); }
  (void)x.bell(x.b, -12.0);
  x.settled();
  CHECK(x.own(x.b) == kRight);  // (its own print: what the EQ does to it is known)
  CHECK(x.own(x.g) == kOld);
  for (const TrackId t : {x.g, m}) { CHECK(x.before(t) == kOld); CHECK(x.after(t) == kOld); CHECK(x.added(t) == kOld); }
  // The first half is played with it.
  x.play(2.0);
  const std::string half = "........xxxxxxxx";
  for (const TrackId t : {x.g, m}) { CHECK(x.before(t) == half); CHECK(x.after(t) == half); }
  REQUIRE(x.store.undo());
  x.settled();
  // (what the windows hear across the end of the half is printed at neither)
  for (const TrackId t : {x.g, m}) {
    CHECK(x.before(t).substr(9) == kRight.substr(9)); CHECK(x.before(t).substr(0, 7) == kOld.substr(0, 7));
    CHECK(x.after(t).substr(9) == kRight.substr(9)); CHECK(x.after(t).substr(0, 7) == kOld.substr(0, 7));
    CHECK(x.added(t).substr(9) == kRight.substr(9)); CHECK(x.added(t).substr(0, 7) == kOld.substr(0, 7));
  }
  CHECK(x.own(x.g).substr(9) == kRight.substr(9));
  // And redone: the other half.
  REQUIRE(x.store.redo());
  x.settled();
  for (const TrackId t : {x.g, m}) CHECK(x.before(t) == half);
  // What is no EQ (and none of the mixer's) makes all of it old, for good.
  REQUIRE(x.store.undo());
  x.dispatch(SetTrackDelay{x.b, 1.0f});
  x.settled();
  for (const TrackId t : {x.g, m}) { CHECK(x.before(t) == kOld); CHECK(x.after(t) == kOld); }
  CHECK(x.before(m) == kOld);
}

TEST_CASE("VS.12 still right: a stroke on a member outdates its bars in the sum it goes into, and what comes after it in the sums behind effects") {
  Still x;
  x.ready();
  const TrackId m = x.master();
  const DeviceId band = x.stroke(x.b, kPpq, 2 * kPpq);
  x.settled();
  // (a third of a beat on either side: a window hears a little of what is beside its column)
  CHECK(x.before(x.g) == "..xxxxxxxx......");
  CHECK(x.after(x.g) == "..xxxxxxxxxxxxxx");   // (the group's chain may have a tail)
  CHECK(x.own(x.g) == "..xxxxxxxxxxxxxx");
  CHECK(x.before(m) == "..xxxxxxxxxxxxxx");   // (b is heard in it through the group)
  // On a track that goes straight into the master, and that one's outdated bars add up.
  (void)x.stroke(x.c, 3 * kPpq, 4 * kPpq);
  x.settled();
  CHECK(x.before(x.g) == "..xxxxxxxx......");
  CHECK(x.before(m) == "..xxxxxxxxxxxxxx");
  // Taken back: only the other one's.
  ops::PaintBandEdit gone;
  gone.band = band, gone.remove = true;
  (void)x.paint(x.b, gone);
  x.settled();
  CHECK(x.before(x.g) == kRight);
  CHECK(x.after(x.g) == kRight);
  CHECK(x.before(m) == "..........xxxxxx");
  CHECK(x.after(m) == "..........xxxxxx");
}

TEST_CASE("VS.12 still right: a stroke on a member with a Track Delay outdates the bars it is heard in") {
  // (A lane plays in time and the delay comes after it; one that is ahead makes all the others later, and the print puts that back.)
  for (const bool late : {true, false}) {
    CAPTURE(late);
    Still x;
    x.dispatch(SetTrackDelay{x.b, late ? 500.0f : -500.0f});  // a beat
    x.ready(2.0);
    const TrackId m = x.master();
    REQUIRE(x.before(x.g) == kRight);
    (void)x.stroke(x.b, kPpq, 2 * kPpq);
    x.settled();
    CHECK(x.before(x.g) == (late ? "..xxxxxxxxxxxx.." : "xxxxxxxxxx......"));  // (what is not known apart, the place without it, too)
    CHECK(x.before(m) == (late ? "..xxxxxxxxxxxxxx" : "xxxxxxxxxxxxxxxx"));
    REQUIRE(x.store.undo());
    x.settled();
    CHECK(x.before(x.g) == kRight);
  }
}

TEST_CASE("VS.12 still right: an edit is in a sum once what was heard before it is through the latest of its members") {
  Still x;
  x.dispatch(SetTrackDelay{x.b, 500.0f});
  x.look();
  (void)x.chain(x.g), (void)x.chain(x.master());
  x.beats(0.5);
  x.link->play(0);
  x.beats(3.0);
  x.dispatch(SetTrackVolume{x.b, -30.0f});
  x.beats(5.0);
  x.link->stop();
  x.beats(1.5);
  x.rest();
  const VisualizerChain g = x.chain(x.g), m = x.chain(x.master());
  for (const auto& [print, revision] : {std::pair{g.before, g.beforeRevision}, std::pair{g.after, g.afterRevision}, std::pair{m.before, m.beforeRevision}, std::pair{m.after, m.afterRevision}}) {
    CAPTURE(print);
    std::vector<int64_t> now;  // the columns that say they are as it sounds since
    {
      const auto v = x.svc->prints().view();
      for (int64_t c = 0; c < 8 * 48; ++c)
        if (v.revision(print, c) >= revision) now.push_back(c);
    }
    CHECK(now.size() > 2 * 48);
    int loud = 0;
    for (const int64_t c : now) loud += x.tone(print, 520.0, c * kCol, (c + 1) * kCol) > 0.1 ? 1 : 0;
    CHECK(loud == 0);
  }
}

TEST_CASE("VS.12 still right: a long drag on a member: every step outdates, letting go where it began does not") {
  Still x;
  const DeviceId band = x.bell(x.b, -3.0);
  x.ready();
  const TrackId m = x.master();
  const uint32_t then = x.chain(x.g).beforeRevision;
  x.link->play(8 * kPpq);
  for (int k = 0; k < 80; ++k) {
    (void)x.bell(x.b, -3.0 - 0.1 * k, band);
    x.beats(0.05);
  }
  x.settled();
  CHECK(x.before(x.g) == kOld);
  CHECK(x.before(m) == kOld);
  CHECK(x.chain(x.g).beforeRevision < then + 20);  // (steps nothing was printed at leave no state)
  (void)x.bell(x.b, -3.0, band);
  x.settled();
  x.link->stop();
  x.beats(0.5);
  x.rest();
  for (const TrackId t : {x.g, m}) { CHECK(x.before(t) == kRight); CHECK(x.after(t) == kRight); }
}

TEST_CASE("VS.12 still right: heard by a send as well: undone it is right again, in the return and the sums") {
  Still x;
  auto made = ops::createTrack(*x.store.current(), x.store.ids(), TrackKind::Return, {}, "R");
  REQUIRE(made.ok());
  x.dispatch(made->command);
  const TrackId r = made->tracks.at(0);
  playback_fixture::wireSeries(x.store);
  x.dispatch(SetSendLevel{x.c, r, -6.0f});
  x.ready();
  const TrackId m = x.master();
  CHECK(x.own(r) == kRight);
  (void)x.bell(x.c, -12.0);
  x.settled();
  CHECK(x.own(r) == kOld);
  CHECK(x.own(x.g) == kRight);  // (nothing of c is in it)
  CHECK(x.before(x.g) == kRight);
  CHECK(x.before(m) == kOld);
  REQUIRE(x.store.undo());
  x.settled();
  CHECK(x.own(r) == kRight);
  CHECK(x.before(m) == kRight);
  CHECK(x.after(m) == kRight);
}

TEST_CASE("VS.12 sums: who goes into a chain changes while it plays; a deleted group's is gone; the master is in no list") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B"), c = x.Rig::tone(4, "C");
  const TrackId g = x.group({a, b});
  x.look();
  for (const views::VisualizerSource& s : x.svc->sources()) CHECK(s.track != x.master());
  CHECK(x.svc->sources().size() == 4);
  CHECK(x.svc->chain(a, false) == nullptr);
  const uint32_t before = x.chain(g).before, all = x.chain(x.master(), false).before;
  x.link->play(0);
  x.beats(2.0);
  x.dispatch(SetTrackOutput{b, Output{OutputKind::Master, {}}});
  x.landed();
  CHECK(x.chain(g).members == std::vector<uint32_t>{x.slot(a)});
  CHECK(x.chain(x.master()).members.size() == 3);
  x.beats(3.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  CHECK(x.tone(before, kHz[2], kPpq, 2 * kPpq - 2 * kCol) == doctest::Approx(1.0).epsilon(0.1));
  CHECK(x.tone(before, kHz[2], 3 * kPpq, 5 * kPpq) < 1e-6);
  CHECK(x.tone(before, kHz[0], 3 * kPpq, 5 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.tone(all, kHz[2], 3 * kPpq, 5 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  x.apply(ops::ungroupTracks(*x.store.current(), std::span(&g, 1)));
  x.landed();
  CHECK(x.svc->chain(g, true) == nullptr);
  x.rest();
  CHECK(x.printed(before, 0, 4 * kPpq) == 0);
  (void)c;
}

TEST_CASE("VS.12 sums: the sum of one track is that track's print, every column of its attacks too") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A");
  x.signal = [](uint32_t c, int64_t n) { const double t = std::fmod(static_cast<double>(n) / kSr * 2.0, 1.0); return c == 0 ? std::exp(-5.0 * t) * sine(200.0, n) : 0.0; };
  x.look();
  const uint32_t sum = x.chain(x.master(), false).before;
  x.beats(0.5);
  x.play(6.0);
  double most = 0.0;
  for (Ticks k = kPpq; k < 5 * kPpq; k += kCol) {
    const double p = dbOf(x.power(x.slot(a), k, k + kCol)), q = dbOf(x.power(sum, k, k + kCol));
    if (std::max(p, q) > -50.0) most = std::max(most, std::fabs(p - q));
  }
  CHECK(most < 1.0);
}

TEST_CASE("VS.12 sums: a project is opened while the window is there: the whole song's sum is there without being asked for") {
  Sums x;
  (void)x.Rig::tone(0, "A");
  x.look();
  x.store.reset(playback_fixture::unwiredDefaultProject());
  (void)x.Rig::tone(2, "B");
  x.landed();
  x.beats(0.5);
  x.play(4.0);
  CHECK(x.printed(x.chain(x.master(), false).before, 0, 4 * kPpq) == 4 * 48);
}

TEST_CASE("VS.12 sums: pauses are no part of a chain's gain, also zoomed out, and a muted group's is nothing") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A");
  const TrackId g = x.group({a});
  // A quarter of a beat of sound on every beat, and nothing at all between.
  x.signal = [](uint32_t c, int64_t n) { return c == 0 && std::fmod(static_cast<double>(n) / kSr * 2.0, 1.0) < 0.25 ? sine(200.0, n) : 0.0; };
  x.look();
  const uint32_t gain = x.chain(g).gain;
  x.beats(0.5);
  x.play(12.0);
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(200.0f) + 0.5f);
  const auto coarse = [&] {  // the least and the most of the coarsest columns (1.3 beats), dB
    double lo = 1e9, hi = -1e9;
    x.svc->prints().view().blocks(gain, 0, 12 * 48, 3, [&](const dsp::PrintStore::Block& b) {
      for (uint32_t i = 0; i < b.columns; ++i) {
        const int64_t c = b.column + int64_t{i} * dsp::PrintStore::span(b.level);
        if (c < 2 * 48 || c + dsp::PrintStore::span(b.level) > 11 * 48) continue;
        const double p = b.cells ? x.svc->prints().levelPower(b.levels[size_t{i} * dsp::PrintStore::kRows + row]) : 0.0;
        lo = std::min(lo, dbOf(p) - VisualizerChain::kGainDb), hi = std::max(hi, dbOf(p) - VisualizerChain::kGainDb);
      }
    });
    return std::pair{lo, hi};
  };
  CHECK(coarse().first > -0.6);
  CHECK(coarse().second < 0.6);
  x.dispatch(SetTrackMute{g, true});
  x.beats(0.5);
  x.play(12.0);
  CHECK(x.tone(x.slot(a), 200.0, 2 * kPpq, 11 * kPpq) > 0.1);  // (its own print is in front of the group's mute)
  CHECK(coarse().second < -50.0);
}

TEST_CASE("VS.12 sums: a track a whole second late: the others wait for it, and none of it is overwritten till then") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B");
  x.look();
  x.dispatch(SetTrackDelay{b, 1000.0f});
  x.landed();
  const uint32_t sum = x.chain(x.master(), false).before;
  x.beats(2.0);  // (so large a delay makes a new ring, and a sum begins once that holds what goes into its first frame)
  x.play(6.0);
  CHECK(x.printed(sum, kPpq, 5 * kPpq) == 4 * 48);
  x.dispatch(SetTrackDelay{b, -1000.0f});
  x.landed();
  x.play(6.0);
  CHECK(x.printed(sum, kPpq, 3 * kPpq) == 2 * 48);
  CHECK(x.svc->prints().view().printed(sum, kPpq, 3 * kPpq, x.chain(x.master(), false).beforeRevision));
  CHECK(x.tone(sum, kHz[0], kPpq, 3 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.tone(sum, kHz[2], kPpq, 3 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  (void)a;
}

TEST_CASE("VS.15 sums: a group with a Track Delay: the gain is of the same moments, and lies where the members do") {
  for (const float ms : {250.0f, 500.0f, -500.0f}) {
    CAPTURE(ms);
    Sums x;
    // Half a beat on every beat, each of another level: held against another beat's the gain would show it.
    const double level[] = {1.0, 0.3, 0.7, 0.2, 0.9, 0.4, 0.6, 0.25};
    x.signal = [&](uint32_t c, int64_t n) { return c == 2 && n % 24000 < 12000 ? level[(n / 24000) % 8] * sine(kHz[2], n) : 0.0; };
    const TrackId a = x.Rig::tone(2, "A"), g = x.group({a});
    ops::PaintBandEdit e;  // the group's EQ: a deep cut over the hit on beat 5, and nowhere else
    e.hz = kHz[2], e.q = 0.5, e.gainDb = 0.0;
    ops::PaintStretch s;
    const auto at = [](double beat, double db) { return Breakpoint{static_cast<Ticks>(beat * kPpq), static_cast<float>(paintPosition(BandRole::Gain, db)), 0.0f, {}}; };
    s.gain = {at(4.9, 0.0), at(4.95, -18.0), at(5.6, -18.0), at(5.7, 0.0)};
    e.stretches = {s};
    const auto made = ops::paintBands(*x.store.current(), x.store.ids(), PaintTarget{g}, std::span(&e, 1), "EQ");
    REQUIRE(made.ok());
    x.dispatch(made->command);
    x.dispatch(SetTrackVolume{g, -6.0f});
    x.dispatch(SetTrackDelay{g, ms});
    x.look();
    const VisualizerChain ch = x.chain(g);
    x.beats(3.5);
    x.play(10.0);
    const double late = static_cast<double>(ms) / 500.0;
    for (int beat = 2; beat < 8; ++beat) {
      CAPTURE(beat);
      const Ticks from = beat * kPpq + kPpq / 8, to = beat * kPpq + 3 * kPpq / 8, heard = static_cast<Ticks>(late * kPpq);
      const double cut = beat == 5 ? 18.0 : 0.0, in = x.power(ch.before, from, to);
      CHECK(x.gainDb(ch.gain, kHz[2], from, to) == doctest::Approx(-6.0 - cut).epsilon(0.05));
      CHECK(10.0 * std::log10(x.power(ch.after, from + heard, to + heard) / in) == doctest::Approx(-6.0 - cut).epsilon(0.05));
      CHECK(x.power(ch.added, from, to) < 1e-3 * in);
    }
  }
}

TEST_CASE("VS.12 sums: the window is closed and opened, and the chain is turned on, while it plays") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B");
  const TrackId g = x.group({a, b});
  x.look();
  x.link->play(0);
  x.beats(2.0);
  const VisualizerChain ch = x.chain(g);
  x.beats(2.0);
  x.svc->look(false);
  x.beats(1.0);
  x.svc->look(true);
  x.beats(3.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  // The group's own print has no hole where its chain was asked for, but for what reaches across.
  CHECK(x.printed(ch.after, 0, 2 * kPpq - kPpq / 8) == 2 * 48 - 6);
  CHECK(x.printed(ch.after, 2 * kPpq + kPpq / 4, 4 * kPpq - kPpq / 8) == 2 * 48 - 18);
  CHECK(x.printed(ch.before, 0, 2 * kPpq - kPpq / 8) == 0);
  CHECK(x.printed(ch.before, 2 * kPpq + kPpq / 4, 4 * kPpq - kPpq / 8) == 2 * 48 - 18);
  CHECK(x.printed(ch.before, 5 * kPpq + kPpq / 4, 8 * kPpq - kPpq / 8) == 3 * 48 - 18);
  CHECK(x.power(ch.added, 5 * kPpq + kPpq / 2, 7 * kPpq) < 1e-6);
  CHECK(x.gainDb(ch.gain, kHz[0], 6 * kPpq, 7 * kPpq) == doctest::Approx(0.0).epsilon(0.05).scale(1.0));
}

TEST_CASE("VS.12 sums: the chain of a group with a Track Delay is turned on while it plays: its windows are cut anew, and none that is half empty is printed") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B");
  const TrackId g = x.group({a, b});
  x.dispatch(SetTrackDelay{g, 3.0f});  // (no multiple of a hop: what leaves the group had its windows elsewhere until now)
  x.look();
  x.link->play(0);
  x.beats(2.0);
  const VisualizerChain ch = x.chain(g);
  x.beats(2.0);
  x.link->stop();
  x.beats(1.0);
  x.rest();
  REQUIRE(ch.after == x.slot(g));
  CHECK(x.printed(ch.after, kPpq / 4, 3 * kPpq / 2) == 60);
  CHECK(x.printed(ch.after, 3 * kPpq / 2, 5 * kPpq / 2) < 48);  // (they were cut: there is a hole)
  CHECK(x.printed(ch.after, 5 * kPpq / 2, 4 * kPpq - kPpq / 4) == 60);
  const double level = x.power(ch.after, kPpq / 2, 3 * kPpq / 2);
  double least = 1e9;
  for (int64_t c = kPpq / 4 / kCol; c < (4 * kPpq - kPpq / 4) / kCol; ++c)
    if (x.printed(ch.after, c * kCol, (c + 1) * kCol) != 0) least = std::min(least, x.power(ch.after, c * kCol, (c + 1) * kCol));
  CHECK(10.0 * std::log10(least / level) > -1.0);
}

TEST_CASE("VS.12 sums: of all of it only the master's sum is always analysed; a group's while it is shown, what leaves a chain while After is on") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(2, "B"), c = x.Rig::tone(4, "C");
  const TrackId g = x.group({a, b});
  x.look();
  x.link->play(0);
  x.beats(1.0);
  const auto transforms = [&] {  // in a beat, and columns
    const app::VisualizerService::Stats was = x.svc->stats();
    x.beats(1.0);
    const app::VisualizerService::Stats is = x.svc->stats();
    return std::pair{is.transforms - was.transforms, is.columns - was.columns};
  };
  const auto never = transforms();  // [1, 2)
  const VisualizerChain ch = x.chain(g), all = x.chain(x.master());
  x.beats(1.0);
  const auto on = transforms();  // [3, 4)
  CHECK(on.first > never.first * 5 / 4);  // (four sources and a sum, and: another sum, what leaves the master)
  x.svc->shows(x.master(), false);
  x.beats(1.0);
  const auto off = transforms();  // [5, 6)
  CHECK(off.first == never.first);
  CHECK(off.second == never.second);
  // Changed while nobody looks: that is known when it is looked at again.
  x.dispatch(SetTrackVolume{a, -6.0f});
  x.beats(1.0);
  const uint32_t was = ch.beforeRevision;
  x.svc->shows(g, true);
  (void)x.chain(g), (void)x.chain(x.master());
  x.beats(3.0);  // [7, 10)
  x.link->stop();
  x.beats(1.0);
  x.rest();
  for (const uint32_t s : {ch.before, ch.gain, ch.added, all.after, all.gain, all.added}) {
    CAPTURE(s);
    CHECK(x.printed(s, 0, 2 * kPpq - kPpq / 8) == 0);
    CHECK(x.printed(s, 2 * kPpq + 3 * kPpq / 8, 4 * kPpq - kPpq / 8) == 2 * 48 - 24);
    CHECK(x.printed(s, 4 * kPpq + kPpq / 4, 7 * kPpq - kPpq / 8) == 0);
    CHECK(x.printed(s, 7 * kPpq + 3 * kPpq / 8, 10 * kPpq - kPpq / 8) == 3 * 48 - 24);
  }
  // The master's from the start, and without a break where After was switched off (at 4); switched on, it begins anew.
  CHECK(x.printed(all.before, 0, 2 * kPpq - kPpq / 8) == 2 * 48 - 6);
  CHECK(x.printed(all.before, 2 * kPpq + 3 * kPpq / 8, 7 * kPpq - kPpq / 8) == 5 * 48 - 24);
  CHECK(x.printed(all.before, 7 * kPpq + 3 * kPpq / 8, 10 * kPpq - kPpq / 8) == 3 * 48 - 24);
  CHECK(x.printed(x.slot(a), 0, 10 * kPpq - kPpq / 8) == 10 * 48 - 6);  // (the tracks go on all the time)
  CHECK(x.printed(x.slot(g), 2 * kPpq + kPpq / 4, 7 * kPpq - kPpq / 8) == 5 * 48 - 18);
  const VisualizerChain& now = x.chain(g);
  CHECK(now.beforeRevision > was);
  CHECK(x.svc->prints().view().printed(ch.before, 8 * kPpq, 9 * kPpq, now.beforeRevision));
  CHECK_FALSE(x.svc->prints().view().printed(ch.before, 2 * kPpq + kPpq / 4, 3 * kPpq, now.beforeRevision));
  CHECK(x.tone(ch.before, kHz[0], 8 * kPpq, 9 * kPpq) == doctest::Approx(std::pow(10.0, -0.6)).epsilon(0.05));
  CHECK(x.power(all.added, 8 * kPpq, 9 * kPpq) < 1e-6);
  // The window closed: nothing. Open again: as at first.
  x.svc->shows(x.master(), false);
  x.svc->look(false);
  x.link->play(0);
  x.beats(1.0);
  CHECK(transforms() == std::pair{uint64_t{0}, uint64_t{0}});
  x.svc->look(true);
  x.beats(1.0);
  CHECK(transforms().first == never.first);
  (void)c;
}

TEST_CASE("VS.12 sums: more groups were looked at than there are numbers: the one that is longest gone gives its own to the next") {
  Sums x;
  const TrackId a = x.Rig::tone(0, "A");
  const TrackId g = x.group({a});
  std::vector<TrackId> more;
  for (uint32_t i = 0; i < VisualizerService::kMostSums + 4; ++i) {
    Track t = makeTrack(x.store.ids().track(), TrackKind::Group, "G" + std::to_string(i));
    more.push_back(t.id);
    x.dispatch(AddTrack{std::make_shared<const Track>(std::move(t)), {}});
  }
  x.look();
  const uint32_t master = x.chain(x.master(), false).before;
  const auto shown = [&](TrackId t) {
    const VisualizerChain c = x.chain(t, false);
    x.svc->shows(t, false);
    x.beats(0.5);  // (its first column comes about 141 ms after: the service's next turn, kSettleSeconds, half the long window. A quarter beat is 125.)
    return c;
  };
  const uint32_t first = shown(g).before;
  x.play(3.0);
  REQUIRE(x.printed(first, 0, kPpq) == 48);
  bool again = false;
  for (const TrackId t : more) {
    const VisualizerChain c = shown(t);  // (never refused)
    CHECK(c.track == t);
    CHECK(c.before != master);
    again = again || c.before == first;
  }
  CHECK(again);
  // The first one is new when it is shown again: nothing of what the others had there, and it is printed as before.
  const VisualizerChain now = shown(g);
  CHECK(x.printed(now.before, 0, kPpq) == 0);
  x.play(3.0);
  CHECK(x.printed(now.before, 0, kPpq) == 48);
  CHECK(x.tone(now.before, 200.0, kPpq, 2 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.chain(x.master(), false).before == master);
}

TEST_CASE("VS.12 live: with the JIT's code two tracks in antiphase vanish in the sum, a wide pad does not") {
  Sums x;
  x.jit = true;
  const TrackId a = x.Rig::tone(0, "A"), b = x.Rig::tone(1, "B"), pad = x.Rig::tone(6, "Pad");
  x.dispatch(SetTrackAudioInput{pad, AudioInput{6, 2}});
  // The pad: 900 Hz only in the difference of its sides, 1400 Hz a quarter apart on them, 2300 Hz on the left.
  x.signal = [](uint32_t c, int64_t n) {
    if (c == 0) return sine(200.0, n);
    if (c == 1) return -sine(200.0, n);
    if (c == 6) return sine(900.0, n) + sine(1400.0, n) + sine(2300.0, n);
    return c == 7 ? -sine(900.0, n) + std::cos(6.283185307179586 * 1400.0 / kSr * static_cast<double>(n)) : 0.0;
  };
  x.look();
  const VisualizerChain all = x.chain(x.master());
  x.beats(1.0);
  x.play(5.0);
  CHECK(x.tone(x.slot(a), 200.0, kPpq, 4 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  CHECK(x.tone(x.slot(b), 200.0, kPpq, 4 * kPpq) == doctest::Approx(1.0).epsilon(0.05));
  for (const uint32_t s : {all.before, all.after}) {
    CAPTURE(s);
    CHECK(x.tone(s, 200.0, kPpq, 4 * kPpq) < 1e-6);
    for (const double hz : {900.0, 1400.0, 2300.0}) {
      CAPTURE(hz);
      const double own = x.tone(x.slot(pad), hz, kPpq, 4 * kPpq);
      CHECK(own > 0.4);
      CHECK(x.tone(s, hz, kPpq, 4 * kPpq) == doctest::Approx(own).epsilon(0.01));
    }
  }
}

TEST_CASE("VS.12 live: a track asleep on its render (AF.2) prints what it printed live, in its own print and in the sum; a stroke on it wakes it, outdates what it touches and is heard") {
  using State = ProjectLink::TrackSleepState;
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "pq_test_visualizer_asleep";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  {
    Sums x;
    x.config = [&](LinkConfig& c) { c.freeze = true, c.projectDir = dir.string(); };
    x.options = [](VisualizerService::Options& o) { o.tailSeconds = 1e9; };  // (OPT C3: every lap is printed, it is what this compares)
    std::vector<std::pair<Ticks, Ticks>> hits;
    for (int k = 0; k < 8; ++k) hits.push_back({k * kPpq, k * kPpq + kPpq / 2});
    const TrackId a = x.notes(hits), b = x.Rig::tone(6, "Beside");
    x.look();
    x.link->setLoop({0, 8 * kPpq, true});
    const VisualizerChain all = x.chain(x.master());
    x.beats(1.0);
    const uint32_t slots[] = {x.slot(a), all.before, all.after};
    const auto run = [&](double beats) {
      for (int k = 0; k < static_cast<int>(8.0 * beats); ++k) x.beats(0.125), (void)x.link->playhead();
    };
    const auto lap = [&] {  // a lap of the loop, whole: its prints, by column, and how many columns were written
      const uint64_t was = x.svc->stats().columns;
      run(8.0);
      const uint64_t wrote = x.svc->stats().columns - was;
      std::vector<double> out;
      for (const uint32_t s : slots)
        for (Ticks k = 0; k < 8 * kPpq; k += kCol) out.push_back(dbOf(x.power(s, k, k + kCol)));
      return std::pair{out, wrote};
    };
    const auto apart = [](const std::vector<double>& p, const std::vector<double>& q, Ticks from = 0, Ticks to = 8 * kPpq) {  // dB, where one of them sounds
      double most = 0.0;
      for (size_t i = 0; i < p.size(); ++i)
        if (const Ticks at = static_cast<Ticks>(i % (8 * 48)) * kCol; at >= from && at < to && std::max(p[i], q[i]) > -50.0) most = std::max(most, std::fabs(p[i] - q[i]));
      return most;
    };
    // From the start, on a whole hop of the analysis (512 frames: no part of a beat), so that every lap is cut into the same windows.
    const auto play = [&] {
      while (x.time % 512 != 0) x.block();
      x.link->play(0);
    };
    const auto state = [&] { return x.link->trackSleep(a).state; };
    const auto asleep = [&] {  // the transport stands still while it renders
      x.link->stop();
      x.beats(1.0);
      REQUIRE_MESSAGE(x.link->requestSleep(a), x.link->trackSleep(a).why);
      for (int k = 0; k < 200 && state() != State::Ready; ++k) {
        REQUIRE(x.link->waitForFreeze(60.0));
        x.beats(0.05), (void)x.link->playhead();
      }
      REQUIRE_MESSAGE(state() == State::Ready, x.link->trackSleep(a).why);
      play();
      for (int k = 0; k < 80 && state() != State::Asleep; ++k) run(0.5);
      REQUIRE_MESSAGE(state() == State::Asleep, x.link->trackSleep(a).why);  // (that the Visualizer listens keeps no track awake)
      run(8.0);
    };
    play();
    run(16.0);  // (the first one begins in silence, the others in the end of the one before)
    const auto live = lap();
    const uint32_t revision = x.revision(a);
    CHECK(*std::max_element(live.first.begin(), live.first.begin() + 8 * 48) > -30.0);
    asleep();
    const auto slept = lap();
    CHECK(state() == State::Asleep);
    MESSAGE("asleep against live: " << apart(live.first, slept.first) << " dB at most; columns " << live.second << ", " << slept.second);
    CHECK(apart(live.first, slept.first) < 0.5);
    CHECK(std::abs(static_cast<int64_t>(slept.second) - static_cast<int64_t>(live.second)) <= 8);
    CHECK(x.revision(a) == revision);  // (nothing was edited: what was printed stays right)
    CHECK(x.svc->prints().view().printed(x.slot(a), 0, 8 * kPpq, revision));
    CHECK(x.svc->prints().view().printed(all.before, 0, 8 * kPpq, x.chain(x.master()).beforeRevision));

    // Painted over at beat 4: everything the note has there, from 60 Hz up to 1.5 kHz.
    BrushMask m(EqBrush{static_cast<double>(kPpq), 5.0, 0.3, -24.0});
    m.moveTo(4.25 * static_cast<double>(kPpq), 300.0);
    const auto stroke = ops::paintStroke(*x.store.current(), x.store.ids(), a, fitBrush(m));
    REQUIRE_MESSAGE(stroke.ok(), (stroke.ok() ? std::string() : stroke.error().message));
    const uint32_t before = x.chain(x.master()).beforeRevision;
    x.dispatch(stroke->command);
    x.landed();
    (void)x.link->playhead();
    CHECK(state() != State::Asleep);
    CHECK(x.revision(a) == revision);  // (its own print stays: the picture lays the stroke over it until it is played)
    REQUIRE(x.source(a).paint != nullptr);
    CHECK(x.chain(x.master()).beforeRevision > before);
    run(16.0);
    CHECK(state() == State::Live);
    const auto painted = lap();
    const auto quieter = [&](const std::vector<double>& p, uint32_t which, int beat) {  // than it was, dB, over the note of a beat
      double was = 0.0, is = 0.0;
      for (int c = beat * 48 + 6; c < beat * 48 + 20; ++c) was += std::pow(10.0, 0.1 * live.first[which * 8 * 48 + static_cast<size_t>(c)]), is += std::pow(10.0, 0.1 * p[which * 8 * 48 + static_cast<size_t>(c)]);
      return dbOf(is) - dbOf(was);
    };
    MESSAGE("the stroke: " << quieter(painted.first, 0, 4) << " dB in its print, " << quieter(painted.first, 1, 4) << " dB in the sum; beat 2 " << quieter(painted.first, 0, 2) << " dB");
    CHECK(quieter(painted.first, 0, 4) < -3.0);
    CHECK(quieter(painted.first, 1, 4) < -0.1);  // (the tone beside it goes on)
    CHECK(std::fabs(quieter(painted.first, 0, 2)) < 0.2);
    CHECK(x.svc->prints().view().printed(x.slot(a), 0, 8 * kPpq, x.revision(a)));
    asleep();
    const auto again = lap();
    CHECK(state() == State::Asleep);
    MESSAGE("asleep with the stroke against live with it: " << apart(painted.first, again.first) << " dB at most");
    CHECK(apart(painted.first, again.first) < 0.5);
    x.link->stop();
    (void)b;
  }
  fs::remove_all(dir, ec);
}

TEST_CASE("VS.12 live: a group behind a limiter with lookahead and a reverb, those bypassed, the group muted: After is what is heard, where it is heard") {
  Sums x;
  x.jit = true;
  const TrackId a = x.Rig::tone(0, "Hits"), b = x.Rig::tone(4, "Held"), other = x.Rig::tone(6, "Other");
  const TrackId g = x.group({a, b});
  // A hit of 0.15 s on every beat, loud enough for the limiter; a quiet held tone; another one beside the group.
  x.signal = [](uint32_t c, int64_t n) {
    if (c == 0) return n % 24000 < 7200 ? 3.0 * sine(kHz[0], n) * std::min({1.0, static_cast<double>(n % 24000) / 48.0, static_cast<double>(7200 - n % 24000) / 480.0}) : 0.0;
    return c == 4 ? 0.2 * sine(kHz[4], n) : c == 6 ? 0.5 * sine(kHz[6], n) : 0.0;
  };
  const DeviceId limiter = test_blocks::addModule(x.store, g, "limiter"), reverb = test_blocks::addModule(x.store, g, "reverb");
  const auto set = [&](DeviceId group, const char* name, double value) {
    x.apply(ops::setDeviceParamValue(*x.store.current(), playback_fixture::unitsLibrary(), test_blocks::member(*x.store.current(), group, name), std::string(kValueParam), value));
  };
  set(limiter, "Gain", 12.0);
  set(limiter, "Lookahead", 0.006);
  x.look();
  const VisualizerChain ch = x.chain(g), all = x.chain(x.master());
  x.beats(1.0);
  // Plays 8 beats and returns the mean power that came out of the device in [2, 7), as a print has it.
  const auto play = [&] {
    while (x.time % 24000 != 0) x.block();  // (the hits are on the beats)
    double sum = 0.0;
    int64_t n = 0;
    const int64_t late = std::lround(x.link->sourceLatency(x.slot(x.master())));
    x.link->play(0);
    const int64_t from = x.time + 48000 + late, to = x.time + 7 * 24000 + late;
    for (int k = 0; k < 9 * 375; ++k) {
      const int64_t t = x.time;
      x.block();
      for (uint32_t f = 0; f < kBlock; ++f)
        if (t + f >= from && t + f < to) sum += static_cast<double>(x.l[f]) * x.l[f] + static_cast<double>(x.r[f]) * x.r[f], ++n;
      if (k % 16 == 15) (void)x.svc->work();
    }
    x.link->stop();
    x.beats(1.0);
    x.rest();
    return sum / static_cast<double>(n) / (kAmp * kAmp);
  };
  // The column of a beat in which half of the hit's power is reached.
  const auto begins = [&](uint32_t source, int beat) {
    const double half = 0.5 * x.tone(source, kHz[0], beat * kPpq + kPpq / 8, beat * kPpq + kPpq / 4);
    int k = -6;
    while (k < 12 && x.tone(source, kHz[0], beat * kPpq + k * kCol, beat * kPpq + (k + 1) * kCol) < half) ++k;
    return k;
  };
  const Ticks from = 2 * kPpq, to = 7 * kPpq;
  {
    const double out = play();
    MESSAGE("the group is " << x.link->sourceLatency(x.slot(g)) << " frames late; out " << out << ", printed " << x.power(all.after, from, to));
    CHECK(x.link->sourceLatency(x.slot(g)) > 288.0);
    CHECK(x.power(all.after, from, to) == doctest::Approx(out).epsilon(0.03));
    CHECK(x.power(all.before, from, to) == doctest::Approx(out).epsilon(0.03));  // (nothing is on the master)
    for (int beat = 2; beat < 7; ++beat) {
      CAPTURE(beat);
      CHECK(std::abs(begins(ch.before, beat)) <= 1);
      CHECK(std::abs(begins(ch.after, beat) - begins(ch.before, beat)) <= 1);
      const Ticks at = beat * kPpq, tail = at + 5 * kPpq / 8, end = at + 7 * kPpq / 8;
      const double in = x.tone(ch.before, kHz[0], at + kPpq / 8, at + kPpq / 4), hit = x.tone(ch.after, kHz[0], at + kPpq / 8, at + kPpq / 4);
      const double rest = x.tone(ch.after, kHz[0], tail, end), added = x.tone(ch.added, kHz[0], tail, end);
      if (beat == 4)
        MESSAGE("a hit: " << dbOf(in) << " dB in, " << dbOf(hit) << " dB out, gain " << x.gainDb(ch.gain, kHz[0], at + kPpq / 8, at + kPpq / 4) << " dB, added " << dbOf(x.tone(ch.added, kHz[0], at + kPpq / 8, at + kPpq / 4))
                          << "; its tail " << dbOf(rest) << " dB, added " << dbOf(added) << ", in " << dbOf(x.tone(ch.before, kHz[0], tail, end)));
      CHECK(hit < 4.0 * in);  // (12 dB up would be 16)
      CHECK(x.tone(ch.before, kHz[0], tail, end) < 1e-6);
      CHECK(rest > 1e-5);
      CHECK(added == doctest::Approx(rest).epsilon(0.3));
    }
  }
  for (const DeviceId d : {limiter, reverb}) x.dispatch(SetDeviceActive{d, false});
  x.built();
  {
    const double out = play();
    MESSAGE("bypassed: the group is " << x.link->sourceLatency(x.slot(g)) << " frames late; out " << out << ", printed " << x.power(all.after, from, to));
    CHECK(x.power(all.after, from, to) == doctest::Approx(out).epsilon(0.03));
    for (const uint32_t t : {0u, 4u}) {
      CAPTURE(t);
      CHECK(x.tone(ch.after, kHz[t], from, to) == doctest::Approx(x.tone(ch.before, kHz[t], from, to)).epsilon(0.01));
      CHECK(x.gainDb(ch.gain, kHz[t], from, to) == doctest::Approx(0.0).epsilon(0.05).scale(1.0));
    }
    CHECK(x.power(ch.added, from, to) < 1e-6);
    CHECK(x.svc->prints().view().printed(ch.after, from, to, x.chain(g).afterRevision));
  }
  x.dispatch(SetTrackMute{g, true});
  x.built();
  {
    const double in = x.power(ch.before, from, to), out = play();
    CHECK(x.power(all.after, from, to) == doctest::Approx(out).epsilon(0.03));
    CHECK(x.power(ch.before, from, to) == doctest::Approx(in).epsilon(0.01));
    CHECK(x.power(ch.after, from, to) < 1e-6);
    CHECK(x.power(ch.added, from, to) < 1e-6);
    CHECK(x.gainDb(ch.gain, kHz[4], from, to) < -50.0);
    CHECK(x.tone(all.before, kHz[0], from, to) < 1e-6);
    CHECK(x.tone(all.before, kHz[6], from, to) == doctest::Approx(0.25).epsilon(0.05));
  }
  (void)other;
}

TEST_CASE("VS.12 perf: what a sum and a whole chain cost the worker, 16 sources" * doctest::test_suite("perf")) {
  Sums x;
  std::vector<TrackId> tracks;
  for (uint16_t k = 0; k < 16; ++k) tracks.push_back(x.Rig::tone(k % kInputs, "T" + std::to_string(k)));
  const TrackId g = x.group({tracks.begin(), tracks.begin() + 8});
  (void)x.group({tracks.begin() + 8, tracks.end()});
  x.look();
  x.link->play(0);
  auto cost = [&](const char* what) {
    x.beats(1.0);
    double least = 1e30;
    constexpr uint32_t kTurns = 200;  // of 1/62.5 s
    for (int stretch = 0; stretch < 8; ++stretch) {  // the quietest: what follows takes two of these from each other
      double us = 0.0;
      for (uint32_t k = 0; k < kTurns; ++k) {
        for (int b = 0; b < 12; ++b) x.block();
        const double t0 = test::threadCpuUs();
        (void)x.svc->work();
        us += test::threadCpuUs() - t0;
      }
      least = std::min(least, us);
    }
    const double percent = least / (kTurns * 12.0 * kBlock / kSr * 1e6) * 100.0;
    std::printf("visualizer worker, 16 tracks and two groups, %s: %.3f %% of a core\n", what, percent);
    return percent;
  };
  const double one = cost("both switches off (the master's sum)");
  x.svc->shows(g, false), (void)x.chain(g, false);
  const double two = cost("both off, a group shown (and its sum)");
  x.svc->shows(x.master(), true), (void)x.chain(x.master());
  const double three = cost("After, the whole song shown (the master's chain)");
  CHECK(two - one < 0.6);
  CHECK(three - one < 1.6);
  x.svc->shows(g, true), (void)x.chain(g);
  const double most = cost("After, a group shown (its chain too): everything");
  CHECK(most < one + 3.0);
  x.svc->shows(x.master(), false);
  CHECK(cost("both off again") < one + 0.4);
  x.svc->look(false);
  CHECK(cost("the window closed") < 0.02);
}
