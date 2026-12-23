// VS.4 / VS.4b: the Visualizer's service and the EQs that are painted on (pq/document/paint_eq.h): an edit of one whose doing is
// known exactly outdates nothing, every column says which EQs it was heard through (VisualizerSource::paint), and what the
// window makes of an older one with that (eq_shape.h) is what the engine plays now. While an edit lands what is heard fills
// only what is not printed. The master's EQ is in no print, and an edit of it touches none. A group of three inputs with one
// steady tone each carries the EQ, so the level of every tone in every printed column is known.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "pq/document/edit_devices.h"
#include "pq/document/paint_eq.h"
#include "visualizer_rig.h"

using namespace pq;
using namespace pq::doc;
using namespace visualizer_rig;
using views::visualizer::EqShape;

namespace {

constexpr Ticks kCol = dsp::PrintStore::kColumnTicks;
constexpr uint32_t kTones[] = {0, 2, 4};  // 200, 520, 1370 Hz

double dbOf(double p) { return 10.0 * std::log10(std::max(p, 1e-9)); }

struct Paint : Rig {
  TrackId a, b, c, g;
  Paint() {
    a = tone(kTones[0], "A"), b = tone(kTones[1], "B"), c = tone(kTones[2], "C");
    g = group({a, b, c});
  }
  // Returns the band.
  DeviceId paint(const PaintTarget& t, const ops::PaintBandEdit& e) {
    const auto r = ops::paintBands(*store.current(), store.ids(), t, std::span(&e, 1), "EQ");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    dispatch(r->command);
    return r->devices.size() > 1 ? r->devices[1] : DeviceId{};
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
      const uint32_t r = printedAt(g, k);
      if (r == 0) continue;
      if (r == app::VisualizerService::kLooseRevision) {
        ++loose;
        continue;
      }
      if (n.empty() || n.back().first != r) n.push_back({r, 0});
      ++n.back().second;
      const auto eq = eqAt(g, r);
      for (const uint32_t ch : kTones) {
        const double is = dbOf(at(g, ch, k, k + kCol)), should = eq == nullptr ? 0.0 : dbOf(gain(*eq, ch));
        const double off = std::fabs(is - should);
        if (off > out) {
          out = off;
          CAPTURE(static_cast<double>(k) / kPpq);
          INFO("revision " << r << ", channel " << ch << ": " << is << " dB, should be " << should);
          CHECK(off < 1.0);
        }
      }
    }
    return out;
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
  x.dispatch(SetTrackVolume{x.a, -6.0f});  // both at once
  CHECK(outdated() == "a g");
  x.dispatch(SetTrackVolume{x.b, -6.0f});
  CHECK(outdated() == "b g");
  x.dispatch(RenameTrack{x.a, "Another"});
  CHECK(outdated() == "");
  // Any other device outdates. After an EQ: what that does goes through it too, and its edits are the track's again.
  const DeviceId own = test_blocks::appendAfter(x.store, x.b, "atom:latency");
  CHECK(own.valid());
  CHECK(outdated() == "b g");
  const DeviceId after = test_blocks::appendAfter(x.store, x.a, "atom:latency");
  CHECK(after.valid());
  CHECK(outdated() == "a g");
  x.move({x.a, eq}, low, 250.0);
  CHECK(outdated() == "a g");
  // Undone up to where there was no paint EQ.
  REQUIRE(x.store.undo());
  REQUIRE(x.store.undo());
  CHECK(outdated() == "a g");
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
  x.dispatch(SetTrackVolume{x.g, -6.0f});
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

TEST_CASE("VS.4 service: Print Song renders nothing again for a line, and says through which EQ it rendered") {
  Paint x;
  const TrackId m = x.notes({{0, 4 * kPpq}}, 0, kBar);
  x.start();
  auto printSong = [&] {
    x.svc->printSong(true);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (x.svc->printSongStatus().running()) {
      REQUIRE(std::chrono::steady_clock::now() < end);
      if (!x.svc->work()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(x.svc->printSongStatus().error.empty());
  };
  using State = views::PrintSongStatus::State;
  printSong();
  CHECK(x.svc->printSongStatus().state == State::Complete);
  const uint32_t r0 = x.printedAt(m, kPpq);
  REQUIRE(r0 != 0);
  CHECK(x.eqAt(m, r0) == nullptr);
  const double plain = x.all(m, kPpq, 3 * kPpq);
  // The window is closed; a line, and the whole song is still known.
  const double hz = 261.6256;
  (void)x.line(m, hz, 0.5, -12.0);
  printSong();
  CHECK(x.svc->printSongStatus().state == State::Complete);
  CHECK(x.printedAt(m, kPpq) == r0);
  // Edited: rendered anew, through the EQ, and it says so.
  x.dispatch(SetTrackVolume{m, -1.0f});
  printSong();
  CHECK(x.svc->printSongStatus().state == State::Complete);
  const uint32_t r1 = x.printedAt(m, kPpq);
  CHECK(r1 > r0);
  const auto eq = x.eqAt(m, r1);
  REQUIRE(eq != nullptr);
  CHECK(*eq == paintEq(*x.store.current(), m).value());
  CHECK(x.all(m, kPpq, 3 * kPpq) < 0.7 * plain);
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
