// VS.5 (docs/plans/VS.md "EQ: brush mode"; pq/document/eq_brush.h, edit_eq_brush.h): brush strokes on the paint EQ.
//   the brush    Q ↔ height: half of the dB are left where the brush is half as strong, at any gain
//   exact cases  one soft dab: one band, frequency and Q one value, the gain a raised cosine 0 → −D → 0; scrubbing to and fro:
//                the same without wobble, all its passes together (VS.16; test_eq_brush_over.cpp); a diagonal: one gliding band; two
//                lobes: two bands
//   any shape    the EQ's real response (svf_design at 48 kHz) against what was painted: a table of shapes, ugly ones too, with
//                the bands each may take (they are scarce), and the error: what one hears of it, the worst place, the typical one
//   the lanes    one undo step per stroke, undone exactly, saved and loaded; strokes share a band when they do not meet; read
//                back, moved, scaled, removed; the 33rd band refused; hundreds of dabs over a song on one EQ
//   whose bands  the user's own are never read as strokes, used, changed or removed, whatever automation they have; the brush's
//                are known again after undo, copy and paste and an edit on the EQ's panel
//   by hand      a lane across 0 dB, one without an end, no Frequency lane, a band that is off or another type
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <numbers>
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
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/model.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/svf_design.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);
constexpr double kAt = 40.0 * kBeat;  // where the strokes are

double onLane(const std::vector<Breakpoint>& p, double tick) { return pq::evalAutomation(std::span<const Breakpoint>(p), tick); }

// A bell of the EQ as it runs.
double realBell(double hz, double q, double db, double atHz) {
  pq::dsp::SvfParams p;
  p.mode = pq::dsp::SvfMode::Bell;
  p.cutoffHz = hz, p.q = q, p.gainDb = db;
  return 20.0 * std::log10(std::abs(pq::dsp::svfResponse(p, 2.0 * std::numbers::pi * atHz / 48000.0)));
}
double realDb(const BrushFit& f, double tick, double hz) {
  if (tick < static_cast<double>(f.from) || tick > static_cast<double>(f.to)) return 0.0;
  double db = 0.0;
  for (const BrushTrack& t : f.tracks)
    db += realBell(paintUnits(BandRole::Frequency, onLane(t.frequency, tick)), paintUnits(BandRole::Q, onLane(t.q, tick)),
                   paintUnits(BandRole::Gain, onLane(t.gain, tick)), hz);
  return db;
}
double realDb(const PaintEq& eq, double tick, double hz) {
  double db = 0.0;
  for (const PaintBand& b : eq.bands) db += realBell(b.frequency.at(tick), b.q.at(tick), b.gain.at(tick), hz);
  return db;
}

using Way = std::vector<std::pair<double, double>>;  // beats from kAt, Hz
void along(BrushMask& m, const Way& w, int steps = 12) {
  m.moveTo(kAt + w[0].first * kBeat, w[0].second);
  for (size_t i = 1; i < w.size(); ++i)
    for (int k = 1; k <= steps; ++k) {
      const double s = static_cast<double>(k) / steps;
      m.moveTo(kAt + (w[i - 1].first + (w[i].first - w[i - 1].first) * s) * kBeat, w[i - 1].second * std::pow(w[i].second / w[i - 1].second, s));
    }
}
Way scrub() {  // seven times to and fro around 300 Hz, by hand: never quite the same way
  const double jitter[14] = {-0.05, 0.08, 0.14, -0.11, 0.02, 0.1, -0.13, 0.04, -0.02, 0.12, -0.08, 0.0, 0.06, -0.1};
  Way w;
  for (int i = 0; i < 14; ++i) w.push_back({(i % 2 != 0 ? 3.0 : -3.0) * (1.0 + jitter[13 - i]), 300.0 * std::exp2(jitter[i])});
  return w;
}
constexpr EqBrush kSoft{kBeat, 1.0, 1.0, -3.0980391997148633};  // × 0.7, one beat and one octave each way

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() { track = step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  // One undo step that undoes exactly, and whose document saves and loads as itself.
  ops::Edit step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE_FALSE(e->empty());
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    const auto text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    const auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  ops::Edit paint(const EqBrush& b, const Way& w) {
    BrushMask m(b);
    along(m, w);
    return step(ops::paintStroke(doc(), store.ids(), track, fitBrush(m)));
  }
  PaintEq eq() const {
    std::optional<PaintEq> e = paintEq(doc(), track);
    REQUIRE(e.has_value());
    return *e;
  }
  std::vector<PaintedStroke> strokes() const { return paintedStrokes(eq()); }
  // The gain lane of a band.
  LanePtr gain(DeviceId band) const {
    for (const PaintBand& b : eq().bands)
      if (b.id == band) return b.gain.lane;
    return nullptr;
  }
};

}  // namespace

TEST_CASE("VS.5 eq brush: height and Q") {
  // Half of the dB, where the brush is at half: as painted, and as the EQ plays it, at every gain.
  for (const double octaves : {0.1, 0.5, 1.0, 2.5})
    for (const double db : {-24.0, -3.0, 0.5, 12.0}) {
      EqBrush b{kBeat, octaves, 1.0, db};
      CAPTURE(octaves);
      CAPTURE(db);
      CHECK(b.halfWidthOct() == doctest::Approx(0.5 * octaves));
      CHECK(bellHalfWidth(b.q()) == doctest::Approx(0.5 * octaves));
      CHECK(bellDb(500.0, b.q(), db, 500.0) == doctest::Approx(db));
      CHECK(bellDb(500.0, b.q(), db, 500.0 * std::exp2(0.5 * octaves)) == doctest::Approx(0.5 * db));
      CHECK(realBell(500.0, b.q(), db, 500.0 * std::exp2(-0.5 * octaves)) == doctest::Approx(0.5 * db).epsilon(0.01));
    }
  // Harder: wider at half, up to the ring itself.
  CHECK(EqBrush{kBeat, 1.0, 0.0, -3.0}.halfWidthOct() == doctest::Approx(1.0));
}

TEST_CASE("VS.5 eq brush: one soft dab is one band, its frequency and Q one value, its gain a raised cosine") {
  for (const double db : {-3.0980391997148633, -24.0, 6.0}) {
    CAPTURE(db);
    EqBrush b = kSoft;
    b.db = db;
    BrushMask m(b);
    m.moveTo(kAt, 300.0);
    const BrushFit f = fitBrush(m);
    CHECK(f.from == static_cast<Ticks>(kAt - kBeat));
    CHECK(f.to == static_cast<Ticks>(kAt + kBeat));
    REQUIRE(f.tracks.size() == 1);
    const BrushTrack& t = f.tracks[0];
    REQUIRE(t.frequency.size() == 1);
    REQUIRE(t.q.size() == 1);
    CHECK(paintUnits(BandRole::Frequency, t.frequency[0].value) == doctest::Approx(300.0).epsilon(0.002));
    CHECK(paintUnits(BandRole::Q, t.q[0].value) == doctest::Approx(b.q()).epsilon(0.01));
    CHECK(t.gain.size() <= 9);
    CHECK(t.gain.front().tick == f.from);
    CHECK(t.gain.back().tick == f.to);
    CHECK(t.gain.front().value == 0.5f);
    CHECK(t.gain.back().value == 0.5f);
    // A point on the top.
    CHECK(std::any_of(t.gain.begin(), t.gain.end(), [](const Breakpoint& p) { return p.tick == static_cast<Ticks>(kAt); }));
    double worst = 0.0;
    for (int i = -100; i <= 100; ++i) {
      const double x = i / 100.0;
      worst = std::max(worst, std::fabs(paintUnits(BandRole::Gain, onLane(t.gain, kAt + x * kBeat)) - db * 0.5 * (1.0 + std::cos(std::numbers::pi * x))));
    }
    CHECK(worst <= std::clamp(0.05 * std::fabs(db), 0.04, 0.25) + 0.02);
    CHECK(paintUnits(BandRole::Gain, onLane(t.gain, kAt)) == doctest::Approx(db).epsilon(0.01));
  }
}

TEST_CASE("VS.5 eq brush: scrubbing to and fro is one band that does not wobble, as strong as all its passes together") {
  EqBrush b = kSoft;
  b.db = -1.0;
  BrushMask m(b);
  along(m, scrub());
  const BrushFit f = fitBrush(m);
  REQUIRE(f.tracks.size() == 1);
  CHECK(f.tracks[0].frequency.size() == 1);
  CHECK(f.tracks[0].q.size() == 1);
  CHECK(paintUnits(BandRole::Frequency, f.tracks[0].frequency[0].value) == doctest::Approx(300.0).epsilon(0.05));
  for (double beats = -1.5; beats <= 1.5; beats += 0.25) CHECK(paintUnits(BandRole::Gain, onLane(f.tracks[0].gain, kAt + beats * kBeat)) == doctest::Approx(-13.0).epsilon(0.12));
  for (double beats = -5.0; beats <= 5.0; beats += 0.1)
    for (double hz = 20.0; hz < 20000.0; hz *= 1.3) CHECK(m.db(kAt + beats * kBeat, hz) >= -13.0 - 1e-3);  // (14 places, 13 ways between them)

  // The same way three times: three times the paint, where the brush was gone in between (a radius and a quarter away: BrushMask).
  BrushMask once(kSoft), thrice(kSoft);
  along(once, {{0.0, 300.0}, {4.0, 500.0}});
  along(thrice, {{0.0, 300.0}, {4.0, 500.0}, {0.0, 300.0}, {4.0, 500.0}});
  double worst = 0.0;
  for (double beats = 1.3; beats <= 2.7; beats += 0.1)
    for (double hz = 20.0; hz < 20000.0; hz *= 1.2) worst = std::max(worst, std::fabs(3.0 * once.db(kAt + beats * kBeat, hz) - thrice.db(kAt + beats * kBeat, hz)));
  CHECK(worst < 0.02);
}

TEST_CASE("VS.5 eq brush: a diagonal glides, two lobes are two bands") {
  BrushMask m(kSoft);
  along(m, {{0.0, 200.0}, {10.0, 4000.0}});
  const BrushFit f = fitBrush(m);
  REQUIRE(f.tracks.size() == 1);
  CHECK(f.tracks[0].frequency.size() <= 6);
  double last = 0.0;
  for (double beats = 0.5; beats <= 9.5; beats += 0.5) {
    const double hz = paintUnits(BandRole::Frequency, onLane(f.tracks[0].frequency, kAt + beats * kBeat));
    CAPTURE(beats);
    CHECK(std::fabs(std::log2(hz / (200.0 * std::pow(20.0, beats / 10.0)))) < 0.1);
    CHECK(hz > last);
    last = hz;
  }

  EqBrush narrow = kSoft;
  narrow.radiusOct = 0.7;
  BrushMask c(narrow);  // a ring: while it is open there are two places at once
  for (int i = 0; i <= 90; ++i) c.moveTo(kAt + 5.0 * kBeat * std::cos(i * 0.0725), 700.0 * std::exp2(2.0 * std::sin(i * 0.0725)));
  const BrushFit two = fitBrush(c);
  REQUIRE(two.tracks.size() == 2);
  CHECK(paintUnits(BandRole::Frequency, onLane(two.tracks[0].frequency, kAt)) == doctest::Approx(175.0).epsilon(0.1));
  CHECK(paintUnits(BandRole::Frequency, onLane(two.tracks[1].frequency, kAt)) == doctest::Approx(2800.0).epsilon(0.1));
  for (const BrushTrack& t : two.tracks) {  // both begin and end with the stroke, and are 0 dB nowhere else
    CHECK(t.gain.front().tick == two.from);
    CHECK(t.gain.back().tick == two.to);
    for (size_t i = 1; i + 1 < t.gain.size(); ++i) CHECK(t.gain[i].value < 0.5f);
  }
}

TEST_CASE("VS.5 eq brush: what the EQ plays is what was painted, whatever the shape") {
  const auto with = [](auto&& change) {
    EqBrush b = kSoft;
    change(b);
    return b;
  };
  struct Shape {
    const char* name;
    EqBrush brush;
    std::function<void(BrushMask&)> paint;
    double worst, typical;  // of the most that was painted, dB: where it went over a place again, that is more than the brush's
    size_t bands;
    double heard = 1.0;     // dB, or a fifth of that: the average over a third of an octave
  };
  const auto way = [](Way w, int steps = 12) { return [w, steps](BrushMask& m) { along(m, w, steps); }; };
  const auto one = [](double hz) { return [hz](BrushMask& m) { m.moveTo(kAt, hz); }; };
  const auto scribble = [](BrushMask& m) {
    std::mt19937 r(9);
    Way w;
    for (int i = 0; i < 16; ++i) {
      const double t = 12.0 * (r() % 1000) / 1000.0, o = (r() % 1000) / 1000.0;
      w.push_back({t, 100.0 * std::pow(60.0, o)});
    }
    along(m, w, 3);
  };
  const std::vector<Shape> shapes = {
      {"huge soft dab", with([](EqBrush& b) { b.radiusOct = 4.0, b.radiusTicks = 8 * kBeat, b.db = -6.0; }), one(700.0), 0.06, 0.03, 1},
      {"hard dab", with([](EqBrush& b) { b.softness = 0.0; }), one(2000.0), 0.08, 0.02, 1},
      {"tiny dab", with([](EqBrush& b) { b.radiusOct = 0.1, b.radiusTicks = kBeat / 16, b.db = -12.0; }), one(5000.0), 0.05, 0.02, 1},
      {"at 20 Hz", with([](EqBrush& b) { b.db = 6.0; }), one(20.0), 0.06, 0.03, 1},
      {"at 20 kHz", with([](EqBrush& b) { b.db = -12.0; }), one(20000.0), 0.09, 0.05, 1},  // (the matched bell near Nyquist is not quite the analog one)
      {"scrub, erased", with([](EqBrush& b) { b.db = -24.0; }), way(scrub()), 0.17, 0.05, 12},  // (all its passes together stop at 240 dB, VS.49: flat on top, as no bell is. Ten bands for as much alone)
      {"rubbed", kSoft, way({{0.0, 370.0}, {0.3, 970.0}, {0.6, 370.0}, {0.9, 970.0}, {1.2, 370.0}, {1.5, 970.0}, {1.8, 370.0}, {2.1, 970.0}}), 0.22, 0.09, 1},
      {"diagonal, erased", with([](EqBrush& b) { b.db = -24.0; }), way({{0.0, 200.0}, {10.0, 4000.0}}), 0.08, 0.03, 1},
      {"steep diagonal", kSoft, way({{0.0, 100.0}, {1.5, 6000.0}}), 0.25, 0.08, 1},
      {"vertical", kSoft, way({{0.0, 100.0}, {0.0, 3000.0}}), 0.3, 0.1, 1},
      {"vertical, erased", with([](EqBrush& b) { b.db = -24.0; }), way({{0.0, 100.0}, {0.0, 3000.0}}), 0.17, 0.05, 3},
      {"the whole height", with([](EqBrush& b) { b.radiusOct = 0.6; }), way({{0.0, 20.0}, {0.0, 20000.0}}), 0.2, 0.05, 2},
      {"V", kSoft, way({{0.0, 3000.0}, {4.0, 300.0}, {8.0, 3000.0}}), 0.15, 0.04, 1},
      {"C", with([](EqBrush& b) { b.radiusOct = 0.7; }), way({{6.0, 200.0}, {0.0, 220.0}, {0.0, 2800.0}, {6.0, 3000.0}}), 0.38, 0.07, 2},
      {"zigzag", with([](EqBrush& b) { b.radiusOct = 0.6; }), way({{0.0, 300.0}, {3.0, 3000.0}, {6.0, 300.0}, {9.0, 3000.0}, {12.0, 300.0}, {15.0, 3000.0}}), 0.25, 0.08, 1},
      {"fast scribble", with([](EqBrush& b) { b.radiusOct = 0.6; }), scribble, 0.15, 0.05, 5},  // (10 dB where it crosses itself)
      {"long and wavy", with([](EqBrush& b) { b.radiusOct = 0.8; }),
       [](BrushMask& m) {
         for (int i = 0; i <= 400; ++i) m.moveTo(kAt + 0.4 * i * kBeat, 500.0 * std::exp2(1.5 * std::sin(i * 0.02) + 0.4 * std::sin(i * 0.13)));
       },
       0.15, 0.04, 1},
  };
  for (const Shape& s : shapes) {
    const std::string name = s.name;
    CAPTURE(name);
    const auto t0 = std::chrono::steady_clock::now();
    BrushMask m(s.brush);
    s.paint(m);
    const auto t1 = std::chrono::steady_clock::now();
    const BrushFit f = fitBrush(m);
    const auto t2 = std::chrono::steady_clock::now();
    const double most = std::fabs(m.most());
    double worst = 0.0, sum = 0.0, heard = 0.0;
    size_t cells = 0, points = 0;
    for (int i = 0; i < 120; ++i) {
      const double tick = m.from() + (m.to() - m.from()) * (i + 0.5) / 120.0;
      double third = 0.0, last[4] = {};  // the sum over four rows, a third of an octave
      for (int k = 0; k < 120; ++k) {
        const double hz = 20.0 * std::pow(1000.0, (k + 0.5) / 120.0), want = m.db(tick, hz), off = want - realDb(f, tick, hz), e = std::fabs(off);
        third += off - std::exchange(last[k % 4], off);
        heard = std::max(heard, std::fabs(third) / 4.0);
        worst = std::max(worst, e);
        if (std::fabs(want) > 0.1 * most) sum += e * e, ++cells;
      }
    }
    const double typical = std::sqrt(sum / static_cast<double>(cells));
    for (const BrushTrack& t : f.tracks) points += t.frequency.size() + t.q.size() + t.gain.size();
    const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    MESSAGE(name << ": " << m.most() << " dB, heard " << heard << ", worst " << worst << ", typical " << typical << " dB; " << f.tracks.size() << " bands, " << points << " points; painted in "
                   << ms(t0, t1) << ", fitted in " << ms(t1, t2) << " ms");
    CHECK(heard <= std::max(s.heard, 0.2 * most));
    CHECK(worst <= s.worst * most);
    CHECK(typical <= s.typical * most);
    CHECK(f.tracks.size() <= s.bands);
    CHECK(brushError(m, f).worstDb <= s.worst * most);
  }
}

TEST_CASE("VS.5 eq brush: found a little at a time it is the same as at once") {
  EqBrush brush = kSoft;
  brush.radiusOct = 0.5, brush.radiusTicks = 0.5 * kBeat, brush.db = -9.0;
  std::mt19937 r(3);
  for (const int ways : {1, 4, 18}) {
    BrushMask m(brush);
    m.moveTo(kAt, 400.0);
    for (int i = 0; i < ways; ++i) m.moveTo(kAt + 6.0 * kBeat * static_cast<double>(r() % 1000) / 1000.0, 60.0 * std::pow(150.0, static_cast<double>(r() % 1000) / 1000.0));
    const BrushFit once = fitBrush(m);
    for (const double ms : {0.0, 0.3}) {
      BrushFitJob job(m);
      int turns = 1;
      for (; !job.step(ms); ++turns) REQUIRE(turns < 1000000);
      CHECK(job.step(ms));  // (done stays done)
      const BrushFit f = job.take();
      if (ms == 0.0) CHECK(turns > 12 * ways);  // (many small pieces: none of them is the fit)
      CHECK(f.from == once.from);
      CHECK(f.to == once.to);
      REQUIRE(f.tracks.size() == once.tracks.size());
      for (size_t k = 0; k < f.tracks.size(); ++k) {
        CHECK(f.tracks[k].frequency == once.tracks[k].frequency);
        CHECK(f.tracks[k].q == once.tracks[k].q);
        CHECK(f.tracks[k].gain == once.tracks[k].gain);
      }
    }
  }
  const BrushMask empty(kSoft);
  BrushFitJob nothing(empty);
  CHECK(nothing.step(0.0));
  CHECK(nothing.take().tracks.empty());
}

TEST_CASE("VS.5 eq brush: painted over the song's start it is there at once; a very long stroke keeps its grid in bounds") {
  BrushMask m(kSoft);
  m.moveTo(0.2 * kBeat, 300.0);
  m.moveTo(4.0 * kBeat, 300.0);
  const BrushFit f = fitBrush(m);
  CHECK(f.from == 0);
  REQUIRE(f.tracks.size() == 1);
  const std::vector<Breakpoint>& g = f.tracks[0].gain;
  REQUIRE(g.size() >= 3);
  CHECK(g[0].tick == 0);
  CHECK(g[0].value == 0.5f);
  CHECK(g[1].tick == 0);
  CHECK(paintUnits(BandRole::Gain, onLane(g, 0.0)) == doctest::Approx(kSoft.db * 0.5 * (1.0 + std::cos(std::numbers::pi * 0.2))).epsilon(0.05));

  EqBrush fine = kSoft;
  fine.radiusTicks = kBeat / 8.0;
  fine.radiusOct = 0.3;
  BrushMask l(fine);
  l.moveTo(kAt, 1000.0);
  l.moveTo(kAt + 2000.0 * kBeat, 1200.0);
  CHECK(l.slices() <= BrushMask::kMaxSlices);
  CHECK(l.db(kAt + 1000.0 * kBeat, 1095.0) == doctest::Approx(fine.db).epsilon(0.05));
  CHECK(l.to() - l.from() == doctest::Approx(2000.25 * kBeat));

  CHECK(fitBrush(BrushMask(kSoft)).tracks.empty());
}

TEST_CASE("VS.5 eq strokes: written in one step, read back, sharing a band while they do not meet") {
  Doc d;
  d.paint(kSoft, {{0.0, 300.0}});
  REQUIRE(d.eq().bands.size() == 1);
  CHECK(d.eq().exact());
  // Frequency and Q stand still: the knobs, no lanes.
  CHECK_FALSE(d.eq().bands[0].frequency.lane);
  CHECK_FALSE(d.eq().bands[0].q.lane);
  CHECK(d.eq().bands[0].frequency.at(0.0) == doctest::Approx(300.0).epsilon(0.002));
  REQUIRE(d.strokes().size() == 1);
  const PaintedStroke a = d.strokes()[0];
  CHECK(a.from == static_cast<Ticks>(kAt - kBeat));
  CHECK(a.to == static_cast<Ticks>(kAt + kBeat));
  CHECK_FALSE(a.endless);
  CHECK(a.db() == doctest::Approx(kSoft.db).epsilon(0.01));
  CHECK(a.parts[0].hz == doctest::Approx(300.0).epsilon(0.002));

  // Later in the song, somewhere else: the same band. The first stroke stays what it was.
  std::vector<double> before;
  for (double beats = -1.0; beats <= 1.0; beats += 0.05) before.push_back(realDb(d.eq(), kAt + beats * kBeat, 350.0));
  EqBrush boost = kSoft;
  boost.db = 6.0;
  d.paint(boost, {{10.0, 4000.0}});
  REQUIRE(d.eq().bands.size() == 1);
  REQUIRE(d.strokes().size() == 2);
  CHECK(d.strokes()[1].db() == doctest::Approx(6.0).epsilon(0.01));
  CHECK(d.strokes()[1].parts[0].hz == doctest::Approx(4000.0).epsilon(0.002));
  size_t i = 0;
  for (double beats = -1.0; beats <= 1.0; beats += 0.05) CHECK(realDb(d.eq(), kAt + beats * kBeat, 350.0) == doctest::Approx(before[i++]).epsilon(1e-4));
  // Its frequency stands before its gain rises, and nothing moves in between (a lane that moves costs CPU).
  const PaintParam f = d.eq().bands[0].frequency;
  REQUIRE(f.lane);
  CHECK(f.at(static_cast<double>(d.strokes()[1].from - kBrushLead) + 1.0) == doctest::Approx(4000.0).epsilon(0.002));
  for (size_t k = 1; k < f.lane->points.size(); ++k)
    CHECK((f.lane->points[k].value == f.lane->points[k - 1].value || f.lane->points[k].tick == f.lane->points[k - 1].tick));

  // At the same time as the first: another band, at the first one's side.
  d.paint(kSoft, {{0.5, 2000.0}});
  CHECK(d.eq().bands.size() == 2);
  CHECK(d.strokes().size() == 3);
  // Between the two on the first band: into the free time there, its frequency lane whole on both sides.
  const double was = realDb(d.eq(), kAt + 10.0 * kBeat, 4000.0);
  d.paint(kSoft, {{5.0, 900.0}});
  CHECK(d.eq().bands.size() == 2);
  CHECK(d.strokes().size() == 4);
  CHECK(realDb(d.eq(), kAt + 10.0 * kBeat, 4000.0) == doctest::Approx(was).epsilon(1e-4));
  CHECK(realDb(d.eq(), kAt + 5.0 * kBeat, 900.0) == doctest::Approx(kSoft.db).epsilon(0.03));
  // Everywhere else: nothing.
  for (const double beats : {-20.0, -2.0, 3.0, 7.0, 12.0}) CHECK(realDb(d.eq(), kAt + beats * kBeat, 900.0) == doctest::Approx(0.0).epsilon(1e-6));
}

TEST_CASE("VS.5 eq strokes: one of several bands is one stroke") {
  Doc d;
  EqBrush b = kSoft;
  b.radiusOct = 0.7;
  d.paint(b, {{6.0, 200.0}, {0.0, 220.0}, {0.0, 2800.0}, {6.0, 3000.0}});
  const size_t bands = d.eq().bands.size();
  REQUIRE(bands >= 2);
  REQUIRE(d.strokes().size() == 1);
  CHECK(d.strokes()[0].parts.size() == bands);
  const PaintEq was = d.eq();
  d.step(ops::moveStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0], 4 * kPpq, 0.5));
  CHECK(d.eq().bands.size() == bands);  // (its own bands, free where it goes to)
  REQUIRE(d.strokes().size() == 1);
  CHECK(d.strokes()[0].parts.size() == bands);
  for (double beats = 0.0; beats <= 6.0; beats += 0.5)
    for (double hz = 100.0; hz < 10000.0; hz *= 1.5)
      CHECK(realDb(d.eq(), kAt + (beats + 4.0) * kBeat, hz * std::exp2(0.5)) == doctest::Approx(realDb(was, kAt + beats * kBeat, hz)).epsilon(0.02).scale(3.0));
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0]));
  CHECK(d.eq().bands.empty());
}

TEST_CASE("VS.5 eq strokes: moved, made stronger, turned round, removed") {
  Doc d;
  d.paint(kSoft, {{0.0, 300.0}, {4.0, 600.0}});
  d.paint(kSoft, {{10.0, 1000.0}});
  REQUIRE(d.eq().bands.size() == 1);
  REQUIRE(d.strokes().size() == 2);
  const PaintedStroke second = d.strokes()[1];

  // Onto the first one's time: its band is taken there, so it gets another; back again: into the free one, the other goes.
  const Ticks way = -8 * kPpq;
  d.step(ops::moveStroke(d.doc(), d.store.ids(), d.track, second, way, 1.0));
  CHECK(d.eq().bands.size() == 2);
  REQUIRE(d.strokes().size() == 2);
  const PaintedStroke moved = d.strokes()[1];
  CHECK(moved.from == second.from + way);
  CHECK(moved.to == second.to + way);
  CHECK(moved.parts[0].hz == doctest::Approx(2000.0).epsilon(0.003));
  CHECK(moved.parts[0].q == doctest::Approx(second.parts[0].q).epsilon(0.001));
  CHECK(moved.db() == doctest::Approx(second.db()).epsilon(0.001));
  CHECK_FALSE(ops::moveStroke(d.doc(), d.store.ids(), d.track, second, way, 0.0).ok());  // (it is not there any more)

  // Not before the song, not off the picture.
  d.step(ops::moveStroke(d.doc(), d.store.ids(), d.track, moved, -1000 * kPpq, 20.0));
  CHECK(d.strokes()[0].from == 0);
  CHECK(d.strokes()[0].parts[0].hz == doctest::Approx(20000.0).epsilon(0.001));

  const PaintedStroke glide = d.strokes()[1];
  const double half = realDb(d.eq(), kAt + 2.0 * kBeat, 424.0);
  d.step(ops::setStrokeDb(d.doc(), d.store.ids(), d.track, glide, -12.0));
  REQUIRE(d.strokes().size() == 2);
  CHECK(d.strokes()[1].db() == doctest::Approx(-12.0).epsilon(1e-4));
  CHECK(d.strokes()[1].from == glide.from);
  CHECK(realDb(d.eq(), kAt + 2.0 * kBeat, 424.0) < 3.0 * half);
  d.step(ops::setStrokeDb(d.doc(), d.store.ids(), d.track, d.strokes()[1], 5.0));
  CHECK(d.strokes()[1].db() == doctest::Approx(5.0).epsilon(1e-4));
  d.step(ops::setStrokeDb(d.doc(), d.store.ids(), d.track, d.strokes()[1], -90.0));
  CHECK(d.strokes()[1].db() == doctest::Approx(-24.0).epsilon(1e-4));

  const size_t bands = d.eq().bands.size();
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[1]));
  REQUIRE(d.strokes().size() == 1);
  CHECK(d.eq().bands.size() == bands - 1);  // (a band without strokes would run for nothing)
  d.step(ops::setStrokeDb(d.doc(), d.store.ids(), d.track, d.strokes()[0], 0.0));  // to 0 dB: gone
  CHECK(d.strokes().empty());
  CHECK(d.eq().bands.empty());
}

TEST_CASE("VS.5 eq strokes: a click finds the one that does the most there") {
  Doc d;
  d.paint(kSoft, {{0.0, 300.0}});
  d.paint(kSoft, {{0.5, 2000.0}});
  const PaintEq eq = d.eq();
  const std::vector<PaintedStroke> s = d.strokes();
  REQUIRE(s.size() == 2);
  CHECK(strokeAt(eq, s, kAt, 300.0) == &s[0]);
  CHECK(strokeAt(eq, s, kAt + 0.5 * kBeat, 2200.0) == &s[1]);
  CHECK(strokeAt(eq, s, kAt, 15000.0) == nullptr);
  CHECK(strokeAt(eq, s, kAt + 5.0 * kBeat, 300.0) == nullptr);
  CHECK(strokeDb(eq, s[0], kAt, 600.0, 1.0, 2.0) == doctest::Approx(2.0 * kSoft.db).epsilon(0.01));
}

TEST_CASE("VS.5 eq strokes: more at once than the EQ has bands is refused and changes nothing") {
  Doc d;
  std::vector<ops::PaintBandEdit> lines(kMaxBandsPerChain - 1);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, lines, "EQ Lines"));
  d.paint(kSoft, {{0.0, 300.0}});
  CHECK(d.eq().bands.size() == kMaxBandsPerChain);
  CHECK(d.strokes().size() == 1);  // (a line is no stroke)
  BrushMask m(kSoft);
  m.moveTo(kAt, 5000.0);
  const auto e = ops::paintStroke(d.doc(), d.store.ids(), d.track, fitBrush(m));
  REQUIRE_FALSE(e.ok());
  CHECK(e.error().message == noStrokeRoom(d.eq(), static_cast<Ticks>(kAt), static_cast<Ticks>(kAt + kBeat)));
  CHECK(e.error().message.find(std::to_string(kMaxBandsPerChain) + " bands") != std::string::npos);
  CHECK(strokeRoom(d.eq(), static_cast<Ticks>(kAt), static_cast<Ticks>(kAt + kBeat)) == 0);
  CHECK(strokeRoom(d.eq(), static_cast<Ticks>(kAt + 7.0 * kBeat), static_cast<Ticks>(kAt + 9.0 * kBeat)) == 1);
  d.paint(kSoft, {{8.0, 5000.0}});  // beside it: its band
  CHECK(d.strokes().size() == 2);
}

TEST_CASE("VS.5 eq strokes: lanes edited by hand") {
  Doc d;
  d.paint(kSoft, {{0.0, 300.0}});
  const DeviceId band = d.strokes()[0].parts[0].band;
  const LaneId lane = d.gain(band)->id;
  const auto draw = [&](std::vector<Breakpoint> p) { d.step(ops::drawAutomation(d.doc(), d.store.ids(), d.track, lane, p)); };
  const auto at = [](double beats, double db, float curve = 0.0f) {
    return Breakpoint{static_cast<Ticks>(kAt + beats * kBeat), static_cast<float>(paintPosition(BandRole::Gain, db)), curve, {}};
  };

  // Across 0 dB: a cut, then a boost, parted where the (curved) line crosses.
  draw({at(4.0, 0.0), at(5.0, -6.0, 0.4f), at(7.0, 3.0), at(8.0, 0.0)});
  REQUIRE(d.strokes().size() == 3);
  const PaintedStroke cut = d.strokes()[1], boost = d.strokes()[2];
  CHECK(cut.db() == doctest::Approx(-6.0));
  CHECK(boost.db() == doctest::Approx(3.0));
  CHECK(cut.to == boost.from);
  CHECK(std::fabs(d.eq().bands[0].gain.at(static_cast<double>(cut.to))) < 1e-3);
  // Removing one leaves the other.
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, cut));
  REQUIRE(d.strokes().size() == 2);
  CHECK(d.strokes()[1].db() == doctest::Approx(3.0));
  CHECK(d.strokes()[1].from == boost.from);
  CHECK(d.eq().bands[0].gain.at(kAt + 5.5 * kBeat) == doctest::Approx(0.0).epsilon(1e-6));

  // Never back to 0: it goes on without end, its band is taken from there on.
  draw({at(20.0, 0.0), at(21.0, -4.0)});
  d.step(ops::deleteBreakpoints(d.doc(), d.track, lane, std::vector<BreakpointId>{d.gain(band)->points.back().id}));
  REQUIRE(d.strokes().size() == 3);
  const PaintedStroke open = d.strokes()[2];
  CHECK(open.endless);
  CHECK(open.covers(kAt + 500.0 * kBeat));
  CHECK(realDb(d.eq(), kAt + 500.0 * kBeat, 300.0) == doctest::Approx(-4.0).epsilon(0.02));
  CHECK_FALSE(ops::moveStroke(d.doc(), d.store.ids(), d.track, open, kPpq, 0.0).ok());
  d.paint(kSoft, {{100.0, 300.0}});
  CHECK(d.eq().bands.size() == 2);
  d.step(ops::setStrokeDb(d.doc(), d.store.ids(), d.track, open, -8.0));
  CHECK(realDb(d.eq(), kAt + 500.0 * kBeat, 300.0) == doctest::Approx(-8.0).epsilon(0.02));
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[2]));
  CHECK(realDb(d.eq(), kAt + 500.0 * kBeat, 300.0) == doctest::Approx(0.0).epsilon(1e-6));
  CHECK(d.strokes().size() == 3);

  // The band switched off, or made something else: no place for new strokes.
  d.step(ops::setBandType(d.doc(), band, 5));  // a low shelf
  CHECK(d.strokes().size() == 3);              // (it still has a gain)
  d.step(ops::setBandType(d.doc(), band, 3));  // a notch
  CHECK(d.strokes().size() == 1);
  d.paint(kSoft, {{50.0, 300.0}});
  CHECK(d.eq().bands.size() == 2);  // (the other bell, free there)
  d.step(ops::setBandBypass(d.doc(), d.strokes()[0].parts[0].band, true));
  CHECK(d.strokes().empty());
  d.paint(kSoft, {{60.0, 300.0}});
  CHECK(d.eq().bands.size() == 3);

  // Its frequency lane taken away: the knob's.
  Doc e;
  e.paint(kSoft, {{0.0, 300.0}});
  e.paint(kSoft, {{10.0, 2000.0}});
  REQUIRE(e.eq().bands[0].frequency.lane);
  REQUIRE(e.store.dispatch(RemoveAutomationLane{e.track, e.eq().bands[0].frequency.lane->id}).ok());
  CHECK(e.strokes()[1].parts[0].hz == doctest::Approx(300.0).epsilon(0.003));
  e.step(ops::moveStroke(e.doc(), e.store.ids(), e.track, e.strokes()[1], 0, 1.0));
  CHECK(e.strokes()[0].parts[0].hz == doctest::Approx(300.0).epsilon(0.003));
  CHECK(e.strokes()[1].parts[0].hz == doctest::Approx(600.0).epsilon(0.003));
}

TEST_CASE("VS.5 eq strokes: the user's own bands are never taken for strokes, used, changed or removed") {
  Doc d;
  const DeviceId eq = test_blocks::addModule(d.store, d.track, "eq");
  REQUIRE(d.eq().id == eq);
  REQUIRE(d.eq().bands.size() == 4);
  // One of them with automation of the user's: just what a stroke looks like, at the brush's own frequency and Q, 0 dB elsewhere.
  ops::PaintBandEdit own;
  own.band = d.eq().bands[1].id;
  own.type = 4u, own.hz = 300.0, own.q = bellQ(kSoft.halfWidthOct());
  const auto at = [](double beats, double db) { return Breakpoint{static_cast<Ticks>(kAt + beats * kBeat), static_cast<float>(paintPosition(BandRole::Gain, db)), 0.0f, {}}; };
  own.stretches = {{{}, {}, {at(-9.0, 0.0), at(-8.0, -6.0), at(-7.0, 0.0)}}};
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&own, 1), "by hand"));
  const std::vector<PaintBand> theirs = d.eq().bands;
  REQUIRE(theirs[1].gain.lane);
  CHECK(d.strokes().empty());
  CHECK(strokeRoom(d.eq(), 0, kPpq) == kMaxBandsPerChain - 4);

  const auto untouched = [&] {
    const std::vector<PaintBand> now = d.eq().bands;
    for (const PaintBand& b : theirs) CHECK(std::find(now.begin(), now.end(), b) != now.end());
  };
  d.paint(kSoft, {{0.0, 300.0}});
  CHECK(d.eq().id == eq);  // (into their EQ, on a band of its own)
  CHECK(d.eq().bands.size() == 5);
  untouched();
  d.paint(kSoft, {{-8.0, 300.0}});  // over their automation; the brush's band is free there
  CHECK(d.eq().bands.size() == 5);
  untouched();
  REQUIRE(d.strokes().size() == 2);
  const DeviceId mine = d.strokes()[0].parts[0].band;
  for (const PaintBand& b : d.eq().bands) CHECK(b.strokes == (b.id == mine));
  d.step(ops::moveStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0], 8 * kPpq, 0.0));  // onto the other: a band more
  CHECK(d.eq().bands.size() == 6);
  untouched();
  while (!d.strokes().empty()) d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0]));
  CHECK(d.eq().bands.size() == 4);
  untouched();
}

TEST_CASE("VS.5 eq strokes: the brush's bands are known again after undo, copies and edits on the EQ's panel") {
  Doc d;
  (void)test_blocks::addModule(d.store, d.track, "eq");
  d.paint(kSoft, {{0.0, 300.0}});
  const DeviceId band = d.strokes()[0].parts[0].band;
  const auto edit = [&](auto&& change) {
    ops::PaintBandEdit e;
    e.band = band;
    change(e);
    d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&e, 1), "on the panel"));
  };
  const auto one = [&](DeviceId id) {
    for (const PaintBand& b : d.eq().bands)
      if (b.id == id) return b;
    FAIL("the band is gone");
    return PaintBand{};
  };
  // (Doc::step undoes and redoes everything already.)
  // The EQ copied (Ctrl+C, Ctrl+V; test_eq_copies.cpp): its stroke is on the copy too, and its marked band is the brush's there.
  {
    const DeviceId from = d.eq().id;
    const pq::Result<DeviceSet> set = ops::copyDevices(d.doc(), std::span(&from, 1));
    REQUIRE(set.ok());
    const TrackId u = d.step(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "B")).tracks.at(0);
    d.step(ops::pasteDevices(d.doc(), d.store.ids(), u, *set));
    CHECK(paintedStrokes(*paintEq(d.doc(), u)).size() == 1);
    BrushMask m(kSoft);
    m.moveTo(kAt + 12.0 * kBeat, 900.0);
    d.step(ops::paintStroke(d.doc(), d.store.ids(), u, fitBrush(m)));
    CHECK(paintEq(d.doc(), u)->bands.size() == 5);
    CHECK(paintedStrokes(*paintEq(d.doc(), u)).size() == 2);
  }
  // Its Frequency turned: the stroke goes with it.
  edit([](ops::PaintBandEdit& e) { e.hz = 450.0; });
  REQUIRE(d.strokes().size() == 1);
  CHECK(d.strokes()[0].parts[0].hz == doctest::Approx(450.0).epsilon(0.002));
  d.paint(kSoft, {{10.0, 300.0}});
  CHECK(d.eq().bands.size() == 5);
  CHECK(d.strokes()[0].parts[0].hz == doctest::Approx(450.0).epsilon(0.002));
  // Steeper: what is there stays, new ones go elsewhere.
  d.step(ops::setBandStages(d.doc(), band, 2));
  CHECK(d.strokes().size() == 2);
  d.paint(kSoft, {{20.0, 300.0}});
  CHECK(d.eq().bands.size() == 6);
  d.step(ops::setBandStages(d.doc(), band, 1));
  // Its gain lane removed: no strokes; at 0 dB it is free, turned up it is the user's: not used, and it outlives its strokes.
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[2]));
  REQUIRE(d.eq().bands.size() == 5);
  REQUIRE(d.store.dispatch(RemoveAutomationLane{d.track, d.gain(band)->id}).ok());
  CHECK(d.strokes().empty());
  d.paint(kSoft, {{0.0, 300.0}});
  CHECK(d.eq().bands.size() == 5);
  CHECK(d.strokes()[0].parts[0].band == band);
  REQUIRE(d.store.dispatch(RemoveAutomationLane{d.track, d.gain(band)->id}).ok());
  edit([](ops::PaintBandEdit& e) { e.gainDb = 3.0; });
  const PaintBand line = one(band);
  d.paint(kSoft, {{0.0, 300.0}});
  CHECK(d.eq().bands.size() == 6);
  CHECK(one(band) == line);
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0]));
  CHECK(d.eq().bands.size() == 5);
  CHECK(one(band) == line);
  // Turned up while it has strokes: the lane is what plays; the last stroke gone, the band stays as the line it is.
  edit([](ops::PaintBandEdit& e) { e.gainDb = 0.0; });
  d.paint(kSoft, {{0.0, 300.0}});
  edit([](ops::PaintBandEdit& e) { e.gainDb = -2.0; });
  REQUIRE(d.strokes().size() == 1);
  CHECK(d.strokes()[0].db() == doctest::Approx(kSoft.db).epsilon(0.01));
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0]));
  CHECK(d.strokes().empty());
  CHECK(d.eq().bands.size() == 5);
}

TEST_CASE("VS.5 eq strokes: on the master's EQ, a group's and the one that was chosen") {
  Doc d;
  REQUIRE(d.doc().master);
  const TrackId master = d.doc().master->id, group = d.step(ops::groupTracks(d.doc(), d.store.ids(), std::span(&d.track, 1))).tracks.at(0);
  const Snapshot before = d.store.current();
  for (const TrackId t : {master, group}) {
    BrushMask m(kSoft);
    along(m, {{0.0, 200.0}, {6.0, 2000.0}});
    const DeviceId eq = d.step(ops::paintStroke(d.doc(), d.store.ids(), t, fitBrush(m))).devices.at(0);
    REQUIRE(paintEqOf(d.doc(), t) == eq);
    const auto strokes = [&] { return paintedStrokes(*paintEq(d.doc(), PaintTarget(t, eq))); };
    REQUIRE(strokes().size() == 1);
    d.step(ops::moveStroke(d.doc(), d.store.ids(), PaintTarget(t, eq), strokes()[0], 4 * kPpq, 0.3));
    REQUIRE(strokes().size() == 1);
    CHECK(strokes()[0].from == static_cast<Ticks>(kAt + 3.0 * kBeat));
    d.step(ops::setStrokeDb(d.doc(), d.store.ids(), PaintTarget(t, eq), strokes()[0], 4.0));
    CHECK(strokes()[0].db() == doctest::Approx(4.0).epsilon(1e-4));
    // A new one, though there is one that would do: the first keeps its stroke.
    BrushMask n(kSoft);
    n.moveTo(kAt, 5000.0);
    const DeviceId other = d.step(ops::paintStroke(d.doc(), d.store.ids(), PaintTarget(t, {}, true), fitBrush(n))).devices.at(0);
    CHECK(other != eq);
    CHECK(paintedStrokes(*paintEq(d.doc(), PaintTarget(t, other))).size() == 1);
    CHECK(strokes().size() == 1);
    d.step(ops::deleteStroke(d.doc(), d.store.ids(), PaintTarget(t, eq), strokes()[0]));
    CHECK(strokes().empty());
  }
  CHECK_FALSE(paintEqOf(d.doc(), d.track).valid());
}

TEST_CASE("VS.5 eq strokes: hundreds of dabs over a song share the bands of one EQ") {
  Doc d;
  (void)test_blocks::addModule(d.store, d.track, "eq");  // the user's four bands: 28 are left
  std::mt19937 r(5);
  const auto u = [&] { return (r() % 100000) / 100000.0; };
  std::vector<std::pair<Ticks, int>> ends;
  for (int i = 0; i < 160; ++i) {  // 4 minutes at 120 BPM, a dab 2 to 8 beats long every 3 beats, in no order
    EqBrush b = kSoft;
    b.radiusTicks = kBeat * std::exp2(2.0 * u());
    BrushMask m(b);
    m.moveTo((5.0 + 470.0 * u()) * kBeat, 60.0 * std::pow(150.0, u()));
    const BrushFit f = fitBrush(m);
    REQUIRE(f.tracks.size() == 1);
    ends.push_back({f.from, 1}), ends.push_back({f.to, -1});
    const ops::EditResult e = ops::paintStroke(d.doc(), d.store.ids(), d.track, f);
    REQUIRE(e.ok());
    REQUIRE(d.store.dispatch(e->command).ok());
  }
  std::sort(ends.begin(), ends.end());
  int now = 0, most = 0;
  for (const auto& [t, by] : ends) most = std::max(most, now += by);
  const size_t bands = d.eq().bands.size() - 4;
  MESSAGE("160 dabs: " << bands << " bands, " << most << " at once at the most");
  CHECK(d.strokes().size() == 160);
  CHECK(bands <= static_cast<size_t>(most) + 3);  // (as many as sound at once, and hardly more)
}

TEST_CASE("VS.5 eq brush: a weak stroke plays all of itself, both its limbs too") {
  EqBrush b = kSoft;
  b.radiusOct = 0.7;
  for (const double db : {-0.5, -1.0, -1.3, 1.0}) {
    CAPTURE(db);
    b.db = db;
    for (const Way& w : {Way{{6.0, 200.0}, {0.0, 220.0}, {0.0, 2800.0}, {6.0, 3000.0}}, Way{{0.0, 200.0}, {12.0, 200.0}, {12.0, 1600.0}, {0.0, 1600.0}}}) {
      BrushMask m(b);
      along(m, w, 10);
      const BrushFit f = fitBrush(m);
      CHECK(f.tracks.size() == 2);
      // Where the strokes run beside each other, on both.
      for (const auto& [beat, hz] : {std::pair{4.0, w[0].second}, std::pair{4.0, w[3].second}}) {
        CAPTURE(hz);
        CHECK(m.db(kAt + beat * kBeat, hz) == doctest::Approx(db).epsilon(0.15));
        CHECK(realDb(f, kAt + beat * kBeat, hz) == doctest::Approx(m.db(kAt + beat * kBeat, hz)).epsilon(0.2));
      }
    }
  }
}

TEST_CASE("VS.5 eq strokes: close to each other and at different frequencies they do not share a band, unless there is no other") {
  EqBrush hard = kSoft;
  hard.softness = 0.0, hard.radiusTicks = 0.5 * kBeat;
  const auto bands = [&](double gap, double hz, double hz2) {  // beats
    Doc d;
    d.paint(hard, {{0.0, hz}});
    d.paint(hard, {{1.0 + gap, hz2}});
    CHECK(d.strokes().size() == 2);
    return d.eq().bands.size();
  };
  CHECK(bands(0.01, 100.0, 8000.0) == 2);
  CHECK(bands(0.1, 8000.0, 100.0) == 2);
  CHECK(bands(0.01, 100.0, 100.0) == 1);  // (nothing has to move)
  CHECK(bands(0.2, 100.0, 8000.0) == 1);
  // All bands taken but one: that one.
  Doc d;
  d.paint(hard, {{0.0, 100.0}});
  while (d.eq().bands.size() < kMaxBandsPerChain) {
    ops::PaintBandEdit e;
    e.hz = 1000.0, e.gainDb = -1.0;
    d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&e, 1), "a line"));
  }
  d.paint(hard, {{1.01, 8000.0}});
  CHECK(d.strokes().size() == 2);
  CHECK(d.eq().bands.size() == kMaxBandsPerChain);
}

TEST_CASE("VS.5 eq strokes: time inserted, doubled and taken out, a clip moved with its automation: the strokes go along whole") {
  {
    Doc d;
    d.track = d.step(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
    const ClipRef ref = d.step(ops::insertEmptyClip(d.doc(), d.store.ids(), d.track, 36 * kPpq, 52 * kPpq)).clips.at(0);
    EqBrush b = kSoft;
    b.radiusOct = 0.5;
    d.paint(b, {{0.0, 300.0}, {4.0, 2000.0}});
    const PaintEq was = d.eq();
    d.step(ops::moveClipsBy(d.doc(), d.store.ids(), std::span(&ref, 1), 32 * kPpq, {.copy = false, .moveAutomation = true}));
    REQUIRE(d.strokes().size() == 1);
    for (const double beat : {-0.5, 0.0, 1.5, 3.0, 4.5})
      for (const double hz : {200.0, 600.0, 2000.0})
        CHECK(realDb(d.eq(), kAt + (32.0 + beat) * kBeat, hz) == doctest::Approx(realDb(was, kAt + beat * kBeat, hz)).epsilon(0.01).scale(1.0));
  }
  Doc d;
  EqBrush b = kSoft;
  b.radiusOct = 0.5;
  const auto same = [](const PaintEq& was, double at, const PaintEq& now, double then) {  // what the EQ does around them
    for (const double beat : {-2.0, -0.5, 0.0, 0.7, 1.5, 3.0, 5.0})
      for (const double hz : {100.0, 300.0, 900.0, 3000.0}) {
        CAPTURE(beat);
        CAPTURE(hz);
        CHECK(realDb(now, then + beat * kBeat, hz) == doctest::Approx(realDb(was, at + beat * kBeat, hz)).epsilon(0.01).scale(1.0));
      }
  };
  d.paint(b, {{0.0, 300.0}, {4.0, 2000.0}});  // a diagonal: gain, frequency and Q
  d.paint(b, {{40.0, 5000.0}});
  const PaintEq was = d.eq();
  REQUIRE(d.strokes().size() == 2);
  d.step(ops::insertTime(d.doc(), d.store.ids(), 20 * kPpq, 8 * kPpq));
  CHECK(d.strokes().size() == 2);
  same(was, kAt, d.eq(), kAt + 8.0 * kBeat);
  same(was, kAt + 40.0 * kBeat, d.eq(), kAt + 48.0 * kBeat);
  d.step(ops::deleteTime(d.doc(), d.store.ids(), 20 * kPpq, 28 * kPpq));
  same(was, kAt, d.eq(), kAt);
  d.step(ops::duplicateTime(d.doc(), d.store.ids(), 36 * kPpq, 52 * kPpq));
  CHECK(d.strokes().size() == 3);
  same(was, kAt, d.eq(), kAt);
  same(was, kAt, d.eq(), kAt + 16.0 * kBeat);
  same(was, kAt + 40.0 * kBeat, d.eq(), kAt + 56.0 * kBeat);
  // In the middle of one: it falls into what is before and what is after, each as it was.
  d.step(ops::insertTime(d.doc(), d.store.ids(), 42 * kPpq, 4 * kPpq));
  CHECK(realDb(d.eq(), 41.5 * kBeat, 600.0) == doctest::Approx(realDb(was, 41.5 * kBeat, 600.0)).epsilon(0.02));
  CHECK(realDb(d.eq(), 47.0 * kBeat, 1200.0) == doctest::Approx(realDb(was, 43.0 * kBeat, 1200.0)).epsilon(0.02));
}

TEST_CASE("VS.5 eq strokes: one across a clip's edge stays what it is when the clip takes its automation along; other lanes as ever") {
  constexpr Ticks kStart = 36 * kPpq, kEnd = 52 * kPpq;
  constexpr double kEdge = static_cast<double>(kStart), kLast = static_cast<double>(kEnd);
  EqBrush b = kSoft;  // -6 dB, two beats to either side
  b.db = -6.0, b.radiusTicks = 2.0 * kBeat;
  struct Song : Doc {
    ClipRef clip;
    std::array<double, 4> was{};  // 1 beat and a moment before the edge, the same after it
    Song(const EqBrush& b, bool atEnd) {
      track = step(ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
      clip = step(ops::insertEmptyClip(doc(), store.ids(), track, kStart, kEnd)).clips.at(0);
      const double edge = (atEnd ? kLast : kEdge) / kBeat;
      paint(b, {{edge - kAt / kBeat, 300.0}});
      was = {db(edge - 1.0), db(edge - 0.01), db(edge + 0.01), db(edge + 1.0)};
      REQUIRE(was[1] == doctest::Approx(-6.0).epsilon(0.01));
      REQUIRE(was[0] == doctest::Approx(-3.0).epsilon(0.1));
      REQUIRE(was[3] == doctest::Approx(-3.0).epsilon(0.1));
      // A lane of the track's own: up from 10 beats before the clip to 10 beats into it.
      AutomationLane up;
      up.id = store.ids().lane();
      up.param = ParamRef::track(ParamKind::TrackPan, track);
      up.points = {{26 * kPpq, 0.2f, 0.0f, store.ids().breakpoint()}, {46 * kPpq, 0.8f, 0.0f, store.ids().breakpoint()}};
      REQUIRE(store.dispatch(AddAutomationLane{track, std::make_shared<const AutomationLane>(std::move(up))}).ok());
    }
    double db(double beat) const { return eq().bands.at(0).gain.at(beat * kBeat); }
    double pan(double beat) const {
      for (const LanePtr& l : findTrackPtr(doc(), track)->lanes)
        if (l->param == ParamRef::track(ParamKind::TrackPan, track)) return onLane(l->points, beat * kBeat);
      return -1.0;
    }
    void move(double beats, bool copy) {
      step(ops::moveClipsBy(doc(), store.ids(), std::span(&clip, 1), std::llround(beats * kBeat), {.copy = copy, .moveAutomation = true}));
      CHECK(eq().bands.size() == 1);
    }
    void still(double from, double to) const {  // nothing painted there
      for (double beat = from; beat <= to; beat += 0.25) {
        CAPTURE(beat);
        CHECK(db(beat) == doctest::Approx(0.0).epsilon(1e-6).scale(1.0));
      }
    }
  };
  // Its two halves: what it was before the edge, and what goes along.
  const auto half = [](const Song& s, double edge, bool after) {
    CHECK(s.db(edge + (after ? 0.01 : -0.01)) == doctest::Approx(s.was[after ? 2 : 1]).epsilon(0.001));
    CHECK(s.db(edge + (after ? 1.0 : -1.0)) == doctest::Approx(s.was[after ? 3 : 0]).epsilon(0.001));
  };
  {
    Song s(b, false);
    REQUIRE(s.strokes().size() == 1);
    REQUIRE(s.db(36.0) == doctest::Approx(-6.0).epsilon(0.01));
    const double rest = s.pan(36.0);
    REQUIRE(rest == doctest::Approx(0.5).epsilon(0.001));
    s.move(32.0, false);  // later
    half(s, 36.0, false);
    s.still(36.1, 67.9);
    half(s, 68.0, true);
    s.still(70.1, 100.0);
    CHECK(s.strokes().size() == 2);
    // The other lane: what the clip left holds the value on its left, as before.
    for (const double beat : {36.0, 40.0, 51.9}) CHECK(s.pan(beat) == doctest::Approx(rest));
    CHECK(s.pan(78.0) == doctest::Approx(0.8));
  }
  {
    Song s(b, false);
    s.move(-20.0, false);  // earlier
    half(s, 16.0, true);
    s.still(18.1, 33.9);
    half(s, 36.0, false);
    s.still(36.1, 100.0);
    CHECK(s.strokes().size() == 2);
    CHECK(s.pan(40.0) == doctest::Approx(0.5).epsilon(0.001));
  }
  for (const double by : {1.0, -1.0, 4.0}) {  // over its own place
    CAPTURE(by);
    Song s(b, false);
    s.move(by, false);
    half(s, 36.0 + by, true);
    s.still(36.0 + by + 2.1, 100.0);
    if (by > 0.0) s.still(36.1, 36.0 + by - 0.1);
  }
  {
    Song s(b, false);
    s.move(32.0, true);  // a copy: the first stays whole
    half(s, 36.0, false);
    half(s, 36.0, true);
    s.still(38.1, 67.9);
    half(s, 68.0, true);
    s.still(70.1, 100.0);
    CHECK(s.pan(40.0) == doctest::Approx(0.62).epsilon(0.001));
  }
  {
    Song s(b, true);  // across the clip's end
    s.move(32.0, false);
    s.still(34.0, 51.9);
    half(s, 52.0, true);
    s.still(54.1, 81.9);
    half(s, 84.0, false);
    s.still(84.1, 120.0);
    CHECK(s.strokes().size() == 2);
  }
  {
    Song s(b, false);  // deleted: automation stays where it is, as for every lane
    s.step(ops::deleteClips(s.doc(), std::span(&s.clip, 1)));
    half(s, 36.0, false);
    half(s, 36.0, true);
    CHECK(s.strokes().size() == 1);
  }
  {
    Song s(b, false);  // a band of the user's own with the same automation is a lane like any other
    REQUIRE(s.store.dispatch(SetDeviceSetting{s.eq().bands.at(0).id, std::string(kBandStrokesSetting), std::nullopt}).ok());
    s.move(32.0, false);
    CHECK(s.db(44.0) == doctest::Approx(-6.0).epsilon(0.01));
  }
}

TEST_CASE("VS.5 eq brush: a thin brush plays both limbs of a stroke too, at any strength") {
  // (What is missing counts by its average over a third of an octave: of a thin bell that is a small part of its dB.)
  for (const double octaves : {0.05, 0.07, 0.1, 0.2})
    for (const double db : {-1.0, -3.1, -6.0, 12.0}) {
      CAPTURE(octaves);
      CAPTURE(db);
      BrushMask mask(EqBrush{0.64 * kBeat, octaves, 1.0, db});
      const auto line = [&](double b0, double hz0, double b1, double hz1) {
        for (int k = 0; k <= 60; ++k) mask.moveTo(kAt + (b0 + (b1 - b0) * k / 60.0) * kBeat, hz0 * std::pow(hz1 / hz0, k / 60.0));
      };
      line(0.0, 1000.0, 16.0, 1000.0);
      line(16.0, 1000.0, 16.0, 250.0);
      line(16.0, 250.0, 0.0, 250.0);
      const BrushFit f = fitBrush(mask);
      for (const double hz : {250.0, 1000.0}) CHECK(std::fabs(f.db(kAt + 8.0 * kBeat, hz) - db) < 0.1 + 0.1 * std::fabs(db));
    }
}

TEST_CASE("VS.5 eq brush: where bells overlap a stroke is never much louder than it was painted") {
  std::mt19937 rng(3);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  for (int i = 0; i < 24; ++i) {
    CAPTURE(i);
    const double db = (i % 2 == 0 ? 1.0 : -1.0) * any(9.0, 24.0), beatsPerPx = any(0.004, 0.2), size = any(5.0, 40.0);
    BrushMask mask(EqBrush{size * beatsPerPx * kBeat, size / 60.0, any(0.3, 1.0), db});
    double x = 300.0, y = 300.0;  // a scribble on a picture of 600 px for the ten octaves
    for (int k = 0; k < 120; ++k) {
      x = std::clamp(x + any(-40.0, 40.0), 0.0, 1200.0), y = std::clamp(y + any(-40.0, 40.0), 0.0, 600.0);
      mask.moveTo(kAt + x * beatsPerPx * kBeat, 20.0 * std::exp2((600.0 - y) / 60.2));
    }
    const BrushFit f = fitBrush(mask);
    double most = 0.0;
    for (int s = 0; s < mask.slices(); ++s)
      for (int o = 0; o < 240; ++o) most = std::max(most, std::copysign(1.0, db) * f.db(mask.sliceTick(s), 20.0 * std::exp2(o * 9.97 / 240.0)));
    // (A scribble crosses itself, VS.16, and has no ceiling, VS.49. mask.most() is its loudest row; the top itself lies between two of them, where a
    // pass is as much louder as its bell is from half a row away, and so are all of them together: 1 dB of 24, 9 of 240. The fit has its 1 dB, as ever.)
    const double rows = std::fabs(mask.most()), between = rows * (std::fabs(db) / bellDb(1.0, mask.brush().q(), std::fabs(db), std::exp2(0.5 * mask.rowStep())) - 1.0);
    CHECK(most < rows + 1.0 + (rows > 30.0 ? between : 0.0));
  }
}

TEST_CASE("EQ: the first split to L/R or M/S gives chain B the automation, the strokes and the sidechain of chain A") {
  for (const EqMode mode : {EqMode::LeftRight, EqMode::MidSide}) {
    DocumentStore store;
    const auto doc = [&]() -> const Project& { return *store.current(); };
    const auto run = [&](const ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      const pq::Status st = store.dispatch(e->command);
      REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
      return *e;
    };
    const TrackId track = run(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const TrackId kick = run(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "Kick")).tracks.at(0);
    const DeviceId eq = test_blocks::addModule(store, track, "eq");
    // A dynamic band that hears another track, and a stroke.
    const DeviceId band = eqInfo(doc(), eq)->bands[0][1].group;
    run(ops::setBandDynamic(doc(), store.ids(), band, true));
    Wire source;
    source.noteSource = kick;
    run(ops::setCableSource(doc(), store.ids(), nullptr, bandInfo(doc(), band)->sidechain, std::string(kMainPort), source, {}, ""));
    const double beat = static_cast<double>(kPpq);
    BrushMask mask(EqBrush{beat, 0.5, 1.0, -12.0});
    mask.moveTo(8.0 * beat, 300.0);
    mask.moveTo(12.0 * beat, 900.0);
    run(ops::paintStroke(doc(), store.ids(), PaintTarget{track, eq}, fitBrush(mask)));
    const Snapshot before = store.current();

    run(ops::setEqMode(doc(), store.ids(), eq, mode));
    const EqInfo e = *eqInfo(doc(), eq);
    REQUIRE(e.bands[1].size() == e.bands[0].size());
    const auto laneOf = [&](DeviceId knob) -> const AutomationLane* {
      for (const LanePtr& l : findTrackPtr(doc(), track)->lanes)
        if (knob.valid() && l->param == ParamRef::device(knob, kValueParam)) return l.get();
      return nullptr;
    };
    size_t automated = 0;
    for (size_t i = 0; i < e.bands[0].size(); ++i) {
      const BandInfo &a = e.bands[0][i], &b = e.bands[1][i];
      CHECK(findDevice(doc(), a.group).device->name == findDevice(doc(), b.group).device->name);
      CHECK(a.isDynamic == b.isDynamic);
      for (const auto& [x, y] : {std::pair{a.frequency, b.frequency}, {a.q, b.q}, {a.gain, b.gain}, {a.threshold, b.threshold}}) {
        const AutomationLane *la = laneOf(x), *lb = laneOf(y);
        REQUIRE((la != nullptr) == (lb != nullptr));
        if (la == nullptr) continue;
        ++automated;
        CHECK(la->id != lb->id);
        REQUIRE(la->points.size() == lb->points.size());
        for (size_t n = 0; n < la->points.size(); ++n) {
          CHECK(la->points[n].tick == lb->points[n].tick);
          CHECK(la->points[n].value == lb->points[n].value);
          CHECK(la->points[n].curve == lb->points[n].curve);
        }
      }
      // What each hears: its own chain, and the same other track.
      const auto into = [&](DeviceId to, auto&& from) {
        return std::count_if(wiresOf(doc()).begin(), wiresOf(doc()).end(), [&](const Wire& w) { return to.valid() && w.to == to && !w.normal && from(w); });
      };
      CHECK(into(b.sidechain, [&](const Wire& w) { return w.noteSource == kick; }) == into(a.sidechain, [&](const Wire& w) { return w.noteSource == kick; }));
      CHECK(into(b.listen, [&](const Wire& w) { return w.from == e.chain[1]; }) == (b.listen.valid() ? 1 : 0));
      CHECK(into(b.listen, [&](const Wire& w) { return w.from == e.chain[0]; }) == 0);
    }
    CHECK(automated >= 2);  // the stroke's Gain and Frequency at least
    const auto text = serializeProject(doc());
    REQUIRE(text.ok());
    const auto back = parseProject(*text);
    REQUIRE(back.ok());
    CHECK(*back->project == doc());
    store.undo();
    CHECK(store.current() == before);
  }
}

TEST_CASE("EQ: a new band has a name no other band of the EQ has, also after one was deleted") {
  DocumentStore store;
  const auto doc = [&]() -> const Project& { return *store.current(); };
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId track = run(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
  const DeviceId eq = test_blocks::addModule(store, track, "eq");
  const DeviceId fifth = run(ops::addBand(doc(), store.ids(), eq, 0, 4, 500.0, 3.0)).devices.front();
  run(ops::addBand(doc(), store.ids(), eq, 0, 4, 700.0, 3.0));
  run(ops::removeBand(doc(), store.ids(), fifth));
  run(ops::addBand(doc(), store.ids(), eq, 0, 4, 900.0, 3.0));
  std::vector<std::string> names;
  const EqInfo now = *eqInfo(doc(), eq);
  for (const BandInfo& b : now.bands[0]) names.push_back(findDevice(doc(), b.group).device->name);
  std::sort(names.begin(), names.end());
  CHECK(std::adjacent_find(names.begin(), names.end()) == names.end());
  CHECK(names.back() == "Band 7");
}
