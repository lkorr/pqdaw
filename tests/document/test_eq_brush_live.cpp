// VS.49 (pq/document/edit_eq_brush.h "HEARD WHILE IT IS PAINTED"): a stroke that is laid again and again while it grows.
//   points alone    whatever is painted, over nothing, over others, over a dab that stands on its knobs, on a track without an EQ, dynamic: every step is a change
//                   of automation and nothing else, so nothing is compiled; what is made for it is made in few steps, and not heard
//   at the end      one undo step, and the document is what the stroke alone would have made of the one before (the ids are others); broken off: that one itself
//   it stays        what is painted already sounds as it did, to the last bit, while the stroke goes on somewhere else; what is heard is near to what is painted
//   few             a pass is one band, however far it goes; passes in one place become one bell when there is no other band: the shorter one moves, and two that
//                   only follow each other closely are not put together
//   no band yet     what is painted before the bands are there comes with them, also when the hand has turned by then
//   bands           an EQ does not get a band more with each stroke; those that were there, at rest and on their knobs, are after it what they were
//   let go          (store.h leaveGesture) while the last step is worked out the gesture is over for everybody else: an edit finds it finished, undo drops it, a new
//                   document too; when its last step does not come nothing of it stays; a step made away from the store is taken where it was made for, and nowhere
//                   else, and so is an edit beside the steps
//   how long        a step, with 128 bands too
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/eq_brush_live.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr double kBeat = static_cast<double>(kPpq), kAll = std::numeric_limits<double>::infinity();
using Way = std::vector<std::pair<double, double>>;  // beats, Hz

struct Stage {
  DocumentStore store;
  TrackId track;
  bool dynamic = false;
  Stage() {
    const auto first = ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A");
    REQUIRE(first.ok());
    REQUIRE(store.dispatch(first->command).ok());
    track = first->tracks.at(0);
  }
  const Project& doc() const { return *store.current(); }
  std::optional<PaintEq> eq() const { return paintEq(doc(), track); }
  std::vector<double> thresholds(size_t n) const { return dynamic ? std::vector<double>(n, -30.0) : std::vector<double>{}; }
  static BrushMask mask(const EqBrush& b, const Way& way) {
    BrushMask m(b);
    for (const auto& [beat, hz] : way) m.moveTo(beat * kBeat, hz);
    return m;
  }
  // As it goes without steps.
  ops::EditResult whole(const Project& p, IdSource& ids, const BrushMask& m) const {
    StrokeFitJob job(p, paintEq(p, track), m, dynamic);
    REQUIRE(job.room());
    REQUIRE(job.step(kAll));
    const BrushFit f = job.take();
    return ops::paintStroke(p, ids, track, f, thresholds(f.tracks.size()), job.under());
  }
  void paint(const EqBrush& b, const Way& way) {
    const auto r = whole(doc(), store.ids(), mask(b, way));
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    REQUIRE(store.dispatch(r->command).ok());
  }

  // ---- a stroke that is heard ----
  ops::StrokeReady made;
  uint32_t reserve = 8;  // as the brush has them: EqBrushTool::kReserve, kTightFor
  int patience = 15;
  int readied = 0, laid = 0, tight = 0, tightRun = 0;
  double longest = 0.0, found = 0.0;  // ms: a step; its bells alone
  void ready(const ops::StrokeNeed& need, const ops::StrokeLike& like) {
    const Snapshot base = store.stepBase();
    const std::optional<PaintEq> was = paintEq(*base, track);
    const auto r = ops::readyStroke(*base, store.ids(), track, need, like);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    REQUIRE(store.dispatch(r->command).ok());
    ++readied;
    made.bands.insert(made.bands.end(), r->devices.begin() + 1, r->devices.end());
    made.lanes.insert(made.lanes.end(), need.lanes.begin(), need.lanes.end());
    // Nothing is heard of it.
    const std::optional<PaintEq> is = paintEq(*store.stepBase(), track);
    REQUIRE(is);
    for (double beat = 0.0; beat < 40.0; beat += 1.0)
      for (double hz = 30.0; hz < 16000.0; hz *= 1.7) CHECK(level(is, beat, hz) == doctest::Approx(level(was, beat, hz)).epsilon(1e-6).scale(1.0));
  }
  static double level(const std::optional<PaintEq>& eq, double beat, double hz) {
    double db = 0.0;
    if (eq)
      for (const PaintBand& b : eq->bands) db += bellDb(b.frequency.at(beat * kBeat), b.q.at(beat * kBeat), b.gain.at(beat * kBeat), hz);
    return db;
  }
  std::optional<LiveBells> bells;
  ChangeSet touched;
  void press(const EqBrush& b, double beat, double hz) {
    REQUIRE(store.beginGesture("EQ Brush").ok());
    made = {}, readied = laid = tight = tightRun = 0;
    bells.emplace(b), touched = {};
    const double at = beat * kBeat;
    const ops::StrokeNeed need = ops::strokeNeeds(eq(), static_cast<Ticks>(std::max(0.0, at - b.radiusTicks)), static_cast<Ticks>(at + b.radiusTicks), 32 * kPpq, dynamic, reserve);
    if (need.any()) ready(need, {hz, b.q(), dynamic ? std::optional(-30.0) : std::nullopt});
    bells->add(liveBands(eq(), static_cast<Ticks>(at), dynamic));
  }
  void move(BrushMask& m, double beat, double hz) {
    bells->moves(m, beat * kBeat);
    m.moveTo(beat * kBeat, hz);
    bells->painted(m.takeChanged());
  }
  // The stroke as far as it goes.
  void lay(const BrushMask& m) {
    if (tightRun > patience && readied < 2) {
      ready({reserve, {}}, {1000.0, m.brush().q(), dynamic ? std::optional(-30.0) : std::nullopt}), tightRun = 0;
      bells->add(liveBands(eq(), static_cast<Ticks>(std::max(0.0, m.from())), dynamic));
    }
    const Snapshot now = store.current();
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<LiveBells::Track> tracks = bells->next(m);
    if (bells->tight()) ++tight, ++tightRun;
    else tightRun = 0;
    if (tracks.empty()) return;
    const auto t1 = std::chrono::steady_clock::now();
    IdSource ids = store.ids();
    const auto r = ops::layBells(*now, ids, track, tracks, dynamic ? std::optional(-30.0) : std::nullopt);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    if (r->empty()) return bells->laid();
    auto a = applyAway(now, r->command, store.ids(), ids);
    REQUIRE(a.ok());
    const auto t2 = std::chrono::steady_clock::now();
    const auto ms = [](auto from, auto to) { return std::chrono::duration<double, std::milli>(to - from).count(); };
    longest = std::max(longest, ms(t0, t2)), found = std::max(found, ms(t0, t1));
    a->before = store.stepBase(), a->changes.merge(touched), a->changes.normalize();
    touched = a->changes;
    REQUIRE(store.takesStep(*a));
    REQUIRE(store.dispatchReplacing(std::move(*a)).ok());
    if (store.current() != now) CHECK_MESSAGE(store.lastChanges().automationOnly(), int{store.lastChanges().flags});
    bells->laid();
    ++laid;
  }
  void release(const BrushMask& m, double tick) {
    const Snapshot base = store.stepBase();
    const std::optional<PaintEq> now = eq();
    StrokeFitJob job(*base, paintEq(*base, track), m, dynamic);
    REQUIRE(job.room());
    REQUIRE(job.step(kAll));
    const BrushFit f = job.take();
    const auto r = ops::finishStroke(*base, store.ids(), track, f, thresholds(f.tracks.size()), job.under(), made, now ? &*now : nullptr, tick);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    REQUIRE(store.dispatchReplacing(r->command).ok());
    REQUIRE(store.commitGesture().ok());
  }
  // All of it: `way` in steps, against the same stroke laid once.
  void check(const EqBrush& b, const Way& way, double tick) {
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const BrushMask all = mask(b, way);
    press(b, way.front().first, way.front().second);
    BrushMask m(b);
    for (const auto& [beat, hz] : way) {
      move(m, beat, hz);
      lay(m);
    }
    release(all, tick);
    CHECK(store.history().cursor() == cursor + 1);
    IdSource ids = store.ids();
    const auto once = whole(*before, ids, all);
    REQUIRE(once.ok());
    ChangeSet changes;
    const auto then = apply(before, once->command, changes);
    REQUIRE(then.ok());
    const std::optional<PaintEq> is = eq(), should = paintEq(**then, track);
    REQUIRE(is.has_value() == should.has_value());
    if (is) {
      CHECK(is->bands.size() <= should->bands.size() + 1);  // (what sounds goes on in the band it is in, though another would have had room: twenty strokes, below)
      size_t lanes = 0, lanesOnce = 0, points = 0, pointsOnce = 0;
      const auto count = [](const PaintEq& e, size_t& l, size_t& n) {
        for (const PaintBand& x : e.bands)
          for (const PaintParam* p : {&x.frequency, &x.q, &x.gain, &x.threshold})
            if (p->lane) ++l, n += p->lane->points.size();
      };
      count(*is, lanes, points), count(*should, lanesOnce, pointsOnce);
      CHECK(lanes <= lanesOnce + 3 * (is->bands.size() - std::min(is->bands.size(), should->bands.size())));
      CHECK(points <= pointsOnce);  // (at its ends a lane made at once also has the knob's value, which nothing is heard of)
      double off = 0.0;
      for (double beat = 0.0; beat < 40.0; beat += 0.05)
        for (double hz = 30.0; hz < 16000.0; hz *= 1.2) off = std::max(off, std::fabs(level(is, beat, hz) - level(should, beat, hz)));
      CHECK(off < 0.01);
    }
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(store.current() == before);
    REQUIRE(store.redo());
    CHECK(store.current() == after);
  }
};

Way line(double from, double to, double hz0, double hz1, int steps) {
  Way out;
  for (int i = 0; i <= steps; ++i) out.emplace_back(from + (to - from) * i / steps, hz0 * std::pow(hz1 / hz0, static_cast<double>(i) / steps));
  return out;
}

}  // namespace

TEST_CASE("VS.49 live: a stroke laid again and again while it grows changes points alone, is one undo step, and ends as if it had been laid once") {
  for (const bool dynamic : {false, true}) {
    CAPTURE(dynamic);
    Stage s;
    s.dynamic = dynamic;
    const EqBrush brush{kBeat, 0.5, 0.5, -12.0};
    s.check(brush, line(8.0, 16.0, 400.0, 3000.0, 20), 9.0 * kBeat);  // on a track without an EQ
    CHECK(s.readied == 1);
    s.check(brush, line(24.0, 28.0, 2000.0, 2000.0, 8), 25.0 * kBeat);  // beside it
    s.check(EqBrush{kBeat, 0.5, 0.5, 6.0}, line(10.0, 26.0, 1000.0, 1000.0, 12), 11.0 * kBeat);  // over both
    s.check(EqBrush{0.5 * kBeat, 0.3, 0.3, 24.0}, {{12.0, 700.0}, {14.0, 700.0}, {12.0, 700.0}, {14.0, 700.0}, {12.0, 700.0}, {14.0, 700.0}, {12.0, 700.0}, {14.0, 700.0}}, 13.0 * kBeat);  // more bands than were made at the press
  }
}

TEST_CASE("VS.49 live: over a dab that stands on its knobs its lanes are made once, and a stroke broken off leaves the document as it was") {
  Stage s;
  s.paint(EqBrush{kBeat, 0.5, 0.5, -12.0}, {{10.0, 1000.0}});
  REQUIRE(s.eq()->bands.size() == 1);
  REQUIRE_FALSE(s.eq()->bands[0].frequency.lane);
  s.check(EqBrush{kBeat, 0.5, 0.5, -6.0}, line(8.0, 14.0, 900.0, 1100.0, 12), 10.0 * kBeat);
  CHECK(s.readied == 1);

  const Snapshot before = s.store.current();
  const size_t cursor = s.store.history().cursor();
  const EqBrush b{kBeat, 0.5, 0.5, 9.0};
  s.press(b, 9.0, 500.0);
  BrushMask m(b);
  for (const auto& [beat, hz] : line(9.0, 20.0, 500.0, 5000.0, 10)) s.move(m, beat, hz), s.lay(m);
  REQUIRE(s.store.cancelGesture().ok());
  CHECK(s.store.current() == before);
  CHECK(s.store.history().cursor() == cursor);
}

namespace {
struct Painted {
  std::vector<double> ticks, hz;
  Painted(double from, double to) {
    for (double t = from; t < to; t += 0.11) ticks.push_back(t * kBeat);
    for (double f = 50.0; f < 15000.0; f *= 1.12) hz.push_back(f);
  }
  std::vector<double> of(const BrushMask& m) const {
    std::vector<double> v;
    for (const double t : ticks)
      for (const double f : hz) v.push_back(m.db(t, f));
    return v;
  }
  std::vector<double> of(const std::optional<PaintEq>& eq) const {
    std::vector<double> v;
    for (const double t : ticks)
      for (const double f : hz) v.push_back(Stage::level(eq, t / kBeat, f));
    return v;
  }
};
// `way` a step at a time. `stays`: where a moment got no paint, the most that what is heard there changed; `beside`: where one did, but not at this
// frequency (`often`: three steps in four at most); `off`: at the end, what is heard against what is painted, root mean square over it.
struct Went {
  double stays = 0.0, beside = 0.0, often = 0.0, off = 0.0, worst = 0.0;
  size_t bands = 0;  // that had something to do
};
Went walk(Stage& s, const EqBrush& b, const Way& way) {
  double lo = way.front().first, hi = lo;
  for (const auto& [beat, hz] : way) lo = std::min(lo, beat), hi = std::max(hi, beat);
  const Painted grid(std::max(0.0, lo - 2.0), hi + 2.0);
  s.press(b, way.front().first, way.front().second);
  BrushMask m(b);
  Went out;
  std::vector<double> was = grid.of(s.eq()), paint(was.size(), 0.0), all;
  for (const auto& [beat, hz] : way) {
    s.move(m, beat, hz);
    s.lay(m);
    const std::vector<double> is = grid.of(s.eq()), now = grid.of(m);
    double beside = 0.0;
    for (size_t t = 0; t < grid.ticks.size(); ++t) {
      bool more = false;
      for (size_t f = 0; f < grid.hz.size(); ++f) more = more || std::fabs(now[t * grid.hz.size() + f] - paint[t * grid.hz.size() + f]) > 1e-4;
      for (size_t f = 0; f < grid.hz.size(); ++f) {
        const size_t i = t * grid.hz.size() + f;
        const double moved = std::fabs(is[i] - was[i]);
        if (!more) out.stays = std::max(out.stays, moved);
        else if (std::fabs(now[i] - paint[i]) < 0.05) beside = std::max(beside, moved);
      }
    }
    all.push_back(beside);
    was = is, paint = now;
  }
  std::sort(all.begin(), all.end());
  out.beside = all.back(), out.often = all[all.size() * 3 / 4];
  double sum = 0.0, n = 0.0;
  for (size_t i = 0; i < was.size(); ++i) {
    out.worst = std::max(out.worst, std::fabs(was[i] - paint[i]));
    if (std::fabs(paint[i]) > 0.5) sum += (was[i] - paint[i]) * (was[i] - paint[i]), n += 1.0;
  }
  out.off = std::sqrt(sum / std::max(1.0, n));
  const PaintEq eq = *s.eq();
  out.bands = static_cast<size_t>(std::count_if(eq.bands.begin(), eq.bands.end(), [](const PaintBand& x) {
    return x.gain.lane && std::any_of(x.gain.lane->points.begin(), x.gain.lane->points.end(), [](const Breakpoint& p) { return p.value != 0.5f; });
  }));
  return out;
}
}  // namespace

TEST_CASE("VS.49 live: what is painted already sounds as it did while the stroke goes on somewhere else, and what is heard is near to what is painted") {
  const EqBrush b{0.7 * kBeat, 0.4, 0.5, -12.0};
  SUBCASE("a line is one band however far it goes, and close to it") {
    Stage s;
    const Went w = walk(s, b, line(8.0, 32.0, 400.0, 3000.0, 120));
    MESSAGE("changed where nothing was painted: " << w.stays << " dB, beside the paint " << w.beside << " (three in four " << w.often << "); off " << w.off << ", at the worst " << w.worst << " dB; the longest step " << s.longest << " ms, its bells " << s.found);
    CHECK(s.readied == 1);
    CHECK(w.bands == 1);
    CHECK(w.stays < 0.1);  // (each lane may leave a point out that says 0.02 dB, and they are thinned anew with each step)
    CHECK(w.beside < 0.5);
    CHECK(w.off < 0.5);
  }
  SUBCASE("to and fro over one place: no band is made for it") {
    Stage s;
    Way way;
    for (int i = 0; i < 200; ++i) way.emplace_back(12.0 + 2.0 * std::sin(0.31 * i), 800.0 * std::exp2(0.1 * std::sin(0.47 * i)));
    const Went w = walk(s, EqBrush{0.7 * kBeat, 0.4, 0.5, -3.0}, way);
    MESSAGE(w.bands << " bands, " << s.readied << " times something was made, " << s.tight << " steps without room; changed where nothing was painted: " << w.stays << " dB, beside the paint " << w.beside << " (three in four " << w.often << "); off "
                    << w.off << ", at the worst " << w.worst << " dB; the longest step " << s.longest << " ms, its bells " << s.found);
    CHECK(s.readied == 1);
    CHECK(w.bands <= 8);
    CHECK(w.stays <= LiveBells::kFine);  // (two passes that lie on top of each other became one)
    CHECK(w.off < 2.0);
  }
}

namespace {
// The band that does the most at that moment.
DeviceId loudest(const std::optional<PaintEq>& eq, double beat) {
  DeviceId out;
  double most = 0.0;
  if (eq)
    for (const PaintBand& b : eq->bands)
      if (const double db = std::fabs(b.gain.at(beat * kBeat)); db > most) most = db, out = b.id;
  return out;
}
// Two bands, and no more of them.
struct TwoBands : Stage {
  BrushMask m;
  explicit TwoBands(const EqBrush& b, double beat, double hz) : m(b) {
    reserve = 2, patience = 1000;
    press(b, beat, hz);
    to(beat, hz);
    REQUIRE(eq()->bands.size() == 2);
  }
  void to(double beat, double hz) { move(m, beat, hz), lay(m); }
  void go(double from, double until, double hz, int n) {
    for (int i = 1; i <= n; ++i) to(from + (until - from) * i / n, hz);
  }
};
}  // namespace

TEST_CASE("VS.49 live: to make room the shorter of two passes moves: the longer one, which may be what is heard, goes on in its band as it was") {
  TwoBands s(EqBrush{0.5 * kBeat, 0.3, 0.5, -3.0}, 4.0, 1000.0);
  s.go(4.0, 20.0, 1000.0, 32);
  const DeviceId band = loudest(s.eq(), 8.0);
  REQUIRE(band.valid());
  s.go(20.0, 16.0, 1000.0, 8);  // back over the end of it, in the other band
  CHECK(loudest(s.eq(), 8.0) == band);
  const std::optional<PaintEq> was = s.eq();
  s.go(16.0, 19.0, 4000.0, 6);  // … and there is none for this
  const std::optional<PaintEq> is = s.eq();
  CHECK(is->bands.size() == 2);
  CHECK(loudest(is, 8.0) == band);
  CHECK(Stage::level(is, 18.0, 1000.0) == doctest::Approx(-6.0).epsilon(0.1));  // (the two of them)
  CHECK(Stage::level(is, 18.0, 4000.0) == doctest::Approx(-3.0).epsilon(0.1));
  double off = 0.0;
  for (double beat = 3.0; beat < 15.0; beat += 0.1)
    for (double hz = 100.0; hz < 10000.0; hz *= 1.2) off = std::max(off, std::fabs(Stage::level(is, beat, hz) - Stage::level(was, beat, hz)));
  CHECK(off < 0.1);  // (each lane may leave a point out that says 0.02 dB, and they are thinned anew)
  REQUIRE(s.store.cancelGesture().ok());
}

TEST_CASE("VS.49 live: two passes that follow each other closely are not put into one band to make room: the way from one to the other would be heard") {
  TwoBands s(EqBrush{0.5 * kBeat, 0.3, 0.5, -6.0}, 4.0, 500.0);
  s.go(4.0, 6.0, 500.0, 4);
  const DeviceId first = loudest(s.eq(), 5.0);
  s.m.lift();
  s.to(7.11, 4000.0);  // (its paint begins a tenth of a beat after that of the other ends)
  s.go(7.11, 9.5, 4000.0, 5);
  const DeviceId second = loudest(s.eq(), 8.5);
  REQUIRE(first.valid());
  REQUIRE(second.valid());
  REQUIRE(first != second);
  s.m.lift();
  s.to(6.86, 1500.0);  // over the end of one and the beginning of the other
  CHECK(loudest(s.eq(), 5.0) == first);
  CHECK(loudest(s.eq(), 8.5) == second);
  REQUIRE(s.store.cancelGesture().ok());
}

TEST_CASE("VS.49 live: what is painted before the bands are there is not lost, also when the hand has turned by then") {
  const EqBrush b{0.5 * kBeat, 0.3, 0.5, -6.0};
  LiveBells bells(b);
  BrushMask m(b);
  for (const double beat : {4.0, 5.0, 6.0, 5.0, 4.0}) {
    bells.moves(m, beat * kBeat);
    m.moveTo(beat * kBeat, 1000.0);
    bells.painted(m.takeChanged());
  }
  CHECK(bells.next(m).empty());
  CHECK_FALSE(bells.tight());
  bells.laid();
  const LiveBells::Band one{DeviceId{7}};
  bells.add(std::span(&one, 1));
  const std::vector<LiveBells::Track> tracks = bells.next(m);
  REQUIRE(tracks.size() == 1);
  REQUIRE_FALSE(tracks[0].gain.empty());
  float least = 1.0f;
  for (const Breakpoint& x : tracks[0].gain) least = std::min(least, x.value);
  CHECK(48.0 * (static_cast<double>(least) - 0.5) == doctest::Approx(-12.0).epsilon(0.05));  // (there and back)
}

TEST_CASE("VS.49 live: bands of the brush's that were there, at rest and on their knobs, are after a stroke what they were") {
  Stage s;
  std::vector<ops::PaintBandEdit> two(2);
  for (size_t i = 0; i < two.size(); ++i) two[i].strokes = true, two[i].hz = i == 0 ? 300.0 : 5000.0, two[i].q = 1.0, two[i].gainDb = 0.0;
  const auto r = ops::paintBands(s.doc(), s.store.ids(), s.track, two, "EQ");
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  REQUIRE(s.store.dispatch(r->command).ok());
  REQUIRE(r->devices.size() == 3);
  const DeviceId there[] = {r->devices[1], r->devices[2]};
  const EqBrush b{kBeat, 0.5, 0.5, -12.0};
  s.press(b, 8.0, 1000.0);
  CHECK(s.made.lanes.size() == 2);
  BrushMask m(b);
  for (const auto& [beat, hz] : line(8.0, 12.0, 1000.0, 1000.0, 6)) s.move(m, beat, hz), s.lay(m);
  s.release(m, 9.0 * kBeat);
  const std::optional<PaintEq> eq = s.eq();
  REQUIRE(eq);
  size_t found = 0, idle = 0;
  for (const PaintBand& x : eq->bands) {
    const bool plays = x.gain.lane && std::any_of(x.gain.lane->points.begin(), x.gain.lane->points.end(), [](const Breakpoint& p) { return p.value != 0.5f; });
    if (x.id != there[0] && x.id != there[1]) {
      CHECK(plays);  // (what was made for it in vain is gone)
      continue;
    }
    ++found;
    if (plays) continue;
    ++idle;
    CHECK(x.still());
  }
  CHECK(found == 2);
  CHECK(idle >= 1);
}

TEST_CASE("VS.49 live: twenty strokes one after the other, each heard while it is painted, need as many bands as laid at once, or one more") {
  for (const bool dynamic : {false, true}) {
    CAPTURE(dynamic);
    Stage s, once;
    s.dynamic = once.dynamic = dynamic;
    std::mt19937 rng(3);
    const auto any = [&](double a, double b) { return a + (b - a) * static_cast<double>(rng()) / 4294967296.0; };
    size_t most = 0;
    for (int i = 0; i < 20; ++i) {
      const EqBrush b{0.5 * kBeat, 0.4, 0.5, i % 3 == 0 ? 6.0 : -9.0};
      const double from = 2.0 + 1.7 * i, hz = 200.0 * std::exp2(any(0.0, 5.0));
      const Way way = line(from, from + 1.0, hz, hz * std::exp2(any(-0.5, 0.5)), 6);
      s.press(b, way.front().first, way.front().second);
      BrushMask m(b);
      for (const auto& [beat, f] : way) s.move(m, beat, f), s.lay(m);
      s.release(m, (from + 0.5) * kBeat);
      once.paint(b, way);
      most = std::max(most, s.eq()->bands.size());
      CHECK(paintedStrokes(*s.eq()).size() == paintedStrokes(*once.eq()).size());
    }
    MESSAGE(s.eq()->bands.size() << " bands (" << most << " at the most), laid at once " << once.eq()->bands.size());
    CHECK(s.eq()->bands.size() <= once.eq()->bands.size() + 1);
  }
}

namespace {
// What the brush is to the store: one stroke that was let go, and is not through yet.
struct Late final : LateEdits {
  explicit Late(DocumentStore& s) : store(s) { s.setLateEdits(this); }
  ~Late() override { store.setLateEdits(nullptr); }
  size_t late() const noexcept override { return waits ? 1 : 0; }
  std::string_view lateLabel() const noexcept override { return "Stroke"; }
  uint64_t latePlace() const noexcept override { return place; }
  void finishLate() override {
    waits = false, ++finished;
    if (fails) return;
    CHECK(store.dispatchReplacing(last).ok());
    CHECK(store.commitLate(place).ok());
  }
  void dropLate() override {
    waits = false, ++dropped;
    CHECK(store.cancelGesture().ok());
  }
  DocumentStore& store;
  Command last;
  bool waits = false, fails = false;
  int finished = 0, dropped = 0;
  uint64_t place = 0;
};
}  // namespace

TEST_CASE("VS.49 live: a gesture that was let go is over for everybody else: an edit finds its last step done, undo drops it, and so does another document") {
  Stage s;
  DocumentStore& store = s.store;
  Late late(store);
  const Command name = RenameTrack{s.track, "one"}, better = RenameTrack{s.track, "two"};
  const auto called = [&] { return findTrackPtr(s.doc(), s.track)->name; };
  const auto begin = [&] {
    REQUIRE(store.beginGesture("Stroke").ok());
    REQUIRE(store.dispatchReplacing(name).ok());
    CHECK_FALSE(store.leaveGesture().ok());  // (nobody to leave it to)
    late.last = better, late.waits = true, late.place = store.nextPlace();
    REQUIRE(store.leaveGesture().ok());
    CHECK_FALSE(store.inGesture());
    CHECK(store.canUndo());
    CHECK(store.undoLabel() == "Stroke");
  };
  const Snapshot before = store.current();
  const size_t cursor = store.history().cursor();
  begin();
  CHECK(store.undo());
  CHECK(late.dropped == 1);
  CHECK(store.current() == before);
  CHECK(store.history().cursor() == cursor);

  begin();
  REQUIRE(store.beginGesture("Knob").ok());  // (else: already in progress)
  CHECK(late.finished == 1);
  CHECK(store.inGesture());
  CHECK(called() == "two");
  REQUIRE(store.commitGesture().ok());
  CHECK(store.history().cursor() == cursor + 1);
  CHECK(store.history().entries().back().label == "Stroke");
  CHECK(store.history().entries().back().before == before);

  // A step made away from here.
  REQUIRE(store.undo());
  REQUIRE(store.beginGesture("Stroke").ok());
  REQUIRE(store.dispatchReplacing(name).ok());
  const auto away = applyAway(store.stepBase(), better, store.ids(), store.ids());
  REQUIRE(away.ok());
  CHECK(store.takesStep(*away));
  REQUIRE(store.dispatchReplacing(*away).ok());
  CHECK(called() == "two");
  CHECK(store.takesStep(*away));  // (the next one starts from the same document)
  (void)store.ids().lane();
  CHECK_FALSE(store.takesStep(*away));
  CHECK_FALSE(store.dispatchReplacing(*away).ok());
  REQUIRE(store.cancelGesture().ok());
  CHECK(store.current() == before);

  // Its last step never comes: what it had until then goes, and what came is the only step.
  late.fails = true;
  begin();
  REQUIRE(store.dispatch(RenameTrack{s.track, "three"}).ok());
  CHECK_FALSE(store.gestureOpen());
  CHECK(called() == "three");
  CHECK(store.history().cursor() == cursor + 1);
  REQUIRE(store.undo());
  CHECK(store.current() == before);
  late.fails = false;

  begin();
  store.reset(before);
  CHECK(late.dropped == 2);
  CHECK_FALSE(store.inGesture());
}

TEST_CASE("VS.49 live: an edit beside the steps of a gesture, made away from the store, stays when the next step takes the place of the last, and is taken nowhere else") {
  Stage s;
  DocumentStore& store = s.store;
  const auto more = ops::createTrack(s.doc(), store.ids(), TrackKind::Audio, {}, "B");
  REQUIRE(more.ok());
  REQUIRE(store.dispatch(more->command).ok());
  const TrackId other = more->tracks.at(0);
  const auto called = [&](TrackId t) { return findTrackPtr(s.doc(), t)->name; };
  const Command one = RenameTrack{s.track, "one"}, two = RenameTrack{s.track, "two"}, beside = RenameTrack{other, "beside"};
  const Snapshot before = store.current();
  const size_t cursor = store.history().cursor();
  const auto alone = applyAway(before, beside, store.ids(), store.ids());
  REQUIRE(alone.ok());
  CHECK_FALSE(store.dispatchAway(*alone).ok());  // (no gesture)
  REQUIRE(store.beginGesture("Stroke").ok());
  REQUIRE(store.dispatchAway(*alone).ok());  // before the first step
  CHECK(called(other) == "beside");
  CHECK(store.stepBase() == alone->after);
  REQUIRE(store.cancelGesture().ok());
  CHECK(store.current() == before);

  REQUIRE(store.beginGesture("Stroke").ok());
  REQUIRE(store.dispatchReplacing(one).ok());
  const auto on = applyAway(store.current(), beside, store.ids(), store.ids()), under = applyAway(store.stepBase(), beside, store.ids(), store.ids());
  REQUIRE(on.ok());
  REQUIRE(under.ok());
  CHECK_FALSE(store.dispatchAway(*on).ok());  // (the step after it would undo it)
  REQUIRE(store.dispatchAway(*on, *under).ok());
  CHECK(store.lastChanges().flags == on->changes.flags);
  CHECK(called(s.track) == "one");
  CHECK(called(other) == "beside");
  CHECK(store.stepBase() == under->after);
  CHECK_FALSE(store.dispatchAway(*on, *under).ok());  // (the document is another one by now)
  REQUIRE(store.dispatchReplacing(two).ok());
  CHECK(called(s.track) == "two");
  CHECK(called(other) == "beside");
  REQUIRE(store.commitGesture().ok());
  CHECK(store.history().cursor() == cursor + 1);
  REQUIRE(store.undo());
  CHECK(store.current() == before);
}

TEST_CASE("VS.49 live: how long a step takes with 128 bands" * doctest::test_suite("perf")) {
  Stage s;
  std::vector<ops::PaintBandEdit> all(kMaxBandsPerChain - 20);
  for (size_t i = 0; i < all.size(); ++i) all[i].hz = 30.0 * std::exp2(9.0 * static_cast<double>(i) / static_cast<double>(all.size())), all[i].gainDb = -1.0;
  const auto r = ops::paintBands(s.doc(), s.store.ids(), s.track, all, "EQ");
  REQUIRE(r.ok());
  REQUIRE(s.store.dispatch(r->command).ok());
  const EqBrush b{kBeat, 0.5, 0.5, -12.0};
  s.press(b, 8.0, 300.0);
  BrushMask m(b);
  double total = 0.0;
  for (const auto& [beat, hz] : line(8.0, 40.0, 300.0, 4000.0, 60)) {
    s.move(m, beat, hz);
    s.longest = 0.0;
    s.lay(m);
    total += s.longest;
  }
  MESSAGE("a step, its bells and its edit, with " << s.eq()->bands.size() << " bands: " << total / 61.0 << " ms on average");
  CHECK(total / 61.0 < 8.0);
  REQUIRE(s.store.cancelGesture().ok());
}
