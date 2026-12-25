// VS.41 (pq/document/eq_eraser.h, edit_eq_brush.h eraseStrokes): the eraser.
//   the mask       a pass takes its whole share as far as half-way out at the softest, nothing beyond the rim; to and fro counts each time
//   of a bell      gone in its middle it is gone with its skirts; a skirt that is gone over goes, the bell stays
//   gone           with the brush a stroke was painted with, once over: the stroke, its band, its lanes; half of it: the other half is as it was, to
//                  the point; half as strong: half, and gone after some passes
//   beside it      what stands an octave away is left alone, in a band of its own or not
//   found anew     a hole in a wide stroke, its upper half: what is left is what is wanted, with bands that are free; with none it is as good as gains can
//   whoever        cuts, boosts, dynamic ones, one with a sidechain, one set by hand (and it stays by hand), one without an end; not a line, nor
//                  another band of the user's
//   lighter        erasing at random never leaves more bands than the EQ has, and all of it gone over there is nothing left: no band, no lane
//   many bands     32 strokes over each other: it erases as it does otherwise
// Every step is undone and redone exactly, saved and loaded.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);
constexpr double kAt = 40.0 * kBeat;
constexpr int kRows = 240;

double hzOf(int row) { return 20.0 * std::exp2(row * 9.96 / (kRows - 1)); }
using Way = std::vector<std::pair<double, double>>;  // beats from kAt, Hz
using Rows = std::array<double, kRows>;

BrushMask maskOf(const EqBrush& b, const Way& way) {
  BrushMask m(b);
  m.moveTo(kAt + way[0].first * kBeat, way[0].second);
  for (size_t i = 1; i < way.size(); ++i)
    for (int k = 1; k <= 12; ++k) {
      const double s = k / 12.0;
      m.moveTo(kAt + (way[i - 1].first + (way[i].first - way[i - 1].first) * s) * kBeat, way[i - 1].second * std::pow(way[i].second / way[i - 1].second, s));
    }
  return m;
}

struct Song {
  DocumentStore store;
  TrackId track;
  double longest = 0.0;  // ms, an erasure from its mask to its edit
  Song() { track = step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    if (e->empty()) return *e;
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot edited = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *edited);
    const auto text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    const auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  std::optional<PaintEq> eq() const { return paintEq(doc(), track); }
  void paint(const EqBrush& b, const Way& way, bool dynamic = false) {
    const BrushMask m = maskOf(b, way);
    StrokeFitJob job(doc(), eq(), m, dynamic);
    REQUIRE(job.room());
    REQUIRE(job.step(std::numeric_limits<double>::infinity()));
    const BrushFit f = job.take();
    step(ops::paintStroke(doc(), store.ids(), track, f, std::vector<double>(dynamic ? f.tracks.size() : 0, -30.0), job.under()));
  }
  StrokesErased erase(const BrushMask& m, double strength = 1.0) {
    const auto t0 = std::chrono::steady_clock::now();
    EraseJob job(store.current(), eq(), m, strength);
    REQUIRE(job.step(std::numeric_limits<double>::infinity()));
    const StrokesErased what = job.take();
    const auto e = ops::eraseStrokes(doc(), store.ids(), track, what);
    longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    REQUIRE(e.ok());
    CHECK(e->empty() == what.empty());
    step(e);
    return what;
  }
  std::vector<PaintedStroke> strokes() const { return eq() ? paintedStrokes(*eq()) : std::vector<PaintedStroke>{}; }
  // The brush would add to what is there.
  bool joins(const Way& way) const { return !strokesUnder(doc(), *eq(), maskOf({kBeat, 0.5, 0.6, -3.0}, way)).bells.empty(); }
  size_t bands() const { return eq() ? eq()->bands.size() : 0; }
  size_t lanes() const {
    size_t n = 0;
    for (const auto& t : doc().tracks)
      if (t->id == track) n = t->lanes.size();
    return n;
  }
  size_t points() const {
    size_t n = 0;
    for (const auto& t : doc().tracks)
      if (t->id == track)
        for (const auto& l : t->lanes) n += l->points.size();
    return n;
  }
  double db(double beat, double hz) const {
    double sum = 0.0;
    const double tick = kAt + beat * kBeat;
    if (const auto e = eq())
      for (const PaintBand& b : e->bands) sum += bellDb(b.frequency.at(tick), b.q.at(tick), b.gain.at(tick), hz);
    return sum;
  }
};

// What is wanted, bell by bell, against what there is.
class Wanted {
public:
  Wanted(const Song& s, const BrushMask& m, double strength, double fromBeat, double toBeat, int moments = 160) : from_(fromBeat), to_(toBeat), db_(static_cast<size_t>(moments)) {
    const std::optional<PaintEq> eq = s.eq();
    for (size_t i = 0; i < db_.size(); ++i) {
      const double tick = kAt + beat(i) * kBeat;
      std::array<float, kRows> left{}, bell{};
      for (int r = 0; r < kRows; ++r) left[static_cast<size_t>(r)] = static_cast<float>(eraserLeaves(m.db(tick, hzOf(r)), strength));
      for (const PaintBand& b : eq->bands) {
        for (int r = 0; r < kRows; ++r) bell[static_cast<size_t>(r)] = static_cast<float>(bellDb(b.frequency.at(tick), b.q.at(tick), b.gain.at(tick), hzOf(r)));
        eraseBell(bell, left);
        for (size_t r = 0; r < kRows; ++r) db_[i][r] += static_cast<double>(bell[r]);
      }
    }
  }
  double beat(size_t i) const { return from_ + (to_ - from_) * static_cast<double>(i) / static_cast<double>(db_.size() - 1); }
  // dB, the most that is wanted anywhere.
  double most() const {
    double out = 0.0;
    for (const Rows& rows : db_)
      for (const double db : rows) out = std::max(out, std::fabs(db));
    return out;
  }
  // dB: on average over a third of an octave, where that is most.
  double heard(const Song& s) const {
    double out = 0.0;
    for (size_t i = 0; i < db_.size(); ++i) {
      std::array<double, kRows + 1> run{};
      for (size_t r = 0; r < kRows; ++r) {
        run[r + 1] = run[r] + s.db(beat(i), hzOf(static_cast<int>(r))) - db_[i][r];
        if (r >= 7) out = std::max(out, std::fabs(run[r + 1] - run[r - 7]) / 8.0);
      }
    }
    return out;
  }

private:
  double from_, to_;
  std::vector<Rows> db_;
};

EqBrush brush(double db, double oct = 0.5, double beats = 1.0) { return {beats * kBeat, oct, 0.6, db}; }
EqBrush eraser(double oct = 0.5, double beats = 1.0, double softness = 0.6) { return eraserBrush(beats * kBeat, oct, softness); }

}  // namespace

TEST_CASE("VS.41 eraser: a pass takes its whole share as far as half-way out, nothing beyond the rim, and to and fro counts each time") {
  for (const double softness : {0.0, 0.6, 1.0}) {
    CAPTURE(softness);
    const BrushMask m = maskOf(eraser(0.5, 1.0, softness), {{0.0, 1000.0}, {8.0, 1000.0}});
    for (double beat = 0.0; beat <= 8.0; beat += 0.25) {
      for (const double oct : {-0.24, 0.0, 0.24}) CHECK(m.db(kAt + beat * kBeat, 1000.0 * std::exp2(oct)) == doctest::Approx(1.0).epsilon(0.02));
      for (const double oct : {-0.6, 0.6, 2.0}) CHECK(m.db(kAt + beat * kBeat, 1000.0 * std::exp2(oct)) == doctest::Approx(0.0));
    }
    CHECK(m.db(kAt - 0.4 * kBeat, 1000.0) == doctest::Approx(1.0).epsilon(0.02));
    CHECK(m.db(kAt - 1.2 * kBeat, 1000.0) == doctest::Approx(0.0));
    const BrushMask twice = maskOf(eraser(0.5, 1.0, softness), {{0.0, 1000.0}, {8.0, 1000.0}, {0.0, 1000.0}, {8.0, 1000.0}});
    CHECK(twice.db(kAt + 4.0 * kBeat, 1000.0) == doctest::Approx(3.0).epsilon(0.02));
  }
  CHECK(eraserLeaves(0.0, 1.0) == 1.0);
  CHECK(eraserLeaves(1.0, 1.0) == 0.0);
  CHECK(eraserLeaves(0.5, 1.0) == doctest::Approx(0.5).epsilon(0.03));
  CHECK(eraserLeaves(1.0, 0.5) == doctest::Approx(0.5).epsilon(0.03));
  CHECK(eraserLeaves(2.0, 0.5) == doctest::Approx(0.25).epsilon(0.08));
  CHECK(eraserLeaves(6.0, 0.5) == 0.0);  // (a trace is nothing)
  for (double s = 0.1; s <= 1.0; s += 0.1)
    for (double p = 0.0; p < 5.0; p += 0.1) CHECK(eraserLeaves(p + 0.1, s) <= eraserLeaves(p, s));
}

TEST_CASE("VS.41 eraser: what is wanted of a bell: its skirts go with its middle; a skirt that is gone over goes alone") {
  std::array<float, kRows> bell{}, left{};
  const auto lay = [&](double hz, double q, double db) {
    for (int r = 0; r < kRows; ++r) bell[static_cast<size_t>(r)] = static_cast<float>(bellDb(hz, q, db, hzOf(r)));
  };
  const auto clear = [&](double from, double to) {
    for (int r = 0; r < kRows; ++r) left[static_cast<size_t>(r)] = hzOf(r) >= from && hzOf(r) <= to ? 0.0f : 1.0f;
  };
  const double q = 2.0;  // (half an octave to where half its dB are)
  lay(1000.0, q, -12.0), clear(500.0, 2000.0);
  CHECK(eraseBell(bell, left) < 0.01);
  for (const float v : bell) CHECK(std::fabs(v) < 0.05f);
  // An octave and a half away: the bell stays as it is, what it did there is gone.
  lay(1000.0, q, -12.0), clear(2800.0, 5600.0);
  const std::array<float, kRows> was = bell;
  CHECK(eraseBell(bell, left) > 0.99);
  for (int r = 0; r < kRows; ++r) {
    const auto i = static_cast<size_t>(r);
    CHECK(bell[i] == doctest::Approx(left[i] == 0.0f ? 0.0f : was[i]).epsilon(0.01));
  }
  lay(1000.0, q, 0.0), clear(20.0, 20000.0);
  CHECK(eraseBell(bell, left) == 1.0);
}

TEST_CASE("VS.41 eraser: once over with a brush of its size a stroke is gone, with its band and its lanes, and it is one step to undo") {
  const Way across{{0.0, 500.0}, {4.0, 900.0}, {8.0, 600.0}}, straight{{0.0, 500.0}, {8.0, 500.0}}, up{{0.0, 300.0}, {0.5, 3000.0}};
  for (const Way& way : {across, straight, up})
    for (const bool dynamic : {false, true})
      for (const double softness : {0.0, 0.6, 1.0}) {
        CAPTURE(dynamic);
        CAPTURE(softness);
        Song s;
        s.paint(brush(-6.0), way, dynamic);
        REQUIRE(s.bands() > 0);
        const Snapshot painted = s.store.current();
        s.erase(maskOf(eraser(0.5, 1.0, softness), way));
        CHECK(s.strokes().empty());
        CHECK(s.bands() == 0);
        CHECK(s.lanes() == 0);
        REQUIRE(s.store.undo());
        CHECK(*s.store.current() == *painted);
      }
  // Nothing under it: nothing is done.
  Song s;
  CHECK(s.erase(maskOf(eraser(), straight)).empty());
  s.paint(brush(-6.0), straight);
  CHECK(s.erase(maskOf(eraser(), {{20.0, 500.0}, {24.0, 500.0}})).empty());
  CHECK(s.erase(maskOf(eraser(), {{0.0, 8000.0}, {8.0, 8000.0}})).empty());
}

TEST_CASE("VS.41 eraser: half of a stroke gone over, the other half is as it was; a hole makes two of it") {
  const Way way{{0.0, 500.0}, {8.0, 900.0}, {16.0, 500.0}};
  Song s;
  s.paint(brush(-6.0), way);
  REQUIRE(s.bands() == 1);
  const PaintBand was = s.eq()->bands[0];
  const Snapshot painted = s.store.current();
  const size_t points = s.points();
  s.erase(maskOf(eraser(1.0), {{8.0, 900.0}, {17.0, 500.0}}));
  REQUIRE(s.strokes().size() == 1);
  for (double beat = -1.0; beat <= 6.0; beat += 0.25)
    for (const double hz : {250.0, 500.0, 800.0}) CHECK(s.db(beat, hz) == doctest::Approx(bellDb(was.frequency.at(kAt + beat * kBeat), was.q.at(kAt + beat * kBeat), was.gain.at(kAt + beat * kBeat), hz)).epsilon(1e-4));
  for (double beat = 8.0; beat <= 18.0; beat += 0.25) CHECK(s.db(beat, 700.0) == 0.0);
  CHECK(static_cast<double>(s.strokes()[0].to) < kAt + 8.0 * kBeat);
  CHECK(s.points() < points);
  // Of the other lanes: nothing that is far from what is left.
  if (s.eq()->bands[0].frequency.lane) CHECK(s.eq()->bands[0].frequency.lane->points.back().tick <= s.strokes()[0].to + kBrushLead);
  while (*s.store.current() != *painted) REQUIRE(s.store.undo());
  s.erase(maskOf(eraser(1.0), {{7.0, 900.0}, {9.0, 900.0}}));
  CHECK(s.strokes().size() == 2);
  CHECK(s.bands() == 1);
  CHECK(s.db(8.0, 900.0) == 0.0);
  CHECK(s.db(2.0, 600.0) == doctest::Approx(-6.0).epsilon(0.1));
  // The brush still adds to what is left: it is as painted.
  CHECK(s.joins({{1.0, 550.0}, {3.0, 650.0}}));
  CHECK(s.joins({{12.0, 700.0}, {14.0, 600.0}}));
}

TEST_CASE("VS.41 eraser: at half its strength it takes half with each pass, until nothing is left") {
  const Way way{{0.0, 500.0}, {8.0, 500.0}};
  Song s;
  s.paint(brush(-12.0), way);
  const double was = s.db(4.0, 500.0);
  s.erase(maskOf(eraser(1.0, 2.0), way), 0.5);
  CHECK(s.db(4.0, 500.0) == doctest::Approx(0.5 * was).epsilon(0.05));
  s.erase(maskOf(eraser(1.0, 2.0), way), 0.5);
  CHECK(s.db(4.0, 500.0) == doctest::Approx(0.25 * was).epsilon(0.1));
  int more = 0;
  while (s.bands() > 0 && ++more < 10) s.erase(maskOf(eraser(1.0, 2.0), way), 0.5);
  CHECK(more <= 5);
  CHECK(s.lanes() == 0);
}

TEST_CASE("VS.41 eraser: what stands an octave away is left alone, in a band of its own and in one stroke with it") {
  // One stroke of two bells: up and down between them within its time.
  for (const bool one : {false, true}) {
    CAPTURE(one);
    Song s;
    if (one) s.paint(brush(-9.0, 0.35), {{0.0, 500.0}, {8.0, 500.0}, {8.0, 1000.0}, {0.0, 1000.0}});
    else s.paint(brush(-9.0, 0.35), {{0.0, 500.0}, {8.0, 500.0}}), s.paint(brush(-9.0, 0.35), {{0.0, 1000.0}, {8.0, 1000.0}});
    const double low = s.db(3.0, 500.0), high = s.db(3.0, 1000.0);
    REQUIRE(low < -8.0);
    REQUIRE(high < -8.0);
    const BrushMask m = maskOf(eraser(0.35), {{-1.0, 1000.0}, {7.0, 1000.0}});
    const Wanted wanted(s, m, 1.0, -1.0, 6.0);
    s.erase(m);
    CHECK(wanted.heard(s) < 0.8);
    CHECK(std::fabs(s.db(3.0, 1000.0)) < 1.5);
    CHECK(s.db(3.0, 500.0) == doctest::Approx(low).epsilon(0.12));  // (less by what the other one's skirt did there)
  }
}

TEST_CASE("VS.41 eraser: a hole in a wide stroke, and its upper half: most of it is gone there at once and more with each time, beside it most stays") {
  const Way way{{0.0, 1000.0}, {8.0, 1000.0}};
  for (const bool hole : {true, false}) {
    CAPTURE(hole);
    const double at = hole ? 1000.0 : 2400.0, stays = 500.0;
    Song s;
    s.paint(brush(-12.0, 2.0), way);
    REQUIRE(s.bands() == 1);
    const double was = s.db(4.0, at), beside = s.db(4.0, stays);
    const BrushMask m = maskOf(eraser(hole ? 0.4 : 1.0), {{-1.0, at}, {9.0, at}});
    const Wanted wanted(s, m, 1.0, 1.0, 7.0);
    const double before = wanted.heard(s);
    const StrokesErased what = s.erase(m);
    const double after = wanted.heard(s), once = s.db(4.0, at);
    const std::string name = hole ? "a hole" : "the upper half";
    MESSAGE(name << ": " << was << " dB there, then " << once << "; beside it " << beside << ", then " << s.db(4.0, stays) << "; " << before << " dB to take, " << after << " off; " << s.bands()
                                                << " bands, " << s.points() << " points, " << s.longest << " ms");
    CHECK(what.again.size() == 1);
    CHECK(after < 0.5 * before);
    CHECK(std::fabs(once) < 0.4 * std::fabs(was));
    CHECK(s.db(4.0, stays) < 0.6 * beside);
    CHECK(s.bands() <= 4);
    for (int i = 0; i < 3; ++i) {
      s.erase(m);
      MESSAGE("again: " << s.db(4.0, at) << ", beside " << s.db(4.0, stays) << "; " << s.bands() << " bands, " << s.points() << " points");
    }
    CHECK(std::fabs(s.db(4.0, at)) < 0.25 * std::fabs(was));
    CHECK(s.db(4.0, stays) < 0.4 * beside);
    CHECK(s.bands() <= 6);
  }
}

TEST_CASE("VS.41 eraser: one set by hand, one with a sidechain, one without an end; never a line, nor another band of the user's") {
  const Way way{{0.0, 500.0}, {8.0, 500.0}};
  {  // A point of its gain moved.
    Song s;
    s.paint(brush(-6.0), way);
    const PaintBand band = s.eq()->bands[0];
    const auto inside = std::find_if(band.gain.lane->points.begin(), band.gain.lane->points.end(), [&](const Breakpoint& p) { return p.value < 0.45f; });
    REQUIRE(inside != band.gain.lane->points.end());
    s.step(ops::moveBreakpoints(s.doc(), s.track, band.gain.lane->id, std::vector{inside->id}, 0, 0.01));
    const Snapshot set = s.store.current();
    s.erase(maskOf(eraser(1.0), {{5.0, 500.0}, {9.0, 500.0}}));
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.db(1.0, 500.0) < -4.0);
    CHECK(s.db(6.0, 500.0) == 0.0);
    CHECK_FALSE(s.joins({{0.0, 500.0}, {3.0, 500.0}}));  // (by hand it stays)
    while (*s.store.current() != *set) REQUIRE(s.store.undo());
    s.erase(maskOf(eraser(1.0), {{-1.0, 500.0}, {9.0, 500.0}}));
    CHECK(s.bands() == 0);
  }
  {  // Its gain never comes back to 0 dB.
    Song s;
    s.paint(brush(-6.0), way);
    const AutomationLane& lane = *s.eq()->bands[0].gain.lane;
    std::vector<BreakpointId> last;
    for (const Breakpoint& p : lane.points)
      if (static_cast<double>(p.tick) > kAt + 6.0 * kBeat) last.push_back(p.id);
    s.step(ops::deleteBreakpoints(s.doc(), s.track, lane.id, last));
    REQUIRE(s.strokes().size() == 1);
    REQUIRE(s.strokes()[0].endless);
    s.erase(maskOf(eraser(1.0), {{10.0, 500.0}, {14.0, 500.0}}));
    CHECK(s.db(12.0, 500.0) == 0.0);
    CHECK(s.db(4.0, 500.0) == doctest::Approx(-6.0).epsilon(0.1));
    CHECK(s.db(40.0, 500.0) < -3.0);  // (it goes on after it)
    CHECK(s.strokes().size() == 2);
  }
  {  // A line and a band of the user's own.
    Song s;
    s.paint(brush(-6.0), way);
    std::vector<ops::PaintBandEdit> lines(2);
    lines[0].hz = 500.0, lines[0].gainDb = 3.0, lines[1].hz = 700.0, lines[1].gainDb = -3.0;
    s.step(ops::paintBands(s.doc(), s.store.ids(), s.track, lines, "EQ Lines"));
    const auto mine = [&] {
      std::vector<PaintBand> out;
      const std::optional<PaintEq> eq = s.eq();
      for (const PaintBand& b : eq->bands)
        if (!b.strokes) out.push_back(b);
      return out;
    };
    const std::vector<PaintBand> before = mine();
    REQUIRE(before.size() == 2);
    s.erase(maskOf(eraser(2.0), {{-1.0, 600.0}, {9.0, 600.0}}));
    CHECK(s.strokes().empty());
    CHECK(mine() == before);
  }
}

TEST_CASE("VS.41 eraser: under 32 strokes that lie over each other it erases as it does otherwise") {
  Song s;
  for (int i = 0; i < 32; ++i) s.paint(brush(i % 3 == 0 ? 4.0 : -4.0, 0.12), {{0.0 + 0.1 * i, 40.0 * std::exp2(i * 0.27)}, {6.0 + 0.1 * i, 40.0 * std::exp2(i * 0.27)}});
  MESSAGE(s.bands() << " bands, " << s.lanes() << " lanes, " << s.points() << " points");
  REQUIRE(s.bands() >= 24);
  const size_t bands = s.bands(), lanes = s.lanes(), points = s.points();
  const Snapshot full = s.store.current();
  const BrushMask some = maskOf(eraser(0.8), {{-1.0, 1000.0}, {11.0, 1000.0}});
  const Wanted wanted(s, some, 1.0, 0.0, 9.0);
  s.erase(some);
  MESSAGE("some of it erased: " << s.bands() << " bands, " << s.lanes() << " lanes, " << s.points() << " points, off by " << wanted.heard(s) << " dB, " << s.longest << " ms");
  CHECK(s.bands() < bands);
  CHECK(s.lanes() < lanes);
  CHECK(s.points() < points);
  CHECK(wanted.heard(s) < 1.2);
  while (*s.store.current() != *full) REQUIRE(s.store.undo());
  s.erase(maskOf(eraser(6.0, 2.0), {{-2.0, 700.0}, {12.0, 700.0}}));
  CHECK(s.bands() == 0);
  CHECK(s.lanes() == 0);
}

// Both kinds would like a band more, for a hole, and there is one.
TEST_CASE("VS.41 eraser: a static and a dynamic stroke under it, and room for one band: both are erased, as far as it goes") {
  Song s;
  std::vector<ops::PaintBandEdit> lines(kMaxBandsPerChain - 3);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 40.0 * std::exp2(0.25 * static_cast<double>(i)), lines[i].gainDb = 1.0;
  s.step(ops::paintBands(s.doc(), s.store.ids(), s.track, lines, "EQ Lines"));
  const Way way{{0.0, 1000.0}, {8.0, 1000.0}};
  s.paint(brush(-12.0, 2.0), way);
  s.paint(brush(-12.0, 2.0), way, true);
  REQUIRE(s.bands() == kMaxBandsPerChain - 1);
  const auto of = [&](bool dynamic) {
    double sum = 0.0;
    const std::optional<PaintEq> eq = s.eq();
    for (const PaintBand& b : eq->bands)
      if (const double tick = kAt + 4.0 * kBeat; b.strokes && b.dynamic == dynamic) sum += bellDb(b.frequency.at(tick), b.q.at(tick), b.gain.at(tick), 1000.0);
    return sum;
  };
  const double was[2] = {of(false), of(true)};
  const StrokesErased what = s.erase(maskOf(eraser(0.4), {{-1.0, 1000.0}, {9.0, 1000.0}}));
  MESSAGE("static " << was[0] << " dB there, then " << of(false) << "; dynamic " << was[1] << ", then " << of(true) << "; " << s.bands() << " bands");
  CHECK(what.again.size() == 2);
  CHECK(s.bands() <= kMaxBandsPerChain);
  CHECK(std::fabs(of(false)) < 0.6 * std::fabs(was[0]));
  CHECK(std::fabs(of(true)) < 0.6 * std::fabs(was[1]));
}

TEST_CASE("VS.49 eraser: the flank of a bell goes with the last of its middle, not all at once, and on a finer grid it is the same") {
  // The eraser's edge comes down from above over a bell of 12 dB at 1 kHz, a 96th of an octave at a time. What is left, on average over a third of
  // an octave, where that changes most from one step to the next; and against the same with twice the rows.
  constexpr double kHz = 1000.0, kDb = 12.0;
  const auto left = [&](double q, double edge, size_t rows) {
    std::vector<float> bell(rows), leaves(rows), out(static_cast<size_t>(kRows) - 8);
    const double per = 240.0 / static_cast<double>(rows) / 24.0;  // octaves above 20 Hz
    for (size_t r = 0; r < rows; ++r) {
      const double oct = static_cast<double>(r) * per;
      bell[r] = static_cast<float>(bellDb(kHz, q, kDb, 20.0 * std::exp2(oct)));
      leaves[r] = static_cast<float>(std::clamp((edge - oct) / 0.2, 0.0, 1.0));
    }
    eraseBell(bell, leaves);
    const size_t third = rows / 30, every = rows / 240;
    for (size_t k = 0; k < out.size(); ++k) out[k] = static_cast<float>(std::accumulate(bell.begin() + static_cast<std::ptrdiff_t>(k * every), bell.begin() + static_cast<std::ptrdiff_t>(k * every + third), 0.0) / static_cast<double>(third));
    return out;
  };
  const auto apart = [](const std::vector<float>& a, const std::vector<float>& b) {
    double most = 0.0;
    for (size_t i = 0; i < a.size(); ++i) most = std::max(most, std::fabs(static_cast<double>(a[i] - b[i])));
    return most;
  };
  for (const double q : {0.7, 1.4, 4.0}) {
    CAPTURE(q);
    double jump = 0.0, finer = 0.0;
    std::vector<float> before = left(q, 10.0, 240);
    CHECK(*std::max_element(before.begin(), before.end()) > 0.75 * kDb);
    for (int step = 1; step <= 960; ++step) {
      const double edge = 10.0 - step / 96.0;
      std::vector<float> now = left(q, edge, 240);
      jump = std::max(jump, apart(now, before)), finer = std::max(finer, apart(now, left(q, edge, 480)));
      before = std::move(now);
    }
    CHECK(*std::max_element(before.begin(), before.end()) == doctest::Approx(0.0));
    MESSAGE("Q " << q << ": at most " << jump << " dB from one step to the next, " << finer << " dB on a finer grid");
    CHECK(jump < 1.5);
    CHECK(finer < 1.0);
  }
}

TEST_CASE("VS.41 eraser: over a scribble at random: what is left is what is wanted, and all of it gone over nothing is left") {
  double worst = 0.0, longest = 0.0;
  size_t had = 0, has = 0;  // points
  for (uint32_t seed = 1; seed <= 6; ++seed) {
    CAPTURE(seed);
    std::mt19937 rng(seed);
    const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    Song s;
    for (int i = 0; i < 10; ++i) {
      const double hz = 80.0 * std::exp2(any(0.0, 7.0)), at = any(0.0, 12.0);
      s.paint(brush(any(0.0, 1.0) < 0.7 ? any(-9.0, -1.0) : any(1.0, 6.0), any(0.2, 1.2), any(0.4, 1.5)), {{at, hz}, {at + any(1.0, 6.0), hz * std::exp2(any(-1.0, 1.0))}}, any(0.0, 1.0) < 0.25);
    }
    const size_t bands = s.bands(), points = s.points();
    double off = 0.0;
    for (int i = 0; i < 4; ++i) {
      const double hz = 80.0 * std::exp2(any(0.0, 7.0)), at = any(0.0, 12.0);
      const BrushMask m = maskOf(eraser(any(0.4, 1.0), any(0.5, 1.5)), {{at, hz}, {at + any(1.0, 6.0), hz * std::exp2(any(-1.0, 1.0))}});
      const Wanted wanted(s, m, 1.0, -2.0, 21.0, 200);
      const size_t before = s.bands();
      const StrokesErased what = s.erase(m);
      const double is = wanted.heard(s);
      MESSAGE("  " << wanted.most() << " dB wanted, off by " << is << "; " << before << " bands, then " << s.bands() << ", fitted " << what.again.size() << " times");
      off = std::max(off, is);
    }
    MESSAGE("seed " << seed << ": " << bands << " bands and " << points << " points, then " << s.bands() << " and " << s.points() << "; off by " << off << " dB, the longest " << s.longest << " ms");
    CHECK(s.bands() <= kMaxBandsPerChain);
    CHECK(s.bands() <= bands + 4);  // (four times over it, one more for a hole each time)
    worst = std::max(worst, off), longest = std::max(longest, s.longest), had += points, has += s.points();
    s.erase(maskOf(eraser(8.0, 3.0), {{-3.0, 600.0}, {24.0, 600.0}}));
    CHECK(s.strokes().empty());
    CHECK(s.bands() == 0);
    CHECK(s.lanes() == 0);
  }
  MESSAGE("the worst " << worst << " dB, the longest " << longest << " ms; " << had << " points, then " << has);
  CHECK(worst < 3.5);  // (of boosts of 20 dB over each other)
  CHECK(static_cast<double>(has) < 1.35 * static_cast<double>(had));
}

TEST_CASE("VS.41 eraser: found a little at a time it is the same as at once") {
  Song s;
  s.paint(brush(-12.0, 2.0), {{0.0, 1000.0}, {8.0, 1000.0}});
  s.paint(brush(5.0, 0.5), {{2.0, 300.0}, {9.0, 700.0}}, true);
  const BrushMask m = maskOf(eraser(0.4), {{-1.0, 1000.0}, {9.0, 700.0}});
  EraseJob once(s.store.current(), s.eq(), m, 1.0), slowly(s.store.current(), s.eq(), m, 1.0);
  REQUIRE(once.step(std::numeric_limits<double>::infinity()));
  int steps = 1;
  while (!slowly.step(0.2)) ++steps;
  CHECK(steps > 2);
  const StrokesErased a = once.take(), b = slowly.take();
  REQUIRE(a.less.size() == b.less.size());
  for (size_t i = 0; i < a.less.size(); ++i) CHECK(a.less[i].gain == b.less[i].gain);
  REQUIRE(a.again.size() == b.again.size());
  for (size_t i = 0; i < a.again.size(); ++i) {
    REQUIRE(a.again[i].fit.tracks.size() == b.again[i].fit.tracks.size());
    for (size_t k = 0; k < a.again[i].fit.tracks.size(); ++k) CHECK(a.again[i].fit.tracks[k].gain == b.again[i].fit.tracks[k].gain);
  }
}
