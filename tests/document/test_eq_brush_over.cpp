// VS.16 (pq/document/eq_brush.h "the mask", "over others"; edit_eq_brush.h OVER OTHERS): the brush builds up.
//   one stroke      a pass gives exactly the brush's dB at its centre, whatever the speed; to and fro adds each time; standing still and a
//                   hand that trembles add nothing; a click is one dab; never beyond ±24 dB; the parts are what the brush gives
//   over strokes    what is there and the new paint are one stroke: 20 passes of 0.5 dB are 10 dB, the shape too; random strokes against
//                   their exact sum on a fine grid; a boost takes a cut back, and at 0 dB everywhere the bands go
//   what is touched only the new stroke's time, and a bounded way beyond: the points outside are the same, and a chain of strokes over a whole song
//                   costs a new one nothing; what only touches stays by itself
//   never           into a band that the user made something else of, one with a sidechain, one of the other kind; nor what somebody set by
//                   hand on the panel or in a lane: not one of its points is written anew
//   dynamic         the threshold stays that of the first pass
//   bands           after 100 strokes in one place, and after 100 over a song; 32 taken: a stroke over one that is there still adds to it
//   copies          of a stroke (Duplicate, copy and paste, the sides of an EQ) are the brush's too: painting on one adds to it
//   too much        together the bells never do more than a dB beyond the most that was painted at that moment, after twenty passes too
//   the ceiling     (eq_brush.h) however it is painted, moved, made stronger: all strokes together boost at most 24.5 dB and cut at most 36
//                   anywhere. A case for each rule: rubbed on and on; static and dynamic; a stroke's strength; moved onto another; set by hand;
//                   the user's own bands; and sixty edits at random
//   at once         what can't wait takes some ms, however much was painted, and is not far off
// Every step is undone and redone exactly, saved and loaded.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/core/automation_curve.h"
#include "pq/document/commands.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);
constexpr double kAt = 40.0 * kBeat;  // where the strokes are
constexpr int kRows = 240;            // of ten octaves

double hzOf(int row) { return 20.0 * std::exp2(row * 9.96 / (kRows - 1)); }

struct Song {
  DocumentStore store;
  TrackId track;
  bool thorough = true;  // every step undone, redone, saved and loaded
  std::array<int, 3> ways{};  // how many strokes were fitted with all that is there; in another way
  BrushRest rest, restDynamic;  // what the strokes left over …
  std::optional<PaintEq> after;  // … that made the EQ this one (EqBrushTool)
  double longest = 0.0;  // ms, a stroke from its paint to its edit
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
    if (!thorough) return *e;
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
  // As the tool does it.
  BrushFit paint(const BrushMask& m, bool dynamic = false, double thresholdDb = -30.0) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::optional<PaintEq> is = eq();
    if (is != after) rest = {}, restDynamic = {};
    StrokeFitJob job(doc(), is, m, dynamic, dynamic ? restDynamic : rest);
    REQUIRE(job.room());
    REQUIRE(job.step(std::numeric_limits<double>::infinity()));
    const BrushFit f = job.take();
    const auto e = ops::paintStroke(doc(), store.ids(), track, f, dynamic ? std::vector<double>(f.tracks.size(), thresholdDb) : std::vector<double>{}, job.under());
    ways[std::min<size_t>(job.way(), 2)] += 1;
    longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    step(e);
    (dynamic ? restDynamic : rest).put(f.rest), after = eq();
    return f;
  }
  std::vector<PaintedStroke> strokes() const { return eq() ? paintedStrokes(*eq()) : std::vector<PaintedStroke>{}; }
  size_t bands() const { return eq() ? eq()->bands.size() : 0; }
  size_t points() const {
    size_t n = 0;
    if (const auto e = eq())
      for (const PaintBand& b : e->bands)
        for (const PaintParam* p : {&b.frequency, &b.q, &b.gain}) n += p->lane ? p->lane->points.size() : 0;
    return n;
  }
  std::array<double, kRows> db(double tick) const {
    std::array<double, kRows> out{};
    if (const auto e = eq())
      for (const PaintBand& b : e->bands)
        if (const double g = b.gain.at(tick); g != 0.0)
          for (int r = 0; r < kRows; ++r) out[static_cast<size_t>(r)] += bellDb(b.frequency.at(tick), b.q.at(tick), g, hzOf(r));
    return out;
  }
  double db(double tick, double hz) const {
    double sum = 0.0;
    if (const auto e = eq())
      for (const PaintBand& b : e->bands) sum += bellDb(b.frequency.at(tick), b.q.at(tick), b.gain.at(tick), hz);
    return sum;
  }
};

BrushMask maskOf(const EqBrush& b, const std::vector<std::pair<double, double>>& way, int steps = 12) {  // beats from kAt, Hz
  BrushMask m(b);
  m.moveTo(kAt + way[0].first * kBeat, way[0].second);
  for (size_t i = 1; i < way.size(); ++i)
    for (int k = 1; k <= steps; ++k) {
      const double s = static_cast<double>(k) / steps;
      m.moveTo(kAt + (way[i - 1].first + (way[i].first - way[i - 1].first) * s) * kBeat, way[i - 1].second * std::pow(way[i].second / way[i - 1].second, s));
    }
  return m;
}

// What was painted, added up.
class Exact {
public:
  Exact(double fromBeat, double toBeat, int slices) : from_(kAt + fromBeat * kBeat), to_(kAt + toBeat * kBeat), db_(static_cast<size_t>(slices)) {}
  double tick(size_t i) const { return from_ + (to_ - from_) * static_cast<double>(i) / static_cast<double>(db_.size() - 1); }
  void add(const BrushMask& m) {
    for (size_t i = 0; i < db_.size(); ++i)
      for (int r = 0; r < kRows; ++r) {
        double& x = db_[i][static_cast<size_t>(r)];
        x = std::clamp(x + m.db(tick(i), hzOf(r)), -24.0, 24.0);
      }
  }
  void add(const Song& s) {
    for (size_t i = 0; i < db_.size(); ++i) {
      const std::array<double, kRows> is = s.db(tick(i));
      for (size_t r = 0; r < kRows; ++r) db_[i][r] += is[r];
    }
  }
  struct Off {
    double worst = 0.0, heard = 0.0, typical = 0.0;  // dB: anywhere; on average over a third of an octave where that is most; the painted area
    double beyond = 0.0;                             // … and the most of a moment beyond the most that was painted there
  };
  Off off(const Song& s) const {
    Off out;
    double sum = 0.0;
    size_t cells = 0;
    constexpr int kThird = 8;
    for (size_t i = 0; i < db_.size(); ++i) {
      const std::array<double, kRows> is = s.db(tick(i));
      std::array<double, kRows + 1> run{};
      const auto [least, most] = std::minmax_element(is.begin(), is.end());
      const auto [cut, boost] = std::minmax_element(db_[i].begin(), db_[i].end());
      out.beyond = std::max({out.beyond, *most - std::max(0.0, *boost), std::min(0.0, *cut) - *least});
      for (size_t r = 0; r < kRows; ++r) {
        const double e = is[r] - db_[i][r];
        run[r + 1] = run[r] + e;
        out.worst = std::max(out.worst, std::fabs(e));
        if (r + 1 >= kThird) out.heard = std::max(out.heard, std::fabs(run[r + 1] - run[r + 1 - kThird]) / kThird);
        if (std::fabs(db_[i][r]) > 0.5) sum += e * e, ++cells;
      }
    }
    out.typical = cells > 0 ? std::sqrt(sum / static_cast<double>(cells)) : 0.0;
    return out;
  }

private:
  double from_, to_;
  std::vector<std::array<double, kRows>> db_;
};

}  // namespace

TEST_CASE("VS.16 eq brush: one pass gives the brush's dB at its centre, at any speed; a click is one dab; standing still adds nothing") {
  for (const double softness : {0.0, 0.4, 1.0})
    for (const double db : {-1.0, 0.1, -12.0}) {
      const EqBrush b{kBeat, 0.5, softness, db};
      CAPTURE(softness);
      CAPTURE(db);
      for (const int events : {2, 7, 60, 900}) {  // from a stroke of the wrist to a snail
        CAPTURE(events);
        BrushMask across(b), up(b);
        for (int i = 0; i < events; ++i) {
          const double s = static_cast<double>(i) / (events - 1);
          across.moveTo(kAt + 8.0 * s * kBeat, 500.0), up.moveTo(kAt, 200.0 * std::exp2(4.0 * s));
        }
        for (double beat = 0.0; beat <= 8.0; beat += 0.1) CHECK(across.db(kAt + beat * kBeat, 500.0) == doctest::Approx(db).epsilon(0.02));
        for (double oct = 0.5; oct <= 3.5; oct += 0.1) CHECK(up.db(kAt, 200.0 * std::exp2(oct)) == doctest::Approx(db).epsilon(0.02));
        CHECK(across.most() == doctest::Approx(db).epsilon(0.02));  // (between two rows of its grid a little is missing)
        if (events != 7) continue;
        const BrushFit played = fitBrush(across);
        CHECK(std::fabs(played.db(kAt + 4.0 * kBeat, 500.0) - db) < 0.02 + 0.01 * std::fabs(db));
      }
      BrushMask click(b);
      click.moveTo(kAt, 500.0);
      const double once = click.db(kAt, 500.0);
      CHECK(once == doctest::Approx(db).epsilon(0.02));
      for (int i = 0; i < 100; ++i) click.moveTo(kAt, 500.0);
      CHECK(click.db(kAt, 500.0) == once);
      const BrushMask::Range r = click.takeChanged();
      CHECK(r.to > r.from);
      click.moveTo(kAt, 500.0);
      const BrushMask::Range none = click.takeChanged();
      CHECK_FALSE(none.to > none.from);
    }
}

TEST_CASE("VS.16 eq brush: to and fro within a stroke adds each time; a hand that trembles adds nothing") {
  std::mt19937 rng(4);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  for (const double softness : {0.0, 0.6, 1.0}) {
    const EqBrush b{kBeat, 0.5, softness, -1.0};
    CAPTURE(softness);
    BrushMask m(b);
    m.moveTo(kAt - 3.0 * kBeat, 500.0);
    for (int pass = 1; pass <= 40; ++pass) {
      m.moveTo(kAt + (pass % 2 == 1 ? 3.0 : -3.0) * kBeat, 500.0);
      if (pass <= 20) CHECK(m.db(kAt, 500.0) == doctest::Approx(-pass).epsilon(0.015));  // (between two rows of its grid: a little is missing)
      CHECK(m.most() >= -24.0 - 1e-6);
    }
    CHECK(m.db(kAt, 500.0) == doctest::Approx(-24.0).epsilon(2e-3));  // (the EQ's end)
    // Up and down: away is where the brush gives little; its skirts are wide, so a little of the next pass is there already.
    BrushMask v(b);
    v.moveTo(kAt, 500.0 * std::exp2(-2.0));
    for (int pass = 1; pass <= 10; ++pass) v.moveTo(kAt, 500.0 * std::exp2(pass % 2 == 1 ? 2.0 : -2.0));
    CHECK(v.db(kAt, 500.0) <= -9.0);
    CHECK(v.db(kAt, 500.0) >= -10.0 - 1e-6);
    // A hand that holds the brush in a place, and one that follows a line with it: a tenth of its radius to every side. Nowhere more than a
    // pass, at a hard rim either.
    BrushMask still(b), along(b);
    still.moveTo(kAt, 500.0), along.moveTo(kAt, 500.0);
    for (int i = 0; i < 300; ++i) {
      still.moveTo(kAt + any(-0.1, 0.1) * kBeat, 500.0 * std::exp2(any(-0.05, 0.05)));
      along.moveTo(kAt + 0.02 * i * kBeat, 500.0 * std::exp2(any(-0.05, 0.05)));
    }
    CHECK(still.most() >= -1.01);
    CHECK(along.most() >= -1.01);
    // A thin brush, 4 px: a hand goes to and fro by as much as that without meaning it. EqBrush::back says how far it may: here 6 px.
    constexpr double kPx = kBeat / 4.0, kPxOct = 0.5 / 4.0;
    const EqBrush thin{4.0 * kPx, 4.0 * kPxOct, softness, -1.0, 1.5};
    BrushMask rests(thin), follows(thin), fro(thin), less(thin);
    rests.moveTo(kAt, 500.0), follows.moveTo(kAt, 500.0), fro.moveTo(kAt, 500.0), less.moveTo(kAt, 500.0);
    double x = 0.0, y = 0.0;
    for (int i = 0; i < 300; ++i) {  // each event 1 to 2 px from the one before, never 3 from where the hand is
      double dx = 0.0, dy = 0.0;
      do {
        const double way = any(1.0, 2.0), to = any(0.0, 6.2832);
        dx = way * std::cos(to), dy = way * std::sin(to);
      } while (std::hypot(x + dx, y + dy) > 2.9);
      x += dx, y += dy;
      rests.moveTo(kAt + x * kPx, 500.0 * std::exp2(y * kPxOct));
      follows.moveTo(kAt + (0.3 * i + x) * kPx, 500.0 * std::exp2(y * kPxOct));
    }
    CHECK(rests.most() >= -1.01);
    CHECK(follows.most() >= -1.01);
    // To and fro in earnest it adds, a pass each time once it has been all the way off.
    for (int i = 1; i <= 8; ++i) fro.moveTo(kAt + (i % 2 == 1 ? 11.0 : 0.0) * kPx, 500.0), less.moveTo(kAt + (i % 2 == 1 ? 5.0 : 0.0) * kPx, 500.0);
    CHECK(fro.db(kAt, 500.0) == doctest::Approx(-5.0).epsilon(0.02));
    CHECK(less.most() >= -1.01);
  }
}

TEST_CASE("VS.16 eq strokes: twenty strokes of 0.5 dB in a place are one of 10 dB, their shape too") {
  std::mt19937 rng(8);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  // The same way each time; by hand; from and to other ends.
  for (const int how : {0, 1, 2})
    for (const double db : {-0.5, 1.0}) {
      CAPTURE(how);
      CAPTURE(db);
      Song s;
      Exact exact(-4.0, 12.0, 300);
      for (int i = 0; i < 20; ++i) {
        const double j = how == 0 ? 0.0 : 0.1, k = how == 2 ? 2.0 : j;
        const BrushMask m = maskOf({kBeat, 0.5, 0.6, db}, {{any(-k, k), 500.0 * std::exp2(any(-j, j))}, {8.0 + any(-k, k), 500.0 * std::exp2(any(-j, j))}});
        exact.add(m);
        s.paint(m);
      }
      const Exact::Off off = exact.off(s);
      MESSAGE("20 x " << db << " dB, way " << how << ": " << s.db(kAt + 4.0 * kBeat, 500.0) << " dB; off by " << off.worst << " at the worst place, heard " << off.heard << ", typically "
                      << off.typical << ", beyond " << off.beyond << "; " << s.bands() << " bands, " << s.points() << " points, the longest " << s.longest << " ms");
      CHECK(std::fabs(s.db(kAt + 4.0 * kBeat, 500.0) - 20.0 * db) < (how == 0 ? 0.5 : 1.0) * std::max(1.0, std::fabs(db)));
      CHECK(off.heard < 0.7);
      CHECK(off.beyond < 1.0);
      CHECK(s.strokes().size() == 1);
    }
}

TEST_CASE("VS.16 eq strokes: any strokes over each other against their exact sum") {
  for (const int seed : {1, 2, 3, 4, 5, 6}) {
    CAPTURE(seed);
    std::mt19937 rng(static_cast<uint32_t>(seed));
    const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    Song s;
    s.thorough = seed <= 2;
    Exact exact(-3.0, 19.0, 1500);  // (what is wrong for a hundredth of a beat is a click)
    const int n = 24;
    double most = 0.0;
    for (int i = 0; i < n; ++i) {
      // One brush for the seed, as one works; cuts, and in the later seeds boosts among them.
      const EqBrush b{(0.5 + 0.25 * seed) * kBeat, 0.3 + 0.1 * seed, 0.7, (seed > 3 && i % 3 == 2 ? 1.0 : -1.0) * (seed % 2 == 0 ? 1.0 : 2.0)};
      const double beat = any(0.0, 12.0), oct = any(3.0, 6.0);
      std::vector<std::pair<double, double>> way{{beat, 20.0 * std::exp2(oct)}};
      for (int k = 0; k < 1 + i % 3; ++k) way.push_back({std::clamp(way.back().first + any(-4.0, 4.0), 0.0, 16.0), way.back().second * std::exp2(any(-0.4, 0.4))});
      const BrushMask m = maskOf(b, way);
      exact.add(m);
      s.paint(m);
      most = std::max(most, std::fabs(m.most()));
    }
    const Exact::Off off = exact.off(s);
    MESSAGE("seed " << seed << ": off by " << off.worst << " dB at the worst place, heard " << off.heard << ", typically " << off.typical << ", beyond " << off.beyond << "; " << s.bands() << " bands, " << s.points()
                    << " points, the longest " << s.longest << " ms");
    CHECK(off.heard < 1.5);
    CHECK(off.typical < 0.7);
    CHECK(off.beyond < 1.0);
    CHECK(s.bands() <= 12);
  }
}

TEST_CASE("VS.16 eq strokes: cuts over cuts are cuts, boosts over boosts are boosts, however wild") {
  // (A boost among cuts would be a stroke of its own that nobody painted, in the other colour.)
  double heard = 0.0, typical = 0.0;
  for (int seed = 0; seed < 24; ++seed) {
    CAPTURE(seed);
    std::mt19937 rng(static_cast<uint32_t>(100 + seed));
    const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    const double sign = seed % 2 == 0 ? -1.0 : 1.0;
    Song s;
    s.thorough = false;
    Exact exact(-3.0, 23.0, 400);
    // To and fro over some octaves again and again, the same way each time or another one.
    const double turns = any(0.3, 0.7), leans = any(0.2, 0.9), octaves = any(0.5, 2.5);
    for (int round = 0; round < 4; ++round) {
      const double late = seed % 3 == 0 ? 0.0 : any(-2.0, 2.0);
      std::vector<std::pair<double, double>> way;
      for (int i = 0; i <= 160; ++i) way.push_back({late + 10.0 + 0.04 * i + 4.0 * std::sin(turns * i / 8.0), 300.0 * std::exp2(octaves * std::sin(leans * i / 8.0 + late))});
      const BrushMask m = maskOf({(0.7 + 0.1 * (seed % 5)) * kBeat, 0.3 + 0.1 * (seed % 6), seed % 4 / 3.0, sign}, way);
      exact.add(m);
      s.paint(m);
      for (const PaintedStroke& k : s.strokes())
        for (const PaintedStroke::Part& part : k.parts) CHECK(part.db * sign > 0.0);
    }
    const Exact::Off off = exact.off(s);
    heard = std::max(heard, off.heard), typical = std::max(typical, off.typical);
    CHECK(off.beyond < 1.0);
  }
  MESSAGE("heard " << heard << " dB off at the worst place, typically " << typical);
}

TEST_CASE("VS.16 eq strokes: a boost takes a cut back, and where nothing is left the band goes") {
  for (const double db : {-1.0, -3.0, -12.0}) {
    CAPTURE(db);
    Song s;
    const std::vector<std::pair<double, double>> way{{0.0, 500.0}, {6.0, 700.0}};
    s.paint(maskOf({kBeat, 0.5, 0.6, db}, way));
    REQUIRE(s.bands() == 1);
    // Half of it by hand, a little beside it.
    s.paint(maskOf({kBeat, 0.5, 0.6, -0.5 * db}, {{0.05, 510.0}, {6.0, 690.0}}));
    CHECK(s.db(kAt + 3.0 * kBeat, 592.0) == doctest::Approx(0.5 * db).epsilon(0.12));
    CHECK(s.bands() == 1);
    CHECK(s.strokes().size() == 1);
    s.paint(maskOf({kBeat, 0.5, 0.6, -0.5 * db}, way));
    CHECK(s.strokes().empty());
    CHECK(s.bands() == 0);
    // More than that is a boost.
    s.paint(maskOf({kBeat, 0.5, 0.6, db}, way));
    s.paint(maskOf({kBeat, 0.5, 0.6, -2.0 * db}, way));
    CHECK(s.db(kAt + 3.0 * kBeat, 592.0) == doctest::Approx(-db).epsilon(db == -12.0 ? 0.13 : 0.1));  // (a bell of 24 dB less one of 12 is more pointed than any bell)
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.strokes()[0].db() * db < 0.0);
    CHECK(s.bands() == 1);
  }
  // A cut whose middle is taken back: two ends stay, each a stroke.
  Song s;
  s.paint(maskOf({kBeat, 0.5, 0.6, -6.0}, {{0.0, 500.0}, {20.0, 500.0}}));
  s.paint(maskOf({kBeat, 0.5, 0.6, 6.0}, {{8.0, 500.0}, {12.0, 500.0}}));
  CHECK(std::fabs(s.db(kAt + 10.0 * kBeat, 500.0)) < 0.7);
  CHECK(s.db(kAt + 4.0 * kBeat, 500.0) == doctest::Approx(-6.0).epsilon(0.05));
  CHECK(s.db(kAt + 16.0 * kBeat, 500.0) == doctest::Approx(-6.0).epsilon(0.05));
}

TEST_CASE("VS.16 eq strokes: outside the new stroke everything stays as it is, however long what it lies over") {
  Song s;
  s.thorough = false;
  // A song's worth of strokes that hang together: gliding ones, each over the end of the one before.
  for (int i = 0; i < 40; ++i) s.paint(maskOf({kBeat, 0.4, 0.6, -3.0}, {{12.0 * i, 400.0}, {12.0 * i + 6.0, 700.0}, {12.0 * i + 12.5, 420.0}}));
  s.thorough = true;
  const size_t bands = s.bands();
  CHECK(bands <= 4);
  const PaintEq was = *s.eq();
  const BrushMask m = maskOf({kBeat, 0.4, 0.6, -1.0}, {{239.0, 600.0}, {243.0, 500.0}});
  const BrushWindow w = strokesUnder(s.doc(), was, m).window;
  CHECK(w.to - w.from < 9 * kPpq);
  s.longest = 0.0;
  s.paint(m);
  MESSAGE("over a chain of 480 beats: " << s.longest << " ms, " << s.bands() << " bands (" << bands << " before)");
  const PaintEq is = *s.eq();
  for (const PaintBand& b : was.bands) {
    const auto now = std::find_if(is.bands.begin(), is.bands.end(), [&](const PaintBand& o) { return o.id == b.id; });
    REQUIRE(now != is.bands.end());
    // Every point of its lanes is there; the segment that goes into the window is cut there, so between two points it may round otherwise.
    for (const auto& [old, lane] : {std::pair{b.gain.lane, now->gain.lane}, std::pair{b.frequency.lane, now->frequency.lane}, std::pair{b.q.lane, now->q.lane}}) {
      if (!old) continue;
      REQUIRE(lane);
      for (const Breakpoint& p : old->points)
        if (p.tick < w.from || p.tick > w.to) CHECK(std::any_of(lane->points.begin(), lane->points.end(), [&](const Breakpoint& o) { return o.id == p.id && o.tick == p.tick && o.value == p.value; }));
    }
    for (double beat = -4.0; beat < 500.0; beat += 0.37) {
      const double tick = std::floor(kAt + beat * kBeat);
      if (tick >= static_cast<double>(w.from) && tick <= static_cast<double>(w.to)) continue;
      CAPTURE(beat);
      REQUIRE(std::fabs(now->gain.at(tick) - b.gain.at(tick)) < 1e-4);
      if (std::fabs(b.gain.at(tick)) < 0.01) continue;  // (its frequency may be on its way there)
      REQUIRE(now->frequency.at(tick) == doctest::Approx(b.frequency.at(tick)).epsilon(1e-5));
      REQUIRE(now->q.at(tick) == doctest::Approx(b.q.at(tick)).epsilon(1e-5));
    }
  }
  // Inside it is both; at the ends nothing jumps.
  const double mid = kAt + 241.0 * kBeat;
  double before = 0.0;
  for (const PaintBand& b : was.bands) before += bellDb(b.frequency.at(mid), b.q.at(mid), b.gain.at(mid), 548.0);
  CHECK(s.db(mid, 548.0) == doctest::Approx(before + m.db(mid, 548.0)).epsilon(0.06));
  for (const Ticks edge : {w.from, w.to})
    for (const double hz : {300.0, 500.0, 800.0}) CHECK(std::fabs(s.db(static_cast<double>(edge) - 1.0, hz) - s.db(static_cast<double>(edge) + 1.0, hz)) < 0.02);
}

// In the picture of a loop that goes round, the end of the one round and the beginning of the next lie side by side, 0 beats from the seam.
TEST_CASE("VS.16 eq brush: over a loop's seam, with a pen on either side, every place has one pass, and a second one when it comes back") {
  const double end = kAt + 8.0 * kBeat, length = 8.0 * kBeat, radius = 0.75 * kBeat;
  for (const double softness : {0.0, 1.0}) {
    CAPTURE(softness);
    BrushMask m({radius, 0.5, softness, -1.0});
    // As far as the ring reaches over the seam.
    const auto to = [&](double beat) {
      const double at = end + beat * kBeat;
      if (at < end + radius) m.moveTo(at, 1000.0, 0);
      if (at > end - radius) m.moveTo(at - length, 1000.0, 1);
    };
    for (double beat = -3.0; beat <= 3.0; beat += 0.03) to(beat);
    const auto check = [&](double db) {
      for (double beat = -2.0; beat < 0.0; beat += 0.05) CHECK(m.db(end + beat * kBeat, 1000.0) == doctest::Approx(db).epsilon(0.03));
      for (double beat = 0.0; beat < 2.0; beat += 0.05) CHECK(m.db(kAt + beat * kBeat, 1000.0) == doctest::Approx(db).epsilon(0.03));
      CHECK(m.most() == doctest::Approx(db).epsilon(0.03));
      CHECK(m.db(kAt + 4.0 * kBeat, 1000.0) == 0.0);
    };
    check(-1.0);
    // Back again, quick: in one move. (From beyond the ring each pen was gone.)
    m.lift(0);
    m.moveTo(end + radius, 1000.0, 0), m.moveTo(end - 3.0 * kBeat, 1000.0, 0);
    m.moveTo(kAt - radius, 1000.0, 1);
    check(-2.0);
  }
}

TEST_CASE("VS.16 eq brush: in a loop shorter than the brush a place that lies under two pens has what the nearer one gives") {
  const double length = 2.0 * kBeat, radius = 1.5 * kBeat;
  for (const double softness : {0.0, 1.0}) {
    CAPTURE(softness);
    const EqBrush brush{radius, 0.5, softness, -2.0};
    BrushMask both(brush), end(brush), beginning(brush);
    for (int i = -10; i <= 10; ++i) {  // (0.3 beats in all: less than what a pass forgets after)
      const double at = kAt + 0.015 * i * kBeat;
      both.moveTo(at + length, 1000.0, 0), both.moveTo(at, 1000.0, 1);
      end.moveTo(at + length, 1000.0), beginning.moveTo(at, 1000.0);
    }
    for (double beat = 0.0; beat < 2.0; beat += 0.05)
      for (const double hz : {700.0, 1000.0, 1300.0}) {
        const double tick = kAt + beat * kBeat;
        CAPTURE(beat);
        CHECK(both.db(tick, hz) == doctest::Approx(std::min(end.db(tick, hz), beginning.db(tick, hz))).epsilon(0.02).scale(1.0));
      }
    CHECK(end.db(kAt + kBeat, 1000.0) < -0.3);  // (there both of them do something)
    CHECK(beginning.db(kAt + kBeat, 1000.0) < -0.3);
  }
}

// ---- the ceiling ------------------------------------------------------------------------------------------------------------

namespace {

// The most that all strokes together boost and cut anywhere, dB: the static ones, and the dynamic ones at the most they do or at rest.
struct Loud {
  double up = 0.0, down = 0.0, tick = 0.0, hz = 0.0;
};
Loud loudOf(const PaintEq& eq) {
  std::vector<Ticks> at;
  for (const PaintBand& b : eq.bands)
    if (b.strokes)
      for (const PaintParam* p : {&b.gain, &b.frequency, &b.q})
        if (p->lane)
          for (const Breakpoint& x : p->lane->points) at.push_back(x.tick);
  if (at.empty()) return {};
  const auto [first, last] = std::minmax_element(at.begin(), at.end());
  const Ticks from = *first, to = *last;
  for (Ticks t = from; t < to; t += std::max<Ticks>(kPpq / 32, (to - from) / 4000)) at.push_back(t);
  std::sort(at.begin(), at.end());
  at.erase(std::unique(at.begin(), at.end()), at.end());
  Loud out;
  for (const Ticks t : at) {
    const auto tick = static_cast<double>(t);
    struct Bell {
      double hz, q, db;
      bool dynamic;
    };
    std::vector<Bell> bells;
    std::vector<double> rows;
    double ups = 0.0, downs = 0.0;
    for (const PaintBand& b : eq.bands)
      if (const double g = b.strokes && b.active ? b.gain.at(tick) : 0.0; g != 0.0) {
        bells.push_back({b.frequency.at(tick), b.q.at(tick), g, b.dynamic});
        rows.push_back(bells.back().hz);
        (g > 0.0 ? ups : downs) += std::fabs(g);
      }
    if (ups <= out.up && downs <= out.down) continue;
    for (int r = 0; r < kRows; ++r) rows.push_back(hzOf(r));
    for (const double hz : rows) {
      double always = 0.0, most = 0.0;
      for (const Bell& b : bells) (b.dynamic ? most : always) += bellDb(b.hz, b.q, b.db, hz);
      if (const double up = always + std::max(0.0, most); up > out.up) out.up = up, out.tick = tick, out.hz = hz;
      out.down = std::max(out.down, -always + std::max(0.0, -most));
    }
  }
  return out;
}
Loud loudOf(const Song& s) { return s.eq() ? loudOf(*s.eq()) : Loud{}; }

BrushMask line(double db, double from, double beats, double hz, double radiusBeats = 1.0, double radiusOct = 0.6) {
  return maskOf({radiusBeats * kBeat, radiusOct, 1.0, db}, {{from, hz}, {from + beats, hz}});
}
// Somebody takes hold of a stroke's loudest point in the lane and moves it to `db`.
void byHand(Song& s, const PaintedStroke& stroke, double db) {
  const std::optional<PaintEq> eq = s.eq();
  for (const PaintBand& b : eq->bands)
    if (b.id == stroke.parts.front().band) {
      const Breakpoint* top = nullptr;
      for (const Breakpoint& p : b.gain.lane->points)
        if (p.tick > stroke.from && p.tick < stroke.to && (top == nullptr || std::fabs(p.value - 0.5f) > std::fabs(top->value - 0.5f))) top = &p;
      REQUIRE(top != nullptr);
      s.step(ops::moveBreakpoints(s.doc(), s.track, b.gain.lane->id, std::vector{top->id}, 0, 0.5 + db / 48.0 - static_cast<double>(top->value)));
    }
}

}  // namespace

TEST_CASE("VS.16 ceiling: rubbed again and again in about one place, it is never more than 24.5 dB, nor a cut deeper than 36") {
  // Fourteen times to and fro over some beats with the first brush, each time a little elsewhere: some ten times what there may be. Where it is
  // all there already one fit of all that lies there is seldom good, and what goes on top has only so much room left.
  for (const double db : {1.0, 2.0, -2.0})
    for (const uint32_t seed : {1u, 6u}) {
      CAPTURE(db);
      CAPTURE(seed);
      std::mt19937 rng(seed);
      const auto any = [&](double a, double b) { return a + (b - a) * (static_cast<double>(rng()) / 4294967295.0); };
      Song s;
      s.thorough = false;
      double up = 0.0, down = 0.0;
      for (int k = 0; k < 14; ++k) {
        std::vector<std::pair<double, double>> way;
        const double beat = any(3.0, 5.0), oct = any(-0.4, 0.4), beats = any(2.0, 5.0);
        for (int i = 0; i < 8; ++i) {
          const double at = beat + (i % 2 == 0 ? 0.0 : beats) + any(-0.2, 0.2);
          way.push_back({at, 700.0 * std::exp2(oct + any(-0.15, 0.15))});
        }
        s.paint(maskOf({28.0 / 60.0 * kBeat, 28.0 / 60.0, 1.0, db}, way));
        const Loud l = loudOf(s);
        up = std::max(up, l.up), down = std::max(down, l.down);
      }
      MESSAGE(db << " dB a pass, " << seed << ": at most +" << up << " and -" << down << " dB, " << s.bands() << " bands, " << s.longest << " ms");
      CHECK((db > 0.0 ? up : down) > 22.0);
      CHECK(up <= kMostBoostDb);
      CHECK(down <= kMostCutDb);
      CHECK((db > 0.0 ? down : up) < 1.5);
      CHECK(s.bands() <= 20);
    }
}

TEST_CASE("VS.16 ceiling: static and dynamic strokes count together, a dynamic one at the most it does; a cut makes no room") {
  for (const bool dynamicFirst : {false, true}) {
    CAPTURE(dynamicFirst);
    Song s;
    s.paint(line(18.0, 2.0, 6.0, 800.0), dynamicFirst);
    s.paint(line(18.0, 4.0, 8.0, 800.0), !dynamicFirst);
    const Loud l = loudOf(s);
    CHECK(l.up <= kMostBoostDb);
    CHECK(l.up > 23.0);
    CHECK(s.db(kAt + 3.0 * kBeat, 800.0) == doctest::Approx(18.0).epsilon(0.03));   // what was there first …
    // … and what is beside it are as they were painted. (0.64 dB less: fitted with two bells at the most, as THE CEILING holds its middle down. It was 0.5
    // as long as this test handed the dynamic stroke what the static one had left over, which the tool never does.)
    CHECK(s.db(kAt + 11.0 * kBeat, 800.0) == doctest::Approx(18.0).epsilon(0.05));
    CHECK(s.db(kAt + 6.0 * kBeat, 800.0) == doctest::Approx(24.0).epsilon(0.03));
  }
  // A dynamic cut does nothing while it is quiet there: what lies over it is no louder for it.
  Song s;
  s.paint(line(-15.0, 2.0, 6.0, 800.0), true);
  for (int i = 0; i < 4; ++i) s.paint(line(12.0, 2.0, 6.0, 800.0));
  CHECK(loudOf(s).up <= kMostBoostDb);
  CHECK(loudOf(s).up > 23.0);
  // Cuts of both kinds: deeper than 24 dB, but not without end.
  Song c;
  for (int i = 0; i < 3; ++i) c.paint(line(-20.0, 2.0, 6.0, 800.0)), c.paint(line(-20.0, 2.0, 6.0, 800.0), true);
  CHECK(loudOf(c).down <= kMostCutDb);
  CHECK(loudOf(c).down > 34.0);
}

TEST_CASE("VS.16 ceiling: a stroke gets as strong as there is room for") {
  Song s;
  s.paint(line(14.0, 2.0, 6.0, 800.0));
  s.paint(line(3.0, 3.0, 4.0, 900.0), true);
  const auto dynamic = [&] {
    for (const PaintedStroke& k : s.strokes())
      if (k.threshold()) return k;
    return PaintedStroke{};
  };
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, dynamic(), 6.0));
  CHECK(dynamic().db() == doctest::Approx(6.0).epsilon(0.01));  // (there is room)
  const std::array<double, kRows> was = s.db(kAt + 2.0 * kBeat);
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, dynamic(), 24.0));
  const double got = dynamic().db();
  CHECK(got > 9.0);
  CHECK(got < 14.0);
  CHECK(loudOf(s).up <= kMostBoostDb);
  CHECK(loudOf(s).up > 24.0);
  CHECK(s.db(kAt + 2.0 * kBeat) == was);  // (the other one is as it was)
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, dynamic(), 24.0));
  CHECK(dynamic().db() == doctest::Approx(got).epsilon(0.01));
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, dynamic(), -24.0));  // (nothing cuts there)
  CHECK(dynamic().db() == doctest::Approx(-24.0).epsilon(0.001));
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, dynamic(), 24.0));  // turned round
  CHECK(dynamic().db() == doctest::Approx(got).epsilon(0.01));
}

TEST_CASE("VS.16 ceiling: a stroke that is moved onto another is weaker there, in the same undo step, and as it was elsewhere") {
  Song s;
  s.paint(line(16.0, 2.0, 4.0, 800.0));
  s.paint(line(16.0, 20.0, 12.0, 800.0));
  REQUIRE(s.strokes().size() == 2);
  const PaintedStroke moved = s.strokes()[1];
  bool weaker = true;
  s.step(ops::moveStroke(s.doc(), s.store.ids(), s.track, moved, static_cast<Ticks>(-4.0 * kBeat), 0.0, &weaker));
  CHECK_FALSE(weaker);  // (there is nobody)
  CHECK(s.strokes()[1].db() == doctest::Approx(moved.db()).epsilon(1e-6));
  s.step(ops::moveStroke(s.doc(), s.store.ids(), s.track, s.strokes()[1], static_cast<Ticks>(-12.0 * kBeat), 0.0, &weaker));  // (step: one undo step)
  CHECK(weaker);
  const Loud l = loudOf(s);
  CHECK(l.up <= kMostBoostDb);
  CHECK(l.up > 24.0);
  const std::vector<PaintedStroke> now = s.strokes();
  REQUIRE(now.size() == 2);  // (one piece)
  const PaintedStroke& first = now[0].to < now[1].to ? now[0] : now[1];
  const PaintedStroke& second = now[0].to < now[1].to ? now[1] : now[0];
  CHECK(strokeDb(*s.eq(), first, kAt + 5.0 * kBeat, 800.0) == doctest::Approx(16.0).epsilon(0.02));    // the one that was there: as it was
  CHECK(strokeDb(*s.eq(), second, kAt + 5.0 * kBeat, 800.0) == doctest::Approx(8.4).epsilon(0.05));
  CHECK(strokeDb(*s.eq(), second, kAt + 13.0 * kBeat, 800.0) == doctest::Approx(16.0).epsilon(0.02));  // beside it: as it was
  // It is still a stroke of the brush: painting on it adds to it.
  const size_t strokes = s.strokes().size();
  s.paint(line(-6.0, 11.0, 4.0, 800.0));
  CHECK(s.strokes().size() == strokes);
  CHECK(s.db(kAt + 13.0 * kBeat, 800.0) == doctest::Approx(10.0).epsilon(0.08));
}

TEST_CASE("VS.16 ceiling: a stroke that was set by hand stays as it is, beyond it as well: what is painted over it adds nothing then") {
  Song s;
  s.paint(line(6.0, 2.0, 8.0, 800.0));
  s.paint(line(6.0, 2.0, 8.0, 800.0), true);
  byHand(s, s.strokes()[0], 23.0), byHand(s, s.strokes()[1], 20.0);
  const PaintEq was = *s.eq();
  const Loud before = loudOf(was);
  REQUIRE(before.up > 30.0);
  const auto lanes = [&](const PaintEq& eq) {
    std::vector<std::vector<Breakpoint>> out;
    for (const PaintBand& b : was.bands)
      for (const PaintBand& now : eq.bands)
        if (now.id == b.id) out.push_back(now.gain.lane->points);
    return out;
  };
  for (const double db : {4.0, 12.0}) {
    s.paint(line(db, 1.0, 12.0, 700.0));
    CHECK(lanes(*s.eq()) == lanes(was));
    CHECK(loudOf(s).up <= before.up + 0.1);
  }
  CHECK(s.db(kAt + 12.5 * kBeat, 700.0) == doctest::Approx(16.0).epsilon(0.05));  // (where they are not it is painted)
  s.paint(line(-10.0, 2.0, 8.0, 800.0));  // a cut takes it down
  CHECK(s.db(before.tick, 800.0) < before.up - 8.0);
}

TEST_CASE("VS.16 ceiling: the user's own bands do not count") {
  Song s;
  s.paint(line(20.0, 2.0, 6.0, 800.0));
  ops::PaintBandEdit own;
  own.hz = 800.0, own.q = 1.0, own.gainDb = 15.0;
  s.step(ops::paintBands(s.doc(), s.store.ids(), s.track, std::array{own}, "a line"));
  s.paint(line(20.0, 14.0, 6.0, 800.0));
  CHECK(s.db(kAt + 17.0 * kBeat, 800.0) == doctest::Approx(35.0).epsilon(0.02));
  s.paint(line(4.0, 2.0, 6.0, 800.0));
  CHECK(s.db(kAt + 5.0 * kBeat, 800.0) == doctest::Approx(39.0).epsilon(0.02));
}

TEST_CASE("VS.16 ceiling: edits at random, boosts above all: never beyond it" * doctest::test_suite("slow")) {
  for (const uint32_t seed : {1u, 2u}) {
    CAPTURE(seed);
    std::mt19937 rng(seed);
    const auto any = [&](double a, double b) { return a + (b - a) * (static_cast<double>(rng()) / 4294967295.0); };
    Song s;
    s.thorough = false;
    double up = 0.0, down = 0.0, allowed = kMostBoostDb, allowedCut = kMostCutDb, fitted = 0.0, atOnce = 0.0;
    int painted = 0, moved = 0, turned = 0, hands = 0, weaker = 0;
    Loud was;
    for (int k = 0; k < 60; ++k) {
      CAPTURE(k);
      const std::vector<PaintedStroke> strokes = s.strokes();
      const double what = any(0.0, 1.0);
      auto t0 = std::chrono::steady_clock::now();
      bool hand = false;
      Loud others;
      const bool paints = strokes.empty() || what < 0.6;
      if (paints) {
        const double radius = any(0.15, 1.5);
        std::vector<std::pair<double, double>> way{{any(0.0, 16.0), 100.0 * std::exp2(any(0.0, 6.0))}};
        for (int i = 0; i < static_cast<int>(any(1.0, 10.0)); ++i)
          way.push_back({std::max(0.0, way.back().first + any(-6.0, 6.0)), std::clamp(way.back().second * std::exp2(any(-1.0, 1.0)), 30.0, 15000.0)});
        const double db = (any(0.0, 1.0) < 0.8 ? 1.0 : -1.0) * any(0.5, 12.0);
        const bool dynamic = any(0.0, 1.0) < 0.3;
        const BrushMask m = maskOf({radius * kBeat, radius * any(0.5, 1.5), any(0.0, 1.0), db}, way);
        if (StrokeFitJob(s.doc(), s.eq(), m, dynamic).room()) s.paint(m, dynamic), ++painted;
      } else {
        const PaintedStroke& one = strokes[static_cast<size_t>(any(0.0, 0.999) * static_cast<double>(strokes.size()))];
        if (one.endless) continue;
        // (What the others do without it: a cut that is moved away or made less uncovers it, and that stays as it is.)
        const auto without = ops::deleteStroke(s.doc(), s.store.ids(), s.track, one);
        REQUIRE(without.ok());
        const Snapshot before = s.store.current();
        s.step(without);
        others = loudOf(s);
        while (s.store.current() != before) REQUIRE(s.store.undo());
        t0 = std::chrono::steady_clock::now();
        if (what < 0.75) {
          bool less = false;
          const auto e = ops::moveStroke(s.doc(), s.store.ids(), s.track, one, static_cast<Ticks>(any(-8.0, 8.0) * kBeat), any(-1.5, 1.5), &less);
          if (e.ok()) s.step(e), ++moved, weaker += less ? 1 : 0;
        } else if (what < 0.9) {
          s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, one, (one.db() > 0.0) == (any(0.0, 1.0) < 0.9) ? 24.0 : -24.0)), ++turned;
        } else {
          byHand(s, one, any(-20.0, 24.0)), ++hands;
          hand = true;
        }
      }
      double& dearest = paints ? fitted : atOnce;  // (a fit is found a little at a time)
      dearest = std::max(dearest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      const Loud l = loudOf(s);
      allowed = std::max(allowed, hand ? l.up : others.up), allowedCut = std::max(allowedCut, hand ? l.down : others.down);  // (somebody may)
      if (!hand) {
        CHECK(l.up <= std::max(kMostBoostDb, std::max(was.up, others.up) + 0.1));  // (beyond it already, by hand: nothing gets louder)
        CHECK(l.down <= std::max(kMostCutDb, std::max(was.down, others.down) + 0.1));
      }
      up = std::max(up, l.up), down = std::max(down, l.down);
      was = l;
    }
    MESSAGE(seed << ": " << painted << " painted, " << moved << " moved (" << weaker << " weaker), " << turned << " made stronger, " << hands << " by hand; at most +" << up << " dB (by hand "
                 << allowed << "), -" << down << " dB, " << s.bands() << " bands, " << s.points() << " points; the longest fit " << fitted << " ms, the dearest of the other edits " << atOnce << " ms");
    CHECK(up <= allowed + 0.1);
    CHECK(down <= allowedCut + 0.1);
  }
}

TEST_CASE("VS.16 eq strokes: how many bands: a hundred strokes in one place, a hundred over a song") {
  std::mt19937 rng(12);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  for (int song = 0; song < 3; ++song) {
    Song s;
    s.thorough = false;
    Exact exact(-4.0, 13.0, 1200);
    for (int i = 0; i < 100; ++i) {
      const double beat = any(0.0, 6.0), oct = any(-0.7, 0.7);
      const BrushMask m = maskOf({kBeat, 0.5, 0.6, i % 4 == 3 ? 0.5 : -0.5}, {{beat, 500.0 * std::exp2(oct)}, {beat + any(-2.0, 2.0), 500.0 * std::exp2(oct + any(-0.3, 0.3))}});
      exact.add(m);
      s.paint(m);
    }
    const Exact::Off off = exact.off(s);
    MESSAGE("a hundred in one place: " << s.bands() << " bands, " << s.strokes().size() << " strokes, " << s.points() << " points, the longest " << s.longest << " ms; heard " << off.heard << " dB off, beyond "
                                       << off.beyond);
    CHECK(s.bands() <= 10);
    CHECK(s.points() < 4000);
    CHECK(off.heard < 1.0);
    CHECK(off.beyond < 1.0);
  }
  {
    Song s;
    s.thorough = false;
    for (int i = 0; i < 100; ++i) {
      const double beat = any(0.0, 400.0), oct = any(1.0, 8.0);
      s.paint(maskOf({kBeat, 0.5, 0.6, -1.0}, {{beat, 20.0 * std::exp2(oct)}, {beat + any(-4.0, 4.0), 20.0 * std::exp2(oct + any(-0.5, 0.5))}}));
    }
    MESSAGE("a hundred over a song: " << s.bands() << " bands, " << s.strokes().size() << " strokes, " << s.points() << " points, the longest " << s.longest << " ms");
    CHECK(s.bands() <= 10);
  }
}

TEST_CASE("VS.16 eq strokes: a band that is something else now is never taken over; what only touches stays by itself") {
  const std::vector<std::pair<double, double>> way{{0.0, 500.0}, {6.0, 500.0}};
  const EqBrush b{kBeat, 0.5, 0.6, -3.0};
  // Changed on the EQ's panel: another type, more stages.
  for (const int what : {0, 1}) {
    CAPTURE(what);
    Song s;
    s.paint(maskOf(b, way));
    const DeviceId band = s.eq()->bands.at(0).id;
    s.step(what == 0 ? ops::setBandType(s.doc(), band, 2) : ops::setBandStages(s.doc(), band, 2));
    const PaintEq was = *s.eq();
    s.paint(maskOf(b, way));
    REQUIRE(s.bands() == 2);
    CHECK(s.eq()->bands[0] == was.bands[0]);
  }
  // One of the other kind.
  {
    Song s;
    s.paint(maskOf(b, way), true, -40.0);
    const PaintEq was = *s.eq();
    s.paint(maskOf(b, way));
    REQUIRE(s.bands() == 2);
    const PaintEq is = *s.eq();
    const auto b0 = std::find_if(is.bands.begin(), is.bands.end(), [&](const PaintBand& x) { return x.id == was.bands[0].id; });  // (they go by frequency, which is about the same)
    REQUIRE(b0 != is.bands.end());
    CHECK(*b0 == was.bands[0]);
    CHECK(s.strokes().size() == 2);
  }
  // Two octaves beside it; right after it.
  {
    Song s;
    s.paint(maskOf(b, way));
    const PaintEq was = *s.eq();
    s.paint(maskOf(b, {{0.5, 2000.0}, {6.5, 2000.0}}));  // (not at the very same time: that would be one of two bands)
    CHECK(s.eq()->bands[0] == was.bands[0]);
    CHECK(s.strokes().size() == 2);
    s.paint(maskOf(b, {{8.5, 500.0}, {12.0, 500.0}}));
    CHECK(s.strokes().size() == 3);
  }
}

TEST_CASE("VS.16 eq strokes: what somebody set by hand is never written anew; a stroke over it goes on top") {
  const EqBrush b{kBeat, 0.5, 0.6, -3.0};
  const std::vector<std::pair<double, double>> way{{0.0, 400.0}, {4.0, 700.0}, {8.0, 500.0}};
  // A stroke with lanes on Gain and Frequency, and one later in the same band.
  const auto song = [&](Song& s) {
    s.paint(maskOf(b, way));
    s.paint(maskOf(b, {{20.0, 600.0}, {24.0, 450.0}}));
    REQUIRE(s.bands() == 1);
    REQUIRE(s.strokes().size() == 2);
    REQUIRE(s.eq()->bands[0].frequency.lane);
  };
  enum { GainPoint, FrequencyPoint, Bent, NewPoint, QKnob };
  for (const int what : {GainPoint, FrequencyPoint, Bent, NewPoint, QKnob}) {
    CAPTURE(what);
    Song s;
    song(s);
    const PaintBand band = s.eq()->bands[0];
    if (what == QKnob && band.q.lane) continue;
    const AutomationLane& lane = what == FrequencyPoint ? *band.frequency.lane : *band.gain.lane;
    const auto inside = std::find_if(lane.points.begin(), lane.points.end(), [&](const Breakpoint& p) { return static_cast<double>(p.tick) > kAt - 0.9 * kBeat; });
    REQUIRE(static_cast<double>(inside->tick) < kAt + 8.0 * kBeat);
    switch (what) {
      case GainPoint:
      case FrequencyPoint: s.step(ops::moveBreakpoints(s.doc(), s.track, lane.id, std::vector{inside->id}, 0, 0.01)); break;
      case Bent: s.step(ops::setSegmentCurve(s.doc(), s.track, lane.id, inside->id, 0.4f)); break;
      case NewPoint: s.step(ops::addBreakpoint(s.doc(), s.store.ids(), s.track, lane.id, inside->tick + kPpq / 3, 0.47)); break;
      case QKnob: s.step(ops::setDeviceParam(s.doc(), band.q.block, std::string(kValueParam), band.q.position + 0.05)); break;
    }
    REQUIRE(s.bands() == 1);
    const PaintBand set = s.eq()->bands[0];
    // Over all of it, over its middle and over its end: twice there, and the second adds to the first.
    for (const auto& over : {way, {{3.0, 600.0}, {5.0, 600.0}}, {{7.0, 500.0}, {12.0, 500.0}}}) {
      const PaintEq was = *s.eq();
      const Snapshot before = s.store.current();
      const double at = kAt + (0.5 * (over.front().first + over.back().first) + 0.3) * kBeat, hz = over[over.size() / 2].second;
      const double there = s.db(at, hz);
      for (int k = 0; k < 2; ++k) s.paint(maskOf(b, over));
      REQUIRE(s.bands() == 2);
      CHECK(s.eq()->bands[0] == set);
      CHECK(s.db(at, hz) == doctest::Approx(there + 2.0 * maskOf(b, over).db(at, hz)).epsilon(0.08));
      while (s.store.current() != before) REQUIRE(s.store.undo());
      CHECK(*s.eq() == was);
    }
    // The other one of the band is still as painted.
    s.paint(maskOf(b, {{20.0, 600.0}, {24.0, 450.0}}));
    CHECK(s.bands() == (what == QKnob ? 2 : 1));
    // Undone, it is the brush's again, with what it left over.
    while (!(s.eq()->bands[0] == band)) REQUIRE(s.store.undo());
    s.paint(maskOf(b, way));
    CHECK(s.bands() == 1);
    CHECK(s.db(kAt + 4.0 * kBeat, 700.0) == doctest::Approx(-6.0).epsilon(0.08));
  }
  // An edit in the strip is one of the brush: moved, made stronger, saved and loaded it still takes more paint. Not when a hand was in it before.
  for (const bool hand : {false, true}) {
    CAPTURE(hand);
    Song s;
    song(s);
    if (hand) {
      const AutomationLane& lane = *s.eq()->bands[0].gain.lane;
      const auto inside = std::find_if(lane.points.begin(), lane.points.end(), [&](const Breakpoint& p) { return static_cast<double>(p.tick) > kAt - 0.9 * kBeat; });
      s.step(ops::moveBreakpoints(s.doc(), s.track, lane.id, std::vector{inside->id}, 0, 0.01));
    }
    s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, s.strokes()[0], -5.0));
    s.step(ops::moveStroke(s.doc(), s.store.ids(), s.track, s.strokes()[0], 2 * kPpq, 0.5));
    const auto text = serializeProject(s.doc());
    REQUIRE(text.ok());
    const auto back = parseProject(*text);
    REQUIRE(back.ok());
    std::vector<std::pair<double, double>> moved = way;
    for (auto& [beat, hz] : moved) beat += 2.0, hz *= std::sqrt(2.0);
    CHECK(strokesUnder(*back->project, *paintEq(*back->project, s.track), maskOf(b, moved)).bells.size() == (hand ? 0 : 1));
    s.paint(maskOf(b, moved));
    CHECK(s.bands() == (hand ? 2 : 1));
  }
  // One mark a stroke, none of what is not there any more; a mark is nothing that is compiled.
  Song s;
  song(s);
  for (int i = 0; i < 5; ++i) s.paint(maskOf({kBeat, 0.5, 0.6, -0.5}, way));
  const auto marks = [&] {
    const Device& d = *findDevice(s.doc(), s.eq()->bands[0].id).device;
    return std::count_if(d.settings.begin(), d.settings.end(), [](const DeviceValue& v) { return strokeMarkSetting(v.name); });
  };
  CHECK(marks() == 2);
  s.step(ops::deleteStroke(s.doc(), s.store.ids(), s.track, s.strokes()[1]));
  CHECK(marks() == 1);
  uint32_t flags = 0;
  (void)s.store.subscribe([&](const StoreEvent& e) { flags |= e.changes.flags; });
  s.paint(maskOf({kBeat, 0.5, 0.6, -0.5}, way));
  CHECK((flags & kChangeStructural) == 0);
  CHECK(marks() == 1);
}

TEST_CASE("VS.16 eq brush: what cannot wait is found at once, however much was painted, and is not far off") {
  std::mt19937 rng(6);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  for (const int what : {0, 1, 2}) {  // a line; a scribble over a picture of eight octaves; one over a whole song
    CAPTURE(what);
    Song s;
    for (int i = 0; i < 4; ++i) s.paint(maskOf({kBeat, 0.5, 0.6, -2.0}, {{4.0 * i, 300.0 * (i + 1)}, {4.0 * i + 6.0, 500.0 * (i + 1)}}));
    std::vector<std::pair<double, double>> way{{0.0, 500.0}};
    for (int i = 1; i <= (what == 0 ? 1 : 40); ++i) way.push_back({what == 2 ? 10.0 * i : any(0.0, 60.0), what == 0 ? 500.0 : 40.0 * std::exp2(any(0.0, 8.0))});
    const BrushMask m = maskOf({kBeat, 0.5, 0.6, -1.0}, way);
    const std::optional<PaintEq> is = s.eq();
    double least = 1e9;
    BrushFit f;
    StrokesUnder under;
    for (int i = 0; i < 3; ++i) {
      const auto t0 = std::chrono::steady_clock::now();
      StrokeFitJob job(s.doc(), is, m, false, s.rest, 1);
      REQUIRE(job.step(std::numeric_limits<double>::infinity()));
      f = job.take(), under = job.under();
      least = std::min(least, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    Exact exact(-3.0, what == 2 ? 404.0 : 64.0, 300);
    exact.add(s), exact.add(m);
    s.step(ops::paintStroke(s.doc(), s.store.ids(), s.track, f, {}, under));
    const Exact::Off off = exact.off(s);
    MESSAGE("at once, " << what << ": " << least << " ms (" << m.slices() << " slices); heard " << off.heard << " dB off, typically " << off.typical << ", beyond " << off.beyond << "; " << f.tracks.size() << " tracks");
#if PQ_OPTIMIZED
    CHECK(least < 40.0);  // (a time, for a quiet PC: the slowest is 19 ms there; at idle priority beside two builds it was 40.08)
#endif
    CHECK(off.beyond < 1.0);
    CHECK(off.typical < 0.5 * std::fabs(m.most()));
  }
}

TEST_CASE("VS.16 eq strokes: where one fit of it all is not good, what is there stays as it is and the new paint lies on top") {
  for (const bool longer : {false, true})  // what it lies over ends within the new one; or goes on beyond it
    for (const bool dynamic : {false, true}) {
      CAPTURE(longer);
      CAPTURE(dynamic);
      Song s;
      s.paint(maskOf({kBeat, 0.5, 0.6, -6.0}, {{longer ? -30.0 : 2.0, 500.0}, {longer ? 30.0 : 5.0, 500.0}}), dynamic, -42.0);
      const std::vector<PaintedStroke> was = s.strokes();
      REQUIRE(was.size() == 1);
      const BrushMask m = maskOf({kBeat, 0.5, 0.6, -4.0}, {{0.0, 500.0}, {4.0, 500.0}, {8.0, longer ? 4000.0 : 500.0}});
      const StrokesUnder under = strokesUnder(s.doc(), *s.eq(), m, dynamic);
      REQUIRE(under.bells.size() == 1);
      // Without a new band it cannot be done over the old one: there is none, or one bell in two places at once.
      const BrushFit poor = fitBrush(m, {.maxBands = 0, .window = under.window}, under.bells, s.rest);
      CHECK(poor.poor);
      CHECK(poor.heardDb > 2.0);
      StrokesUnder none;
      none.window = brushWindow(m), none.there = under.there;
      const BrushFit f = fitBrush(m, {.window = none.window}, {}, s.rest);
      CHECK_FALSE(f.poor);
      CHECK(f.heardDb < 1.0);
      for (const BrushTrack& t : f.tracks) CHECK_FALSE(t.band.valid());
      Exact exact(longer ? -32.0 : -3.0, longer ? 32.0 : 12.0, 200);
      exact.add(s), exact.add(m);
      s.step(ops::paintStroke(s.doc(), s.store.ids(), s.track, f, dynamic ? std::vector<double>(f.tracks.size(), -20.0) : std::vector<double>{}, none));
      CHECK(exact.off(s).heard < 1.0);
      const std::vector<PaintedStroke> now = s.strokes();
      CHECK(std::any_of(now.begin(), now.end(), [&](const PaintedStroke& o) { return o.same(was.front()) && o.parts == was.front().parts; }));  // (still to be added to)
      CHECK(strokesUnder(s.doc(), *s.eq(), m, dynamic).bells.size() >= 2);
      // The threshold of what sounded there first, in the new bell too.
      const PaintEq is = *s.eq();
      if (dynamic && !longer)
        for (const PaintBand& b : is.bands)
          if (std::fabs(std::log2(b.frequency.at(kAt + 3.0 * kBeat) / 500.0)) < 0.3 && std::fabs(b.gain.at(kAt + 3.0 * kBeat)) > 2.0) CHECK(b.threshold.at(kAt + 3.0 * kBeat) == doctest::Approx(-42.0).epsilon(0.01));
    }
}

// What a fit is off by is made good by the next stroke there: there, not wherever it is at that time.
TEST_CASE("VS.16 eq strokes: a stroke makes good what others left over where it is painted itself, and leaves the rest for one that comes there") {
  const std::vector<std::pair<double, double>> wild{{0.0, 150.0}, {2.0, 2500.0}, {3.0, 200.0}, {5.0, 3000.0}, {6.0, 120.0}, {9.0, 1500.0}, {10.0, 300.0}, {12.0, 2000.0}};
  double heard[2] = {};
  for (const bool above : {false, true}) {
    CAPTURE(above);
    Song s;
    Exact exact(-2.0, 14.0, 300);
    const auto paint = [&](const BrushMask& m) {
      exact.add(m);
      return s.paint(m);
    };
    const BrushFit first = paint(maskOf({kBeat, 0.4, 0.6, -6.0}, wild));
    if (above) {
      const size_t bands = s.bands();
      const BrushFit f = paint(maskOf({kBeat, 0.2, 0.6, -1.0}, {{1.0, 12000.0}, {11.0, 12000.0}}));
      double elsewhere = 0.0;
      for (int i = 0; i <= 200; ++i)
        for (double hz = 40.0; hz < 5000.0; hz *= 1.06) elsewhere = std::max(elsewhere, std::fabs(f.db(kAt + 0.06 * i * kBeat, hz)));
      MESSAGE("the first left " << first.heardDb << " dB to hear; the one at 12 kHz: " << f.tracks.size() << " bells, elsewhere " << elsewhere << " dB");
      CHECK(first.heardDb > 0.5);  // (there is something)
      CHECK(elsewhere < 0.15);
      CHECK(f.tracks.size() == 1);
      CHECK(s.bands() == bands + 1);
      CHECK(s.db(kAt + 6.0 * kBeat, 12000.0) == doctest::Approx(-1.0).epsilon(0.15));
    }
    for (int i = 0; i < 2; ++i) paint(maskOf({kBeat, 0.4, 0.6, -1.0}, wild));
    const Exact::Off off = exact.off(s);
    heard[above ? 1 : 0] = off.heard;
    MESSAGE((above ? std::string("with") : std::string("without")) << " it: two more of 1 dB on the first one's way: off by " << off.worst << " at the worst place, heard " << off.heard << ", " << s.bands() << " bands");
  }
  CHECK(heard[1] < heard[0] + 0.35);
}

TEST_CASE("VS.16 eq strokes: twenty strokes in one place, with others elsewhere at the same time between them, add up as well as without") {
  double heard[2] = {};
  for (const bool others : {false, true}) {
    CAPTURE(others);
    Song s;
    s.thorough = false;
    Exact exact(-2.0, 14.0, 300);
    const auto paint = [&](const BrushMask& m) { exact.add(m), s.paint(m); };
    for (int i = 0; i < 20; ++i) {
      paint(maskOf({kBeat, 0.4, 0.6, -0.5}, {{0.0, 200.0}, {6.0, 500.0}, {12.0, 150.0}}));
      if (others) paint(maskOf({kBeat, 0.2, 0.6, i % 2 == 0 ? -1.0 : 1.0}, {{1.0, 12000.0}, {11.0, 12000.0}}));  // (up and down: no more than 1 dB there)
    }
    const Exact::Off off = exact.off(s);
    heard[others ? 1 : 0] = off.heard;
    MESSAGE((others ? std::string("with") : std::string("without")) << " others: off by " << off.worst << " at the worst place, heard " << off.heard << ", " << s.bands() << " bands");
    CHECK(off.heard < 0.7);
  }
  CHECK(heard[1] < heard[0] + 0.2);
}

TEST_CASE("VS.16 eq strokes: made as weak as can be, a stroke of several bells is one stroke still, and as it was when it is as strong again") {
  Song s;
  // (Its second bell does nothing until the end.)
  s.paint(maskOf({kBeat, 0.4, 0.6, -12.0}, {{0.0, 200.0}, {12.0, 200.0}, {11.0, 5000.0}, {14.0, 5000.0}}));
  REQUIRE(s.strokes().size() == 1);
  const PaintedStroke was = s.strokes()[0];
  REQUIRE(was.parts.size() > 1);
  std::vector<std::array<double, kRows>> before;
  for (int i = 0; i < 60; ++i) before.push_back(s.db(kAt + (0.25 * i - 1.0) * kBeat));
  for (const double db : {-5.0, -1.0, -0.1, -3.0, 6.0, 0.02, was.db()}) {
    CAPTURE(db);
    REQUIRE(s.strokes().size() == 1);
    s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, s.strokes()[0], db));
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.strokes()[0].same(was));
    CHECK(s.strokes()[0].db() == doctest::Approx(db).epsilon(0.002));
  }
  double off = 0.0;
  for (size_t i = 0; i < before.size(); ++i) {
    const std::array<double, kRows> is = s.db(kAt + (0.25 * static_cast<double>(i) - 1.0) * kBeat);
    for (size_t r = 0; r < kRows; ++r) off = std::max(off, std::fabs(is[r] - before[i][r]));
  }
  CHECK(off < 0.02);
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, s.strokes()[0], -0.01));  // no more: gone
  CHECK(s.strokes().empty());
  CHECK(s.bands() == 0);
}

TEST_CASE("VS.16 ceiling: a cut turned round where there is no room for a boost goes, its band with it") {
  Song s;
  s.paint(line(6.0, 2.0, 8.0, 800.0));
  s.paint(line(6.0, 2.0, 8.0, 800.0), true);
  byHand(s, s.strokes()[0], 23.0), byHand(s, s.strokes()[1], 20.0);  // (43 dB: the next one is a stroke of its own)
  const size_t strokes = s.strokes().size(), bands = s.bands();
  s.paint(line(-6.0, 3.0, 4.0, 800.0));
  const auto cut = [&] {
    std::optional<PaintedStroke> out;
    for (const PaintedStroke& k : s.strokes())
      if (k.db() < 0.0) out = k;
    return out;
  };
  REQUIRE(cut().has_value());
  REQUIRE(s.strokes().size() == strokes + 1);
  REQUIRE(s.bands() == bands + 1);
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, *cut(), 6.0));
  CHECK(s.strokes().size() == strokes);
  CHECK(s.bands() == bands);
}

TEST_CASE("VS.16 eq strokes: each pass of a dynamic one adds to the most it does; its threshold stays that of the first") {
  const std::vector<std::pair<double, double>> way{{0.0, 500.0}, {6.0, 500.0}};
  Song s;
  s.paint(maskOf({kBeat, 0.5, 0.6, -2.0}, way), true, -42.0);
  for (int i = 1; i < 4; ++i) s.paint(maskOf({kBeat, 0.5, 0.6, -2.0}, {{0.1 * i, 500.0}, {6.0, 505.0}}), true, -20.0);
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].db() == doctest::Approx(-8.0).epsilon(0.05));
  REQUIRE(s.strokes()[0].threshold().has_value());
  CHECK(*s.strokes()[0].threshold() == doctest::Approx(-42.0).epsilon(0.01));
  CHECK(s.bands() == 1);
  // Over its end and on: the band goes on, with its threshold.
  s.paint(maskOf({kBeat, 0.5, 0.6, -2.0}, {{5.0, 500.0}, {12.0, 500.0}}), true, -20.0);
  const PaintEq eq = *s.eq();
  for (const double beat : {2.0, 6.0, 10.0}) {
    double most = 0.0, threshold = 0.0;
    for (const PaintBand& b : eq.bands)
      if (const double g = std::fabs(b.gain.at(kAt + beat * kBeat)); g > most) most = g, threshold = b.threshold.at(kAt + beat * kBeat);
    CAPTURE(beat);
    CHECK(most > 1.5);
    CHECK(threshold == doctest::Approx(-42.0).epsilon(0.01));
  }
  // Somewhere else: its own.
  s.paint(maskOf({kBeat, 0.5, 0.6, -2.0}, {{0.0, 4000.0}, {4.0, 4000.0}}), true, -20.0);
  const std::vector<PaintedStroke> two = s.strokes();
  REQUIRE(two.size() == 2);
  CHECK(std::count_if(two.begin(), two.end(), [](const PaintedStroke& k) { return std::fabs(*k.threshold() + 20.0) < 0.2; }) == 1);
}

// VS.20b: the copies of an EQ take its strokes along. Their marks too: what is painted on a copy adds to what the copy has.
TEST_CASE("VS.16 eq strokes: painted on a copy of a stroke, it adds to the copy") {
  Song s;
  const EqBrush brush{kBeat, 1.0, 1.0, -2.0};
  const BrushMask first = maskOf(brush, {{0.0, 300.0}, {6.0, 900.0}});
  s.paint(first);
  s.paint(maskOf({kBeat, 0.8, 1.0, 3.0}, {{12.0, 4000.0}, {16.0, 4000.0}}), true);
  const DeviceId eq = s.eq()->id;
  // Over both strokes of the EQ `on`, as the tool does it.
  const auto painted = [&](PaintTarget on) {
    for (const bool dynamic : {false, true}) {
      const auto is = [&] {
        for (const PaintEq& e : paintEqs(s.doc(), on.track))
          if (e.id == on.eq) return e;
        FAIL("no such EQ");
        return PaintEq{};
      };
      const PaintEq before = is();
      const BrushMask m = dynamic ? maskOf({kBeat, 0.8, 1.0, 3.0}, {{12.0, 4000.0}, {16.0, 4000.0}}) : first;
      StrokeFitJob job(s.doc(), before, m, dynamic, {});
      REQUIRE(job.room());
      REQUIRE(job.step(std::numeric_limits<double>::infinity()));
      const BrushFit f = job.take();
      s.step(ops::paintStroke(s.doc(), s.store.ids(), on, f, dynamic ? std::vector<double>(f.tracks.size(), -30.0) : std::vector<double>{}, job.under()));
      const PaintEq after = is();
      CHECK(after.bands.size() == before.bands.size());  // (none on top)
      const std::vector<PaintedStroke> strokes = paintedStrokes(after);
      REQUIRE(strokes.size() == 2);
      CHECK(strokes[dynamic ? 1 : 0].db() == doctest::Approx(dynamic ? 6.0 : -4.0).epsilon(0.04));
      if (dynamic) CHECK(strokes[1].threshold().value_or(0.0) == doctest::Approx(-30.0).epsilon(0.01));
    }
  };
  const DeviceId one[] = {eq};
  const PaintEq original = *s.eq();
  SUBCASE("Duplicate") {
    const DeviceId copy = s.step(ops::duplicateDevices(s.doc(), s.store.ids(), one)).devices.at(0);
    painted({s.track, copy});
    for (const PaintEq& e : paintEqs(s.doc(), s.track))
      if (e.id == eq) CHECK(e.bands == original.bands);  // (its place in the chain is another: what follows it answers to the sound)
    painted({s.track, eq});  // … and on the first one it still does too
  }
  SUBCASE("copied to another track, and a copy of the copy") {
    const pq::Result<DeviceSet> set = ops::copyDevices(s.doc(), one);
    REQUIRE(set.ok());
    const TrackId b = s.step(ops::createTrack(s.doc(), s.store.ids(), TrackKind::Audio, {}, "B")).tracks.at(0);
    const DeviceId copy = s.step(ops::pasteDevices(s.doc(), s.store.ids(), b, *set)).devices.at(0);
    const DeviceId from[] = {copy};
    const DeviceId again = s.step(ops::duplicateDevices(s.doc(), s.store.ids(), from)).devices.at(0);
    painted({b, copy});
    painted({b, again});
  }
  SUBCASE("split to L/R, where nothing is painted, and back") {
    s.step(ops::setEqMode(s.doc(), s.store.ids(), eq, EqMode::LeftRight));
    CHECK_FALSE(paintRefusal(s.doc(), {s.track, eq}).empty());
    for (const uint32_t side : {0u, 1u}) {
      const std::optional<PaintEq> half = paintEqSide(s.doc(), eq, side);
      REQUIRE(half.has_value());
      CHECK(paintedStrokes(*half).size() == 2);
    }
    s.step(ops::setEqMode(s.doc(), s.store.ids(), eq, EqMode::Stereo));
    painted({s.track, eq});
  }
}

TEST_CASE("VS.16 eq strokes: with all bands taken a stroke still adds to the one it lies over") {
  Song s;
  s.paint(maskOf({kBeat, 0.5, 0.6, -2.0}, {{0.0, 500.0}, {6.0, 500.0}}));
  std::vector<ops::PaintBandEdit> lines(kMaxBandsPerChain - 1);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = 0.5;
  const EqBrush b{kBeat, 0.5, 0.6, -2.0};
  const double lined = [&] {
    s.step(ops::paintBands(s.doc(), s.store.ids(), s.track, lines, "EQ Lines"));
    return s.db(kAt + 3.0 * kBeat, 500.0) + 2.0;
  }();
  const Ticks from = static_cast<Ticks>(kAt), to = static_cast<Ticks>(kAt + 5.0 * kBeat);
  CHECK(strokeRoom(s.eq(), from, to) == 0);
  CHECK(strokesToAddTo(s.doc(), *s.eq(), from, to));
  CHECK_FALSE(strokesToAddTo(s.doc(), *s.eq(), from, to, true));
  s.paint(maskOf(b, {{0.0, 500.0}, {6.0, 500.0}}));             // all of it
  s.paint(maskOf(b, {{2.0, 500.0}, {4.0, 500.0}}));             // its middle
  CHECK(s.bands() == kMaxBandsPerChain);
  CHECK(s.db(kAt + 3.0 * kBeat, 500.0) == doctest::Approx(lined - 6.0).epsilon(0.05));
  CHECK(s.db(kAt + 0.2 * kBeat, 500.0) == doctest::Approx(lined - 4.0).epsilon(0.06));
}

TEST_CASE("VS.16 eq brush: found a little at a time over other strokes it is the same as at once") {
  Song s;
  for (const double hz : {300.0, 900.0}) s.paint(maskOf({kBeat, 0.5, 0.6, -4.0}, {{0.0, hz}, {9.0, 1.4 * hz}}));
  const BrushMask m = maskOf({kBeat, 0.5, 0.6, -2.0}, {{4.0, 250.0}, {6.0, 1500.0}, {12.0, 300.0}});
  const StrokesUnder under = strokesUnder(s.doc(), *s.eq(), m);
  REQUIRE(under.bells.size() == 2);
  REQUIRE_FALSE(s.rest.empty());
  const BrushFit once = fitBrush(m, {.window = under.window}, under.bells, s.rest);
  BrushFitJob job(m, {.window = under.window}, under.bells, s.rest);
  int turns = 1;
  while (!job.step(0.0)) ++turns;
  CHECK(turns > 20);
  const BrushFit slowly = job.take();
  REQUIRE(slowly.tracks.size() == once.tracks.size());
  for (size_t i = 0; i < once.tracks.size(); ++i) {
    CHECK(slowly.tracks[i].gain == once.tracks[i].gain);
    CHECK(slowly.tracks[i].frequency == once.tracks[i].frequency);
    CHECK(slowly.tracks[i].q == once.tracks[i].q);
    CHECK(slowly.tracks[i].band == once.tracks[i].band);
  }
}
