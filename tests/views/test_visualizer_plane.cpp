// VS.25: the EQ as a plane above the 3D land (eq_plane.h), through the real dispatch over a printed song.
//   gain       at random places as high as the EQ's own bands make it: still ones, strokes, dynamic ones; of one EQ of two
//   drawn      the terrain's shader puts it where the projection says
//   scale      6, 12 or 24 dB, the least that holds everything; never another one under a hand; every pass is a deeper dent
//   sums       bands that add up to more than 24 dB are as much higher as there is room, never a flat top, in the pane, in Front too
//   room       in every pane and at every angle land and plane are in it, and the land stays nearly as large as without
//   ends       on the way to Flat it settles, on the way to Front it is the display's curve; off it is the picture without it
//   many       of many bands at once each one's curve in the front edge steps back, not that of the one the hand is at; the plumb lines are no forest
//   edge       its nodes are dragged, wheeled when selected, made by a double-click, and have their menu; the pointer reads it; the land
//              keeps still under a hand
//   cuts       a High Pass and a Low Pass go down to its lower limit and leave its scale alone; they are pulled in from the two ends of its
//              front edge
//   seen through  what lies behind the raised edge is the land's: Marks, the pointer, a double-click; the land keeps its size past a stroke
//   at rest    nothing is worked out, uploaded or drawn; while the song plays one line a slice; a stroke only what is under it
//   (what it costs: test_visualizer_turn.cpp "visualizer turn costs (perf)" and "… on the GPU (perf)")
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "../../src/views/src/panel/eq_plot.h"
#include "../../src/views/src/visualizer/eq_plane.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "pq/document/edit_panels.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/svf_design.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using vtest::apart;
using vtest::centre;
using vtest::kBar;
using vtest::Turned;

namespace {

constexpr double kBarTicks = static_cast<double>(kBar);

// A band that is pushed down on every beat and comes back until the next.
struct Pumping final : BandMotion {
  uint64_t stamped = 1;
  doc::DeviceId band;
  float most = 0.0f;
  size_t at(uint32_t, double tick, std::span<BandMove> out) const override {
    const double beat = kBarTicks / 4.0, since = std::fmod(tick, beat) / beat;
    out[0] = {band, most * static_cast<float>(std::exp(-3.0 * since))};
    return band.valid() ? 1 : 0;
  }
  uint64_t stamp() const noexcept override { return stamped; }
};

// A High Pass or a Low Pass in a track's paint EQ.
doc::DeviceId filterOf(Turned& s, const char* name, dsp::SvfMode type, double hz) {
  doc::ops::PaintBandEdit e;
  e.type = static_cast<uint32_t>(type), e.hz = hz;
  const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.trackOf(name), std::span(&e, 1), "EQ Line");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  return r->devices.at(1);
}

// What an EQ does at one moment to one frequency, band by band; not the way the plane has it (rows, power, means).
double doneBy(const doc::PaintEq& eq, double tick, double hz, double rate, const BandMotion* motion) {
  std::complex<double> all = 1.0;
  BandMove moves[8];
  const size_t n = motion != nullptr ? motion->at(0, tick, moves) : 0;
  for (const doc::PaintBand& b : eq.bands) {
    std::complex<double> h = 1.0;
    timesBandAt(b, tick, rate, std::span(&hz, 1), &h);
    if (b.dynamic) {
      double db = 0.0;
      for (size_t i = 0; i < n; ++i)
        if (moves[i].band == b.id) db = std::fabs(static_cast<double>(moves[i].db));
      h = 1.0 + dsp::bandDynamicsShare(db, b.gain.at(tick)) * (h - 1.0);
    }
    all *= h;
  }
  if (eq.outputKnown) all *= std::pow(10.0, eq.outputDb / 20.0);
  return 20.0 * std::log10(std::abs(1.0 + (eq.mixKnown ? eq.mix : 1.0) * (all - 1.0)));
}

double hzOfCell(uint32_t c) { return static_cast<double>(dsp::sourceRowHz((static_cast<float>(c) + 0.5f) * static_cast<float>(kRows) / static_cast<float>(EqPlane::kCells))); }

// A stroke of the brush across the flat picture, in bars and Hz.
void stroke(Turned& s, double from, double to, double hz, double db, bool boost, double octaves = 0.0) {
  s.brushOf(db, 34.0, 0.7, boost);
  s.d.down(s.flatAt(from * kBarTicks, hz));
  for (int i = 1; i <= 24; ++i) s.d.move(s.flatAt((from + (to - from) * i / 24.0) * kBarTicks, hz * std::exp2(octaves * i / 24.0)));
  s.d.up(s.flatAt(to * kBarTicks, hz * std::exp2(octaves)));
  s.landed();
}

doc::TrackId masterOf(Turned& s) { return s.ctx.doc()->master->id; }
bool on(Turned& s) { return dynamic_cast<const Toggle*>(s.w->find("eq-plane"))->on(); }
const EqPlane& planeOf(Turned& s) { return s.turn().eqPlane(); }

}  // namespace

TEST_CASE("visualizer plane: at 40 random places it is as high as the EQ's gain, of still bands, strokes and dynamic ones") {
  Turned s;
  s.song();
  s.show(6, 14);
  s.ctx.setStartMarker(14 * kBar);
  s.hold(PlotMode::EqBrush);
  stroke(s, 7.0, 10.0, 420.0, 6.0, false, 1.0);
  stroke(s, 9.0, 12.5, 2600.0, 4.0, true, -0.7);
  s.hold(PlotMode::Find);
  (void)s.bellOf(masterOf(s), 90.0, -5.0, 1.4);
  Pumping m;
  m.band = s.bellOf(masterOf(s), 6500.0, -9.0, 1.6), m.most = -9.0f;
  s.dynamic(masterOf(s), m.band, -9.0);
  s.turn().setMotion(&m);
  s.to("turned");
  s.settle();
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), masterOf(s));
  REQUIRE(eq);
  const double each = planeOf(s).frame().each, rate = s.ctx.sampleRate() * eq->oversample;
  std::mt19937 dice(25);
  int still = 0, moving = 0, dynamic = 0;
  double most = 0.0;
  for (int i = 0; i < 40; ++i) {
    // Every third one where the dynamic band is, the others where the strokes and the still one are.
    const double hz0 = i % 3 == 0 ? 6500.0 : i % 3 == 1 ? 420.0 : 90.0;
    const double bar = std::uniform_real_distribution<double>(6.5, 13.5)(dice), hz = hz0 * std::exp2(std::uniform_real_distribution<double>(-1.0, 1.5)(dice));
    const auto slice = static_cast<int64_t>(bar * kBarTicks / each);
    const auto cell = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz)) * static_cast<float>(EqPlane::kCells) / static_cast<float>(kRows));
    REQUIRE(planeOf(s).at(slice).size() == EqPlane::kCells);
    // Over the slice it is not the same everywhere: it has to be one of what there is.
    double lo = 1e9, hi = -1e9;
    for (int k = 0; k <= 32; ++k) {
      const double db = doneBy(*eq, (static_cast<double>(slice) + k / 32.0) * each, hzOfCell(cell), rate, &m);
      lo = std::min(lo, db), hi = std::max(hi, db);
    }
    const auto is = static_cast<double>(planeOf(s).at(slice)[cell]);
    CAPTURE(bar);
    CAPTURE(hz);
    CAPTURE(lo);
    CAPTURE(hi);
    CHECK(is >= lo - 0.1);
    CHECK(is <= hi + 0.1);
    most = std::max(most, std::fabs(is));
    if (std::fabs(is) > 0.5) ++(i % 3 == 0 ? dynamic : i % 3 == 1 ? moving : still);
  }
  CHECK(still >= 4);
  CHECK(moving >= 4);
  CHECK(dynamic >= 4);
  CHECK(most > 3.0);
  // The dynamic one is moved to another frequency: what it did is there from then on.
  doc::ops::PaintBandEdit e;
  e.band = m.band, e.hz = 12000.0;
  const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), masterOf(s), std::span(&e, 1), "EQ Line");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  s.settle(0.1);
  const std::span<const float> now = planeOf(s).at(static_cast<int64_t>(10.0 * kBarTicks / each) + 1);
  REQUIRE_FALSE(now.empty());
  const auto cellOf = [](float hz) { return static_cast<size_t>(dsp::sourceRowOf(hz) * static_cast<float>(EqPlane::kCells) / static_cast<float>(kRows)); };
  CHECK(now[cellOf(12000.0f)] < -5.0f);
  CHECK(now[cellOf(6500.0f)] > -4.0f);
  s.turn().setMotion(nullptr);
}

// VS.26: it is drawn in every frame, and most frames find nothing of it changed.
TEST_CASE("visualizer plane: the front edge's curve is what the EQ does at the playhead, worked out again only while a stroke changes") {
  Turned s;
  s.song();
  s.show(6, 14);
  s.hold(PlotMode::EqBrush);
  stroke(s, 8.0, 9.0, 420.0, 6.0, false, 1.0);
  stroke(s, 10.5, 11.5, 2600.0, 4.0, true, -0.7);
  s.hold(PlotMode::Find);
  (void)s.bellOf(masterOf(s), 90.0, -5.0, 1.4);
  s.to("turned");
  s.settle();
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), masterOf(s));
  REQUIRE(eq);
  const double rate = s.ctx.sampleRate() * eq->oversample;
  s.ctx.play();
  int inStrokes = 0, between = 0;
  bool rested = false;
  uint32_t reads = 0;
  // Along the song, and back to where it was before the first stroke.
  for (int i = 0; i <= 121; ++i) {
    const auto tick = static_cast<Ticks>((i <= 120 ? 7.0 + 5.0 * i / 120.0 : 7.2) * kBarTicks);
    s.transport.setPlayheadTick(tick);
    s.d.advance(1.0 / 144.0);
    REQUIRE(s.turn().window().now == static_cast<double>(tick));
    const std::span<const float> db = s.turn().eqCurve();
    const std::span<const double> hz = s.turn().eqHz();
    REQUIRE(db.size() == hz.size());
    REQUIRE(db.size() > 100);
    double off = 0.0;
    for (size_t k = 0; k < hz.size(); k += 5) off = std::max(off, std::fabs(static_cast<double>(db[k]) - doneBy(*eq, static_cast<double>(tick), hz[k], rate, nullptr)));
    CAPTURE(i);
    CHECK(off < 0.02);
    const bool rests = std::all_of(eq->bands.begin(), eq->bands.end(), [&](const doc::PaintBand& b) { return b.still() || restsAt(b, static_cast<double>(tick)); });
    if (rests && rested) {
      CHECK(s.turn().eqReads() == reads);
      ++between;
    }
    if (!rests) ++inStrokes;
    rested = rests, reads = s.turn().eqReads();
  }
  CHECK(inStrokes > 30);
  CHECK(between > 30);
  s.ctx.togglePlay();
}

// The sound as it came in is added to what all the bands make of it: a dynamic band is worth less where a still one has cut already.
TEST_CASE("visualizer plane: with a Mix a dynamic band over a still one does what the EQ does") {
  for (const double mix : {0.5, 0.8, 1.0}) {
    CAPTURE(mix);
    Turned s;
    s.song();
    s.show(6, 14);
    s.ctx.setStartMarker(14 * kBar);
    (void)s.bellOf(masterOf(s), 1000.0, -9.0, 1.0);
    Pumping m;
    m.band = s.bellOf(masterOf(s), 1300.0, -12.0, 1.4), m.most = -12.0f;
    s.dynamic(masterOf(s), m.band, -12.0);
    const doc::DeviceId id = doc::paintEq(*s.ctx.doc(), masterOf(s))->id;
    const auto r = doc::ops::setGroupMix(*s.ctx.doc(), s.ctx.store().ids(), id, mix);
    REQUIRE(r.ok());
    REQUIRE(s.ctx.store().dispatch(r->command).ok());
    s.turn().setMotion(&m);
    s.to("turned");
    s.settle();
    const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), masterOf(s));
    REQUIRE(eq);
    REQUIRE(eq->mix == doctest::Approx(mix));
    const double each = planeOf(s).frame().each, rate = s.ctx.sampleRate() * eq->oversample;
    double worst = 0.0, deepest = 0.0;
    for (int64_t n = static_cast<int64_t>(7.0 * kBarTicks / each); static_cast<double>(n) * each < 13.0 * kBarTicks; n += 7) {
      const std::span<const float> is = planeOf(s).at(n);
      REQUIRE_FALSE(is.empty());
      for (uint32_t c = 0; c < EqPlane::kCells; ++c) {
        const double db = doneBy(*eq, (static_cast<double>(n) + 0.5) * each, hzOfCell(c), rate, &m);
        worst = std::max(worst, std::fabs(static_cast<double>(is[c]) - db)), deepest = std::min(deepest, db);
      }
    }
    MESSAGE("Mix " << mix << ": down to " << deepest << " dB, at most " << worst << " dB from the EQ");
    CHECK(deepest < -4.0);
    CHECK(worst < 0.15);
    s.turn().setMotion(nullptr);
  }
}

TEST_CASE("visualizer plane: the front edge's EQ alone is in it, not another one on the track; it meets its curve there") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId first = s.bell("Pad", 300.0, -12.0, 1.0);
  REQUIRE(first.valid());
  // Another EQ after it, and that one is what is painted on from here on.
  doc::ops::PaintBandEdit e;
  e.hz = 3000.0, e.gainDb = 5.0, e.q = 1.0;
  const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), {s.trackOf("Pad"), {}, true}, std::span(&e, 1), "EQ Line");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  REQUIRE(doc::paintEqs(*s.ctx.doc(), s.trackOf("Pad")).size() == 2);
  s.to("turned");
  s.settle();
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), {s.trackOf("Pad")});
  REQUIRE(eq);
  const double rate = s.ctx.sampleRate() * eq->oversample;
  const auto slice = static_cast<int64_t>(7.0 * kBarTicks / planeOf(s).frame().each);
  REQUIRE_FALSE(planeOf(s).at(slice).empty());
  double most = 0.0;
  for (uint32_t c = 0; c < EqPlane::kCells; ++c) {
    const double is = doneBy(*eq, 7.0 * kBarTicks, hzOfCell(c), rate, nullptr);
    CHECK(static_cast<double>(planeOf(s).at(slice)[c]) == doctest::Approx(is).epsilon(0.02).scale(1.0));
    most = std::max(most, std::fabs(is));
  }
  // … which has one of the two in it.
  CHECK(static_cast<double>(planeOf(s).most()) == doctest::Approx(most).epsilon(0.03));
}

TEST_CASE("visualizer plane: the terrain draws it where the projection says: a rib goes through its gain") {
  int many = 1;  // bands on top of each other
  SUBCASE("within the scale") {}
  SUBCASE("far beyond it") { many = 3; }
  Turned s(900, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  for (int i = 0; i < many; ++i) {
    (void)s.bellOf(masterOf(s), 700.0, many == 1 ? -10.0 : -14.0, 1.2);
    (void)s.bellOf(masterOf(s), 5000.0, many == 1 ? 8.0 : 15.0, 1.2);
  }
  s.to("turned");
  s.settle();
  s.d.leave();
  s.press("eq-plane");
  s.settle();
  REQUIRE_FALSE(on(s));
  s.d.leave();
  const Image without = s.picture();
  s.press("eq-plane");
  s.settle();
  s.d.leave();
  const Image with = s.picture();
  const plane::Stand& at = s.turn().stand();
  REQUIRE(at.there == 1.0f);
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), masterOf(s));
  REQUIRE(eq);
  const auto light = [&](int x, int y) {
    int sum = 0;
    for (int k = 0; k < 3; ++k) {
      const size_t i = (static_cast<size_t>(y) * with.width + static_cast<size_t>(x)) * 4 + static_cast<size_t>(k);
      sum += std::abs(int{with.rgba[i]} - int{without.rgba[i]});
    }
    return sum;
  };
  // Along the ribs of three bars, `times` as high as it is: at how many places a line is brighter than what is 5 px over and under it.
  const auto seenAt = [&](double times, double least) {
    std::pair<int, int> seen{0, 0};
    for (const double bar : {8.0, 9.0, 10.0})
      for (const double hz : {250.0, 500.0, 700.0, 1000.0, 1800.0, 3500.0, 5000.0, 7000.0}) {
        const double db = doneBy(*eq, bar * kBarTicks, hz, s.ctx.sampleRate() * eq->oversample, nullptr);
        if (std::fabs(db) < least) continue;
        const TurnView::Window& w = s.turn().window();
        const Vec2 p = s.turn().projector()(s.turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))), at.at + static_cast<float>(times) * (at.heightOf(static_cast<float>(db)) - at.at),
                                            static_cast<float>(2.0 * (bar * kBarTicks - w.t0) / (w.t1 - w.t0) - 1.0));
        const int x = static_cast<int>(p.x), y = static_cast<int>(p.y);
        int best = 0, off = 0;
        for (int dy = -2; dy <= 2; ++dy) best = std::max(best, light(x, y + dy));
        for (const int dy : {-6, -5, 5, 6}) off += light(x, y + dy);
        seen.first += best > off / 4 + 12 ? 1 : 0, ++seen.second;
      }
    return seen;
  };
  const auto [right, of] = seenAt(1.0, 0.0);
  CHECK(of == 24);
  CHECK(right >= 20);  // (a plumb line or another rib may pass by)
  // A quarter too high or too low would be seen.
  for (const double wrong : {0.75, 1.25}) {
    const auto [there, all] = seenAt(wrong, 5.0);
    CHECK(all >= 9);
    CHECK(3 * there <= 2 * all);
  }
}

TEST_CASE("visualizer plane: its scale is the least of 6, 12 and 24 dB that holds what is there; a hand keeps it; every pass is a deeper dent") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(0.5, 34.0, 0.7);
  s.to("turned");
  s.settle();
  // With the brush in hand it is there before anything is painted.
  CHECK(s.turn().stand().there == 1.0f);
  CHECK(planeOf(s).most() == 0.0f);
  CHECK(planeOf(s).scale() == 6.0f);
  const auto depth = [&] {
    float most = 0.0f;
    for (int64_t n = planeOf(s).frame().parts.front().first; n <= planeOf(s).frame().parts.back().last; ++n)
      for (const float db : planeOf(s).at(n)) most = std::max(most, std::fabs(db));
    return most;
  };
  // On the land, the button down from one pass to the next pass's end: what is painted is in the plane before it is let go.
  float was = 0.0f;
  for (int pass = 0; pass < 6; ++pass) {
    s.d.down(s.turn().onLand(7.0 * kBarTicks, 700.0));
    for (int i = 1; i <= 16; ++i) s.d.move(s.turn().onLand((7.0 + 3.0 * i / 16.0) * kBarTicks, 700.0));
    s.d.advance(0.05);
    REQUIRE(s.d.render().ok());
    const float now = depth();
    CHECK(now > was + 0.3f);
    // … by some pixels, in this window: 0.5 dB of 6, in 0.4 of the box' height (which goes by the pane, VS.22: here 118 px).
    const Vec2 a = s.turn().place(700.0, 0.0), b = s.turn().place(700.0, -0.5);
    CHECK(b.y - a.y > 3.5f);
    s.d.up(s.turn().onLand(10.0 * kBarTicks, 700.0));
    s.landed();
    s.settle();
    was = depth();
  }
  CHECK(planeOf(s).scale() == 6.0f);
  // Taken from a list of what is there.
  s.hold(PlotMode::Find);
  const doc::DeviceId id = s.bell("Pad", 4000.0, 5.9);
  struct {
    double db;
    float scale;
  } const kSteps[] = {{5.9, 6.0f}, {6.5, 12.0f}, {12.0, 12.0f}, {13.0, 24.0f}, {-24.0, 24.0f}, {-9.0, 12.0f}, {2.0, 6.0f}};
  for (const auto& step : kSteps) {
    CAPTURE(step.db);
    doc::ops::PaintBandEdit e;
    e.band = id, e.gainDb = step.db;
    const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.trackOf("Pad"), std::span(&e, 1), "EQ Line");
    REQUIRE(r.ok());
    REQUIRE(s.ctx.store().dispatch(r->command).ok());
    s.settle(1.5);
    CHECK(planeOf(s).scale() == step.scale);
  }
  // Dragged from 2 to about 14 dB: the scale stays until it is let go, and for a moment after that. (Under the hand a dB is as much out there
  // as it is within the scale.)
  const Vec2 at = *s.turn().nodeOf(id), zero = s.turn().place(4000.0, 0.0), one = s.turn().place(4000.0, 1.0), up{zero.x, zero.y + 14.0f * (one.y - zero.y)};
  s.d.down(at);
  for (int i = 1; i <= 8; ++i) {
    s.d.move({at.x + (up.x - at.x) * static_cast<float>(i) / 8.0f, at.y + (up.y - at.y) * static_cast<float>(i) / 8.0f});
    s.d.advance(0.1);
    REQUIRE(s.d.render().ok());
    CHECK(planeOf(s).scale() == 6.0f);
  }
  // … and the node under the pointer.
  CHECK(std::hypot(s.turn().nodeOf(id)->x - up.x, s.turn().nodeOf(id)->y - up.y) < 1.5f);
  s.d.up(up);
  s.d.advance(0.1);
  CHECK(planeOf(s).scale() == 6.0f);
  s.settle(1.5);
  CHECK(planeOf(s).scale() == 24.0f);
  // What the tool in hand does counts as if it were there.
  s.ctx.store().undo();
  s.settle(1.5);
  CHECK(planeOf(s).scale() == 6.0f);
  s.hold(PlotMode::EqBrush);
  s.brushOf(10.0, 34.0, 0.7);
  s.settle(1.5);
  CHECK(planeOf(s).scale() == 12.0f);
}

TEST_CASE("visualizer plane: flat at 0 dB, and away where the EQ does nothing") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  s.to("turned");
  s.settle();
  // No EQ at all.
  CHECK(on(s));
  CHECK(s.turn().stand().there == 0.0f);
  CHECK(s.turn().stand().at == 0.0f);
  CHECK(s.turn().stand().top == turn::kHeight);
  // A band at 0 dB; then one that does something.
  const doc::DeviceId id = s.bell("Pad", 1000.0, -8.0);
  s.settle(1.5);
  CHECK(s.turn().stand().there == 1.0f);
  CHECK(s.turn().stand().at > turn::kHeight);
  const auto set = [&](double db) {
    doc::ops::PaintBandEdit e;
    e.band = id, e.gainDb = db;
    const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.trackOf("Pad"), std::span(&e, 1), "EQ Line");
    REQUIRE(r.ok());
    REQUIRE(s.ctx.store().dispatch(r->command).ok());
  };
  set(0.0);
  s.settle(0.1);
  CHECK(s.turn().stand().there > 0.9f);  // (not at once)
  s.settle(1.5);
  CHECK(s.turn().stand().there == 0.0f);
  // A stroke: flat before it and behind it.
  s.hold(PlotMode::EqBrush);
  s.to("flat");
  stroke(s, 6.0, 7.0, 800.0, 6.0, false);
  s.hold(PlotMode::Find);
  s.to("turned");
  s.settle();
  CHECK(s.turn().stand().there == 1.0f);
  const double each = planeOf(s).frame().each;
  const auto mostAt = [&](double bar) {
    float most = 0.0f;
    REQUIRE_FALSE(planeOf(s).at(static_cast<int64_t>(bar * kBarTicks / each)).empty());
    for (const float db : planeOf(s).at(static_cast<int64_t>(bar * kBarTicks / each))) most = std::max(most, std::fabs(db));
    return most;
  };
  CHECK(mostAt(6.5) > 5.0f);
  CHECK(mostAt(5.0) == 0.0f);
  CHECK(mostAt(7.8) == 0.0f);
}

TEST_CASE("visualizer plane: it settles towards Flat, is the display's curve in Front, and off it is the picture without it") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -5.0);
  // The law of its place: nothing jumps on the way.
  EqPlane p;
  p.setOn(true);
  s.to("turned");
  s.settle();
  const EqPlane& is = planeOf(s);
  constexpr float kPerDb = 0.0222f;
  plane::Stand was = is.stand(0.0f, 0.0f, kPerDb);
  CHECK(was.at == 0.0f);
  CHECK(was.there == 0.0f);
  CHECK(was.perDb == kPerDb);
  CHECK(was.top == turn::kHeight);
  for (int i = 1; i <= 200; ++i) {  // Flat to 3D, 3D to Front
    const plane::Stand now = i <= 100 ? is.stand(static_cast<float>(i) / 100.0f, 0.0f, kPerDb) : is.stand(1.0f, static_cast<float>(i - 100) / 100.0f, kPerDb);
    CHECK(std::fabs(now.at - was.at) < 0.03f);
    CHECK(std::fabs(now.there - was.there) < 0.06f);
    CHECK(std::fabs(now.top - was.top) < 0.03f);
    CHECK(now.at <= was.at + (i <= 100 ? 1.0f : 0.0f));
    was = now;
  }
  CHECK(was.at == 0.0f);
  CHECK(was.there == 0.0f);
  CHECK(was.perDb == doctest::Approx(kPerDb));
  CHECK(was.top == doctest::Approx(turn::kHeight));
  // In Front the node is where it is without a plane.
  s.to("front");
  s.settle();
  const Vec2 node = *s.turn().nodeOf(id);
  const Image with = s.picture();
  s.to("turned");
  s.press("eq-plane");
  s.settle();
  REQUIRE_FALSE(on(s));
  CHECK(s.turn().stand().at == 0.0f);
  CHECK(s.turn().stand().top == turn::kHeight);
  CHECK(s.turn().terrain().sheet() == 0);
  CHECK_FALSE(s.ctx.viewPrefs().visualizerPlane);
  s.to("front");
  s.settle();
  CHECK(std::hypot(s.turn().nodeOf(id)->x - node.x, s.turn().nodeOf(id)->y - node.y) < 0.01f);
  s.d.leave();
  const auto [most, mean] = apart(with, s.picture(), s.w->print().rect());
  CHECK(most <= 2);
  CHECK(mean < 0.01);
}

TEST_CASE("visualizer plane: in every pane and at every angle it is in the pane with the land, which stays nearly as large; a dB is seen in a low one too") {
  const struct {
    uint32_t w, h;
    float px;  // of 1 dB, at the least scale, where 3D opens
  } kPanes[] = {{940, 380, 5.0f}, {1100, 640, 6.0f}, {620, 760, 9.0f}};
  for (const auto& pane : kPanes) {
    CAPTURE(pane.w);
    Turned s(pane.w, pane.h);
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    s.alone("Pad");
    (void)s.bell("Pad", 700.0, -5.0);
    s.to("turned");
    const cam3d::Pose home = s.home();
    const auto wide = [&] {
      const turn::Lens& p = s.turn().projector();
      const Vec2 a = p(-1.0f, -turn::kHeight, 1.0f), b = p(1.0f, -turn::kHeight, 1.0f);
      return std::hypot(b.x - a.x, b.y - a.y);
    };
    // The lens alone here, off and on: how it is drawn is another test's.
    for (const cam3d::Pose pose : {home, cam3d::Pose{home.yaw, 58.0f}, cam3d::Pose{home.yaw + 12.0f, 76.0f}, cam3d::Pose{24.0f, 6.0f}, cam3d::Pose{-32.0f, 24.0f}, cam3d::Pose{55.0f, 40.0f}}) {
      CAPTURE(pose.yaw);
      CAPTURE(pose.pitch);
      s.turn().setPlaneOn(false);
      s.to("flat");
      s.to("turned");
      if (!(pose == home)) s.turnTo(pose);
      s.settle();
      REQUIRE(s.turn().stand().there == 0.0f);
      const float alone = wide();
      s.turn().setPlaneOn(true);
      s.settle();
      const plane::Stand& st = s.turn().stand();
      REQUIRE(st.there > 0.9f);  // (from low down it is a little on its way to the display's curve)
      CHECK(wide() >= 0.84f * alone);
      const turn::Lens& p = s.turn().projector();
      const Rect r = s.turn().rect().toRect();
      for (const float F : {-1.0f, 1.0f})
        for (const float T : {-1.0f, 1.0f})
          for (const float H : {-turn::kHeight, st.at - 6.0f * st.perDb, st.at + 6.0f * st.perDb}) {
            if (!(pose == home)) continue;  // (VS.28: turned by hand it stays as large as it is, and may stand out of a low pane)
            const Vec2 v = p(F, H, T);
            CHECK(v.x >= r.x0);
            CHECK(v.x <= r.x1);
            CHECK(v.y >= r.y0);
            CHECK(v.y <= r.y1);
          }
      if (pose == home) {
        REQUIRE(planeOf(s).scale() == 6.0f);
        CHECK(p(0.0f, st.at - st.perDb, 1.0f).y - p(0.0f, st.at, 1.0f).y >= pane.px);
      }
    }
  }
}

TEST_CASE("visualizer plane: its button works in 3D alone and says why; the choice is kept") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  (void)s.bell("Pad", 1000.0, -5.0);
  auto* button = dynamic_cast<Toggle*>(s.w->find("eq-plane"));
  REQUIRE(button != nullptr);
  CHECK(button->on());
  CHECK_FALSE(button->enabled());
  CHECK(button->info().body.find("from above") != std::string::npos);
  s.press("eq-plane");  // (greyed: nothing happens)
  CHECK(button->on());
  CHECK(s.ctx.viewPrefs().visualizerPlane);
  s.to("turned");
  CHECK(button->enabled());
  s.settle();
  CHECK(s.turn().stand().there == 1.0f);
  s.press("eq-plane");
  CHECK_FALSE(button->on());
  CHECK_FALSE(s.ctx.viewPrefs().visualizerPlane);
  s.settle();
  CHECK(s.turn().stand().there == 0.0f);
  s.press("eq-plane");
  s.settle();
  CHECK(s.turn().stand().there == 1.0f);
  s.press("eq-plane");
  s.to("front");
  CHECK_FALSE(button->enabled());
  CHECK(button->info().body.find("from the front") != std::string::npos);
  // Another window: as it was left.
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  s.show(4, 12);
  CHECK_FALSE(dynamic_cast<Toggle*>(s.w->find("eq-plane"))->on());
}

TEST_CASE("visualizer plane: its front edge is the EQ: nodes are dragged up there, wheeled when selected, made by a double-click, and have their menu") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -4.0);
  s.to("turned");
  s.settle();
  REQUIRE(s.turn().stand().there == 1.0f);
  const auto band = [&](doc::DeviceId of) {
    for (const doc::PaintBand& b : s.bandsOf("Pad"))
      if (b.id == of) return b;
    FAIL("the band is gone");
    return doc::PaintBand{};
  };
  // It is above the land, on the curve: as high as its gain.
  const Vec2 at = *s.turn().nodeOf(id), zero = s.turn().place(1000.0, 0.0);
  CHECK(at.y > zero.y + 5.0f);
  float F = 0.0f, H = 0.0f;
  REQUIRE(turn::onPlane(s.turn().projector(), at, static_cast<float>(2.0 * (8.0 * kBarTicks - s.turn().window().t0) / (s.turn().window().t1 - s.turn().window().t0) - 1.0), F, H));
  CHECK((H - s.turn().stand().at) / s.turn().stand().perDb == doctest::Approx(-4.0).epsilon(0.02));
  const double q = band(id).q.at(0.0);
  // Dragged: one undo step, and it ends under the pointer.
  s.settle(0.1);
  const size_t steps = s.steps();
  const Vec2 from = *s.turn().nodeOf(id), to = s.turn().place(2500.0, 3.0);
  s.d.down(from);
  s.d.move({0.5f * (from.x + to.x), 0.5f * (from.y + to.y)});
  s.d.move(to);
  s.d.up(to);
  s.settle(0.1);
  CHECK(s.steps() == steps + 1);
  CHECK(band(id).frequency.at(0.0) == doctest::Approx(2500.0).epsilon(0.03));
  CHECK(band(id).gain.at(0.0) == doctest::Approx(3.0).epsilon(0.05));
  CHECK(s.w->lines().selected() == id);
  s.settle();
  const Vec2 now = *s.turn().nodeOf(id);
  s.d.move(now);
  s.d.wheel(now, 1.0f);
  CHECK(band(id).q.at(0.0) > q);
  // Double-click on the edge: a band there; in the front wall under it: none.
  const size_t many = s.bandsOf("Pad").size();
  const Vec2 free = s.turn().place(200.0, 2.0);
  s.d.doubleClick(free);
  s.settle(0.1);
  REQUIRE(s.bandsOf("Pad").size() == many + 1);
  CHECK(band(s.w->lines().selected()).frequency.at(0.0) == doctest::Approx(200.0).epsilon(0.03));
  CHECK(band(s.w->lines().selected()).gain.at(0.0) == doctest::Approx(2.0).epsilon(0.08));
  s.settle();
  const Vec2 wall = s.turn().projector()(s.turn().across().at(static_cast<double>(dsp::sourceRowOf(5000.0f))), -0.4f, 1.0f);
  s.d.doubleClick(wall);
  s.settle(0.1);
  CHECK(s.bandsOf("Pad").size() == many + 1);
  s.settle();
  s.d.click(*s.turn().nodeOf(id), mod::kNone, PointerButton::Right);
  s.d.advance(0.1);
  const auto* menu = dynamic_cast<Menu*>(s.layer->top());
  REQUIRE(menu != nullptr);
  CHECK(menu->items().front().label == "Type");
  s.d.press("Escape");
}

TEST_CASE("visualizer plane: a High Pass and a Low Pass fall to its lower limit, and what bands with a gain do is as high as without them") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  (void)s.bell("Pad", 1000.0, -4.0);
  s.to("turned");
  s.settle();
  const auto heightAt = [&](double hz) {  // of the front edge's curve, dB as it is drawn
    const plane::Stand& st = s.turn().stand();
    const auto cell = static_cast<size_t>(std::lround(dsp::sourceRowOf(static_cast<float>(hz)) * static_cast<double>(EqPlane::kCells) / kRows - 0.5));
    return (st.heightOf(planeOf(s).at(planeOf(s).frame().parts.back().last - 1)[cell]) - st.at) / st.perDb;
  };
  REQUIRE(planeOf(s).scale() == 6.0f);
  const float dent = heightAt(1000.0), most = planeOf(s).most(), perDb = s.turn().stand().perDb;
  CHECK(dent == doctest::Approx(-4.0).epsilon(0.03));
  const doc::DeviceId high = filterOf(s, "Pad", dsp::SvfMode::Highpass, 120.0), low = filterOf(s, "Pad", dsp::SvfMode::Lowpass, 8000.0);
  s.settle();
  CHECK(planeOf(s).scale() == 6.0f);
  CHECK(planeOf(s).most() == doctest::Approx(most).epsilon(0.05));
  CHECK(s.turn().stand().perDb == perDb);
  CHECK(heightAt(1000.0) == doctest::Approx(dent).epsilon(0.08));
  CHECK(heightAt(120.0) == doctest::Approx(-3.0).epsilon(0.1));
  CHECK(heightAt(8000.0) == doctest::Approx(-3.0).epsilon(0.15));
  // No further than into the room under the scale, and that is above the land and in the pane; the further it falls the lower it is.
  const float foot = (s.turn().stand().foot() - s.turn().stand().at) / perDb;
  CHECK(heightAt(60.0) < -6.0);
  CHECK(heightAt(40.0) < heightAt(60.0));
  CHECK(heightAt(25.0) < heightAt(40.0));
  CHECK(heightAt(25.0) > foot);
  CHECK(foot > -8.0f);
  CHECK(s.turn().stand().foot() > 0.5f * turn::kHeight);
  const Rect pane = s.w->print().rect().toRect();
  for (const float F : {-1.0f, 1.0f}) {
    const Vec2 p = s.turn().projector()(F, s.turn().stand().heightOf(-60.0f), 1.0f);
    CHECK((p.x > pane.x0 && p.x < pane.x1 && p.y > pane.y0 && p.y < pane.y1));
  }
  // Their nodes stand on it.
  for (const doc::DeviceId id : {high, low}) {
    const Vec2 at = *s.turn().nodeOf(id), on = s.turn().place(id == high ? 120.0 : 8000.0, -3.0);
    CHECK(std::hypot(at.x - on.x, at.y - on.y) < 6.0f);
  }
  // A deep one beside a filter needs the scale it needs: a filter takes nothing from it.
  (void)s.bell("Pad", 60.0, -11.0);
  s.settle();
  CHECK(planeOf(s).scale() == 12.0f);
  CHECK(s.turn().stand().even == doctest::Approx(12.0f * s.turn().stand().perDb));
}

TEST_CASE("visualizer plane: bands that add up to more than 24 dB have no flat top: higher is higher, in the pane, and what is there of 6 dB is as high as ever") {
  Turned s(1100, 640);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  (void)s.bell("Pad", 150.0, 20.0, 1.4);
  (void)s.bell("Pad", 6000.0, 6.0, 1.4);
  s.to("turned");
  s.settle();
  REQUIRE(planeOf(s).scale() == 24.0f);
  const auto high = [&](double hz, double db) { return s.turn().place(hz, 0.0).y - s.turn().place(hz, db).y; };
  const float of6 = high(6000.0, 6.0), of24 = high(1000.0, 24.0), box = s.turn().stand().top;
  std::vector<doc::DeviceId> on;
  float was = 0.0f;
  for (int i = 1; i <= 6; ++i) {  // to 84 dB
    on.push_back(s.bell("Pad", 1000.0, 14.0, 1.0));
    s.settle(1.5);
    CAPTURE(i);
    CHECK(planeOf(s).scale() == 24.0f);
    // The front edge as it is drawn: one peak at 1 kHz, falling on both sides from the first cell on.
    const std::span<const float> db = planeOf(s).at(planeOf(s).frame().parts.back().last - 1);
    REQUIRE_FALSE(db.empty());
    const auto top = static_cast<size_t>(std::lround(dsp::sourceRowOf(1000.0f) * static_cast<double>(EqPlane::kCells) / kRows - 0.5));
    CHECK(db[top] == doctest::Approx(14.0 * i).epsilon(0.05));
    const auto px = [&](size_t c) { return high(hzOfCell(static_cast<uint32_t>(c)), static_cast<double>(db[c])); };
    for (size_t k = 3; k <= 12; k += 3) {
      CHECK(px(top - k) < px(top - k + 3) - 0.4f);
      CHECK(px(top + k) < px(top + k - 3) - 0.4f);
    }
    // (The box is higher for it, and the land smaller, only while something is up there.)
    CHECK(s.turn().stand().top == doctest::Approx(box + (i == 1 ? 0.0f : 0.27f)).epsilon(0.01));
    const float now = high(1000.0, 14.0 * i);
    CHECK(now > was + (i <= 4 ? 5.0f : 1.0f));  // (closer and closer together, but never less than a pixel)
    was = now;
    // All of the plane is in the pane, also at the back.
    const Rect pane = s.turn().rect().toRect();
    for (const float F : {-1.0f, 1.0f})
      for (const float T : {-1.0f, 1.0f}) CHECK(s.turn().projector()(F, s.turn().stand().heightOf(static_cast<float>(14 * i)), T).y > pane.y0);
  }
  CHECK(was > 1.45f * of24);
  CHECK(high(6000.0, 6.0) > 0.94f * of6);
  // Painted on it, the land and all of the plane stay where they are under the hand.
  s.hold(PlotMode::EqBrush);
  s.brushOf(8.0, 34.0, 0.7, true);
  s.settle();
  const plane::Stand still = s.turn().stand();
  s.d.down(s.turn().onLand(7.0 * kBarTicks, 1000.0));
  for (int i = 1; i <= 12; ++i) {
    s.d.move(s.turn().onLand((7.0 + 3.0 * i / 12.0) * kBarTicks, 1000.0));
    s.d.advance(0.05);
    REQUIRE(s.d.render().ok());
    const plane::Stand& st = s.turn().stand();
    CHECK((st.at == still.at && st.perDb == still.perDb && st.even == still.even && st.over == still.over && st.top == still.top));
  }
  s.d.up(s.turn().onLand(10.0 * kBarTicks, 1000.0));
  s.landed();
  s.hold(PlotMode::Find);
  // From the front its axis widens as far as it has to, and is ±24 dB again without them.
  s.to("front");
  s.settle(1.5);
  CHECK(planeOf(s).axis() == 96.0);
  const Rect pane = s.turn().rect().toRect();
  CHECK(s.turn().place(1000.0, 84.0).y > pane.y0);
  CHECK(high(1000.0, 24.0) == doctest::Approx(high(1000.0, 48.0) / 2.0f).epsilon(0.01));
  for (const doc::DeviceId id : on) REQUIRE(s.w->lines().remove(id));
  s.settle(1.5);
  CHECK(planeOf(s).axis() == 24.0);
  CHECK(high(1000.0, 24.0) == doctest::Approx(0.92f * 0.5f * (s.turn().projector()(0.0f, -turn::kHeight, 1.0f).y - s.turn().projector()(0.0f, turn::kHeight, 1.0f).y)).epsilon(0.01));
  // Opened over a sum like that it is as wide from the first look on, and does not widen before one's eyes.
  s.to("flat");
  for (int i = 0; i < 6; ++i) REQUIRE(s.bell("Pad", 1000.0, 14.0, 1.0).valid());
  s.settle(1.5);
  s.press("front");
  for (int i = 0; i < 10; ++i) {
    REQUIRE(s.d.render().ok());
    s.d.advance(0.02);
  }
  CHECK(planeOf(s).axis() == 96.0);
}

TEST_CASE("visualizer plane: a High Pass and a Low Pass are pulled in from the ends of the front edge, and go when they are back there") {
  for (const bool plane : {true, false}) {
    for (const char* mode : {"turned", "front"}) {
      if (!plane && std::string_view(mode) == "front") continue;
      CAPTURE(plane);
      CAPTURE(mode);
      Turned s;
      s.two();
      s.show(4, 12);
      s.alone("Pad");
      s.turn().setPlaneOn(plane);
      s.to(mode);
      s.settle();
      const auto pass = [&](EqLines::End e) { return s.w->lines().filterAt(e); };
      const auto endAt = [&](EqLines::End e) { return s.turn().endPlace(e); };
      const auto says = [&](std::string_view what) {
        for (const PointerLine& l : s.turn().pointerLines())
          if (l.text.starts_with(what)) return true;
        return false;
      };
      struct Way {
        EqLines::End end;
        double to, then;
        const char* name;
      };
      REQUIRE(s.bandsOf("Pad").empty());
      for (const Way& way : {Way{EqLines::End::Low, 150.0, 90.0, "High-pass"}, Way{EqLines::End::High, 5000.0, 9000.0, "Low-pass"}}) {
        CAPTURE(way.name);
        const size_t many = s.bandsOf("Pad").size(), steps = s.steps();
        // Pointed at: its name, and nothing is made.
        s.d.move(s.turn().place(1000.0, 0.0));
        s.settle(0.1);
        CHECK(!says(way.name));
        s.d.move(endAt(way.end));
        s.settle(0.1);
        CHECK(says(way.name));
        CHECK(s.steps() == steps);
        // … round its place alone: further down the edge's line is the land's, and a tool's.
        s.d.move({endAt(way.end).x, endAt(way.end).y + 24.0f});
        s.settle(0.1);
        CHECK(!says(way.name));
        // Pulled in: under the pointer, one step.
        s.d.down(endAt(way.end));
        CHECK(pass(way.end) == nullptr);
        s.d.move(s.turn().place(way.end == EqLines::End::Low ? 60.0 : 12000.0, 0.0));
        s.d.advance(0.05);
        REQUIRE(pass(way.end) != nullptr);
        for (int i = 1; i <= 8; ++i) s.d.move(s.turn().place(way.to, 0.0)), s.d.advance(0.02);
        CHECK(pass(way.end)->frequency.at(0.0) == doctest::Approx(way.to).epsilon(0.03));
        s.d.up(s.turn().place(way.to, 0.0));
        s.settle();
        CHECK(s.steps() == steps + 1);
        CHECK(s.bandsOf("Pad").size() == many + 1);
        REQUIRE(pass(way.end) != nullptr);
        const doc::DeviceId id = pass(way.end)->id;
        CHECK(s.w->lines().selected() == id);
        // From the end again: the same one, not a second.
        s.d.down(endAt(way.end));
        s.d.move(s.turn().place(way.then, 0.0));
        s.d.advance(0.05);
        s.d.up(s.turn().place(way.then, 0.0));
        s.settle();
        CHECK(s.steps() == steps + 2);
        CHECK(s.bandsOf("Pad").size() == many + 1);
        REQUIRE(pass(way.end) != nullptr);
        CHECK(pass(way.end)->id == id);
        CHECK(pass(way.end)->frequency.at(0.0) == doctest::Approx(way.then).epsilon(0.03));
        // Its node: dragged as any, the wheel is its slope, a right click its menu.
        REQUIRE(s.turn().nodeOf(id).has_value());
        const Vec2 node = *s.turn().nodeOf(id);
        s.d.down(node);
        const Vec2 on = s.turn().place(way.to, 0.0), was = s.turn().place(way.then, 0.0);
        s.d.move({node.x + on.x - was.x, node.y + on.y - was.y});
        s.d.up({node.x + on.x - was.x, node.y + on.y - was.y});
        s.settle();
        CHECK(pass(way.end)->frequency.at(0.0) == doctest::Approx(way.to).epsilon(0.1));
        CHECK(s.steps() == steps + 3);
        const uint32_t stages = pass(way.end)->stages;
        const double q = pass(way.end)->q.at(0.0);
        s.d.move(*s.turn().nodeOf(id));
        s.d.wheel(*s.turn().nodeOf(id), 1.0f);
        s.settle(0.1);
        CHECK(pass(way.end)->stages == stages + 1);
        CHECK(pass(way.end)->q.at(0.0) == q);
        s.d.click(*s.turn().nodeOf(id), mod::kNone, PointerButton::Right);
        s.d.advance(0.1);
        const auto* menu = dynamic_cast<Menu*>(s.layer->top());
        REQUIRE(menu != nullptr);
        CHECK(menu->items().front().label == "Type");
        s.d.press({key::kEscape, mod::kNone});
        s.settle();
        // Esc while it is pulled: as it was.
        const size_t before = s.steps();
        s.d.down(endAt(way.end));
        s.d.move(s.turn().place(700.0, 0.0));
        s.d.advance(0.05);
        CHECK(pass(way.end)->frequency.at(0.0) == doctest::Approx(700.0).epsilon(0.03));
        s.d.press({key::kEscape, mod::kNone});
        s.d.up(s.turn().place(700.0, 0.0));
        s.settle(0.1);
        CHECK(s.steps() == before);
        CHECK(pass(way.end)->frequency.at(0.0) == doctest::Approx(way.to).epsilon(0.1));
        // A click on the end of one that is there does nothing to it, a shaky one neither.
        s.d.down(endAt(way.end));
        s.d.move({endAt(way.end).x + 1.0f, endAt(way.end).y});
        s.d.up({endAt(way.end).x + 1.0f, endAt(way.end).y});
        s.settle(0.1);
        CHECK(s.steps() == before);
        REQUIRE(pass(way.end) != nullptr);
        // Its node dragged back to the end: gone, one step; in again in the same press: there.
        const Vec2 grip = *s.turn().nodeOf(id);
        s.d.down(grip);
        s.d.move({0.5f * (grip.x + endAt(way.end).x), 0.5f * (grip.y + endAt(way.end).y)});
        s.d.advance(0.05);
        CHECK(pass(way.end) != nullptr);
        s.d.move(endAt(way.end));
        s.d.advance(0.05);
        CHECK(pass(way.end) == nullptr);
        s.d.move(s.turn().place(way.to, 0.0));
        s.d.advance(0.05);
        CHECK(pass(way.end) != nullptr);
        s.d.move(endAt(way.end));
        s.d.advance(0.05);
        s.d.up(endAt(way.end));
        s.settle();
        CHECK(pass(way.end) == nullptr);
        CHECK(s.steps() == before + 1);
        CHECK(s.bandsOf("Pad").size() == many);
        // A click: where a filter is of use at once. It stays for the other end's turn.
        s.d.click(endAt(way.end));
        s.settle();
        REQUIRE(pass(way.end) != nullptr);
        CHECK(pass(way.end)->frequency.at(0.0) == doctest::Approx(EqLines::kPulledHz[static_cast<size_t>(way.end)]).epsilon(0.001));
        CHECK(s.steps() == before + 2);
      }
      CHECK(s.bandsOf("Pad").size() == 2);
    }
  }
}

TEST_CASE("visualizer plane: under it Marks does what it does without it, also for the EQs that are not the plane's") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  stroke(s, 5.0, 8.0, 400.0, 12.0, false);
  (void)s.bell("Pad", 2000.0, 9.0);
  s.hold(PlotMode::Find);
  s.to("turned");
  // On against off, by its button: the picture's places that are clearly another colour.
  const auto told = [&] {
    std::array<Image, 2> p;
    for (Image& x : p) {
      s.d.leave();
      s.settle(1.0);
      x = s.picture();
      s.press("marks");
    }
    int many = 0;
    const IRect r = s.w->print().rect();
    for (int32_t y = r.y; y < r.bottom(); ++y)
      for (int32_t x = r.x; x < r.right(); ++x) {
        int sum = 0;
        for (size_t k = 0; k < 3; ++k) {
          const size_t at = (static_cast<size_t>(y) * p[0].width + static_cast<size_t>(x)) * 4 + k;
          sum += std::abs(int{p[0].rgba[at]} - int{p[1].rgba[at]});
        }
        many += sum > 45 ? 1 : 0;
      }
    return many;
  };
  for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline, MarkLook::Contours}) {
    CAPTURE(static_cast<int>(look));
    s.w->setMarks(look);
    s.turn().setPlaneOn(false);
    const int without = told();
    s.turn().setPlaneOn(true);
    const int with = told();
    CHECK(without > 1000);
    CHECK(with > 300);  // (fewer: the land is smaller there and has the plane's shade; without the marks' veil and outlines some 80)
  }
  s.w->setMarks(MarkLook::Cloud);
  // Both tracks: the plane is the master's, which has no EQ yet; what the Pad's EQ does is told by the marks alone.
  s.alone("Pad");
  const int before = told();
  s.hold(PlotMode::EqBrush);
  s.settle();
  REQUIRE(s.turn().stand().there == 1.0f);
  CHECK(planeOf(s).most() == 0.0f);
  CHECK(3 * told() > before);
}

TEST_CASE("visualizer plane: while the song plays past a stroke the land stays as large as it is") {
  Turned s(1500, 700);
  s.two();
  s.show(0, 8);
  s.ctx.setStartMarker(8 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  stroke(s, 1.0, 2.0, 500.0, 6.0, false);
  s.hold(PlotMode::Find);
  s.to("turned");
  s.settle();
  REQUIRE(s.turn().stand().there == 1.0f);
  const auto wide = [&] { return s.turn().projector()(1.0f, -turn::kHeight, 1.0f).x - s.turn().projector()(-1.0f, -turn::kHeight, 1.0f).x; };
  const float was = wide();
  s.w->print().setRuns(true), s.w->print().setAhead(false);
  s.ctx.play();
  bool gone = false;
  for (int f = 0; f < 240; ++f) {
    s.transport.setPlayheadTick(static_cast<Ticks>((8.0 + f / 60.0) * kBarTicks));
    s.d.advance(1.0 / 60.0);
    REQUIRE(s.d.render().ok());
    CHECK(std::fabs(wide() - was) < 0.01f);
    gone = gone || planeOf(s).most() == 0.0f;
  }
  CHECK(gone);  // (nothing of it is in the box any more)
  CHECK(s.turn().stand().there == 1.0f);
}

TEST_CASE("visualizer plane: the pointer reads the front edge up there too, and the land keeps still under a hand") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.to("turned");
  CHECK(s.turn().stand().there == 0.0f);  // (nothing to show)
  // Before the first stroke: a tool in hand brings it up, so that the stroke does not.
  s.hold(PlotMode::EqBrush);
  s.brushOf(3.0, 34.0, 0.7);
  s.d.advance(0.15);
  REQUIRE(s.d.render().ok());
  s.d.advance(0.15);
  REQUIRE(s.d.render().ok());
  CHECK(s.turn().stand().there == 1.0f);
  s.settle();
  const auto stands = [&] {
    const turn::Lens& p = s.turn().projector();
    return std::array<Vec2, 3>{p(-1.0f, -turn::kHeight, -1.0f), p(1.0f, -turn::kHeight, 1.0f), p(0.0f, s.turn().stand().at, 0.0f)};
  };
  const std::array<Vec2, 3> before = stands();
  const auto still = [&] {
    const std::array<Vec2, 3> now = stands();
    for (size_t i = 0; i < now.size(); ++i)
      if (std::hypot(now[i].x - before[i].x, now[i].y - before[i].y) > 0.01f) return false;
    return true;
  };
  const Vec2 a = s.turn().onLand(8.0 * kBarTicks, 500.0), b = s.turn().onLand(10.0 * kBarTicks, 900.0);
  s.d.down(a);
  for (int i = 1; i <= 20; ++i) {
    const float x = static_cast<float>(i) / 20.0f;
    s.d.move({a.x + (b.x - a.x) * x, a.y + (b.y - a.y) * x});
    s.d.advance(0.05);
    REQUIRE(s.d.render().ok());
    CHECK(still());
  }
  CHECK(planeOf(s).most() == doctest::Approx(3.0).epsilon(0.2));  // (it is there while it is painted)
  s.d.up(b);
  s.landed();
  s.hold(PlotMode::Find);
  s.settle();
  // At the raised edge's curve, higher than the land's box: which frequency that is. (4 dB over it until the land behind had its say there: the next case.)
  const Vec2 edge = s.turn().place(3000.0, 1.5);
  REQUIRE(s.turn().stand().at + 1.5f * s.turn().stand().perDb > turn::kHeight);
  s.d.move({edge.x + 1.0f, edge.y});
  REQUIRE_FALSE(s.turn().pointerLines().empty());
  const std::string says = s.turn().pointerLines().back().text;
  CAPTURE(says);
  CHECK(std::strtod(says.c_str(), nullptr) == doctest::Approx(3.0).epsilon(0.04));
  CHECK(says.find("kHz") != std::string::npos);
}

TEST_CASE("visualizer plane: what is seen through the raised front edge is the land: the pointer reads it, and a double-click makes no band there") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  (void)s.bell("Pad", 30.0, -5.0, 4.0);  // (the curve is at 0 dB over the land)
  s.to("turned");
  const auto T = [&] { return static_cast<float>(2.0 * (12.0 * kBarTicks - s.turn().window().t0) / (s.turn().window().t1 - s.turn().window().t0) - 1.0); };
  // The land's places that lie in the raised front edge as well, but not at its curve: each is read as the place it is.
  s.settle();
  REQUIRE(s.turn().stand().there == 1.0f);
  int right = 0, of = 0;
  Vec2 away{};
  for (double bar = 4.25; bar < 11.8; bar += 0.25)
    for (double hz = 120.0; hz < 7000.0; hz *= 1.25) {
      const Vec2 p = s.turn().onLand(bar * kBarTicks, hz);
      float F = 0.0f, H = 0.0f;
      if (!turn::onPlane(s.turn().projector(), p, T(), F, H) || std::fabs(F) > 1.0f || H <= turn::kHeight || H > s.turn().stand().top || !vtest::inSight(s, bar * kBarTicks, hz)) continue;
      if (std::fabs(s.turn().projector()(F, s.turn().stand().at, T()).y - p.y) < 28.0f) continue;
      s.d.move(p);
      ++of, away = p;
      right += std::any_of(s.turn().pointerLines().begin(), s.turn().pointerLines().end(), [&](const auto& line) {
        const double is = std::strtod(line.text.c_str(), nullptr) * (line.text.find("kHz") != std::string::npos ? 1000.0 : 1.0);
        return is > 0.0 && std::fabs(std::log2(is / hz)) < 0.06;
      }) ? 1 : 0;
    }
  CAPTURE(of);
  CHECK(of > 15);
  CHECK(20 * right >= 19 * of);
  const size_t bands = s.bandsOf("Pad").size();
  s.d.doubleClick(away);
  s.settle(0.1);
  CHECK(s.bandsOf("Pad").size() == bands);
}

// Turned so low that the plane is seen from underneath, the ridges in front stand before its far part: no dent back there may tint them.
TEST_CASE("visualizer plane: seen from low down its far part lies behind the ridges in front, seen from above before all of the land") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  // The land in front higher than the dent's lowest place, or nothing of it is behind a ridge: by bands and strokes, as all strokes together
  // do no more than 24 dB (VS.16).
  for (const double hz : {160.0, 500.0}) REQUIRE(s.bell("Pad", hz, 18.0, 0.7).valid());
  s.hold(PlotMode::EqBrush);
  for (const double hz : {160.0, 500.0}) stroke(s, 8.2, 11.8, hz, 23.0, true);
  s.hold(PlotMode::EqBrush);
  s.to("turned");
  s.w->setMarks(MarkLook::Off);
  const auto pictures = [&] {
    std::array<Image, 2> out;
    for (size_t i = 0; i < out.size(); ++i) {
      s.turnTo(i == 0 ? cam3d::Pose{33.0f, 32.0f} : cam3d::Pose{40.0f, 2.0f});
      for (size_t k = 0; k < 2 * i; ++k) s.d.wheel(s.middle(), 1.0f);  // (ridges high enough to tell a pixel on them from one beside them)
      s.d.leave();
      s.settle(1.0);
      REQUIRE(s.turn().stand().there == 1.0f);
      REQUIRE(planeOf(s).scale() == 24.0f);
      out[i] = s.picture();
    }
    return out;
  };
  const std::array<Image, 2> flat = pictures();
  s.to("flat");
  s.hold(PlotMode::EqBrush);
  for (const double hz : {2500.0, 4200.0}) stroke(s, 4.0, 6.3, hz, 23.0, false);  // far back
  s.hold(PlotMode::EqBrush);
  s.to("turned");
  const std::array<Image, 2> dent = pictures();
  CHECK(apart(flat[0], dent[0], s.w->print().rect()).first > 60.0);  // (from above it is seen, all of it)
  // From low down: how much another the picture is where the dent lies on the screen, before no land and behind the ridges of the last four bars.
  // (Well inside them: along their outline a pixel is a bit of both.)
  double seen = 0.0, behind = 0.0;
  int n = 0, m = 0;
  for (float F = -0.95f; F < 0.95f; F += 0.004f)
    for (float T = -0.98f; T < -0.42f; T += 0.01f) {
      const std::span<const float> db = planeOf(s).at(static_cast<int64_t>((8.0 + 4.0 * static_cast<double>(T)) * kBarTicks / planeOf(s).frame().each));
      REQUIRE_FALSE(db.empty());
      const float down = db[static_cast<size_t>(std::clamp(s.turn().across().rowOf(F) * EqPlane::kCells / kRows, 0.0, EqPlane::kCells - 1.0))];
      if (down > -5.0f) continue;
      const Vec2 p = s.turn().projector()(F, s.turn().stand().heightOf(down), T);
      int ridges = 0, ground = 0;
      for (const Vec2 by : {Vec2{0.0f, 0.0f}, Vec2{0.0f, -4.0f}, Vec2{-4.0f, 0.0f}, Vec2{4.0f, 0.0f}, Vec2{0.0f, 4.0f}})
        if (const auto under = s.turn().ground().under({p.x + by.x, p.y + by.y})) ++ground, ridges += under->T > 0.0f && under->H > -0.2f;
      if (ground != 0 && ridges != 5) continue;
      const double other = apart(flat[1], dent[1], {static_cast<int32_t>(p.x), static_cast<int32_t>(p.y), 1, 1}).first;
      (ground == 0 ? seen : behind) += other, ++(ground == 0 ? m : n);
    }
  CAPTURE(n);
  CAPTURE(m);
  REQUIRE(m > 100);
  REQUIRE(n > 100);
  MESSAGE("a far dent changes the picture by " << seen / m << ", over the ridges in front of it by " << behind / n);
  CHECK(seen / m > 15.0);
  CHECK(behind / n < 0.2 * seen / m);  // (the ridges are a little see-through; drawn over them it is half of it)
}

TEST_CASE("visualizer plane: zoomed in, a turn by hand begins where the land lies: on it, beside it, on the raised edge") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  (void)s.bell("Pad", 700.0, -5.0);
  s.to("turned");
  s.settle();
  REQUIRE(s.turn().stand().there == 1.0f);
  const Rect r = s.turn().rect().toRect();
  for (int i = 0; i < 4; ++i) s.d.wheel(s.middle(), 1.0f);
  s.settle();
  REQUIRE(s.turn().pose().zoom > 1.2f);
  const auto corners = [&] {
    const turn::Lens& p = s.turn().projector();
    return std::array<Vec2, 4>{p(-1.0f, -turn::kHeight, -1.0f), p(1.0f, -turn::kHeight, 1.0f), p(-1.0f, s.turn().stand().at, 1.0f), p(1.0f, s.turn().stand().at, -1.0f)};
  };
  const Vec2 edge = s.turn().place(1200.0, 0.0);
  for (const Vec2 from : {s.middle(), Vec2{r.x0 + 12.0f, r.y0 + 12.0f}, Vec2{r.x1 - 12.0f, r.y1 - 12.0f}, Vec2{edge.x, edge.y - 30.0f}}) {
    CAPTURE(from.x);
    CAPTURE(from.y);
    std::array<Vec2, 4> was = corners();
    s.d.down(from, PointerButton::Right);
    for (int i = 1; i <= 40; ++i) {  // two pixels a frame are 0.8 degrees: a place 1500 px from the hand goes some 20
      s.d.move({from.x + 2.0f * static_cast<float>(i), from.y});
      s.d.advance(0.016);
      REQUIRE(s.d.render().ok());
      const std::array<Vec2, 4> now = corners();
      for (size_t k = 0; k < now.size(); ++k) CHECK(std::hypot(now[k].x - was[k].x, now[k].y - was[k].y) < 40.0f);
      was = now;
    }
    s.d.up({from.x + 80.0f, from.y}, PointerButton::Right);
    s.settle(0.2);
  }
}

TEST_CASE("visualizer plane: at rest nothing is uploaded; while the song plays none in place, and a line a slice where it runs; a stroke only what is under it") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(8 * kBar);
  s.alone("Pad");
  (void)s.bell("Pad", 1000.0, -5.0);
  s.to("turned");
  s.settle(2.0);
  const Terrain& t = s.turn().terrain();
  const auto run = [&](int frames, auto&& each) {
    const uint64_t sheets = t.sheetsUploaded(), renders = t.renders();
    for (int f = 0; f < frames; ++f) {
      each(f);
      s.d.advance(1.0 / 60.0);
      REQUIRE(s.d.render().ok());
    }
    return std::pair{t.sheetsUploaded() - sheets, t.renders() - renders};
  };
  CHECK(run(120, [](int) {}) == std::pair<uint64_t, uint64_t>{0, 0});
  // Playing over still bands: in place the plane is there; with Follow Playhead each new slice comes once. The front edge does not change.
  // (Without Ahead, and where it was not yet: else they are there already.)
  s.w->print().setAhead(false);
  for (const bool runs : {false, true}) {
    CAPTURE(runs);
    s.w->print().setRuns(runs);
    s.ctx.play();
    const double from = runs ? 12.5 : 8.0;
    (void)run(30, [&](int f) { s.transport.setPlayheadTick(static_cast<Ticks>((from + f / 120.0) * kBarTicks)); });
    const auto [lines, drawn] = run(240, [&](int f) { s.transport.setPlayheadTick(static_cast<Ticks>((from + 0.25 + f / 120.0) * kBarTicks)); });
    const double slices = 2.0 * kBarTicks / planeOf(s).frame().each;
    CHECK(static_cast<double>(lines) <= (runs ? slices : 0.0) + 3.0);
    if (runs) CHECK(static_cast<double>(lines) >= slices - 4.0);  // (each once it is known as a whole)
    CHECK(drawn >= 230);
    s.ctx.togglePlay();
    s.settle(0.5);
  }
  s.w->print().setRuns(false);
  s.bars(*s.w, 4, 12);  // (the song has run on)
  s.settle(2.0);
  // A stroke of a bar on the land: no more than what lies under it, a step at a time.
  s.hold(PlotMode::EqBrush);
  s.brushOf(3.0, 20.0, 0.7);
  s.settle(1.0);
  const uint64_t before = t.sheetsUploaded();
  s.d.down(s.turn().onLand(6.0 * kBarTicks, 700.0));
  s.d.advance(0.02);
  REQUIRE(s.d.render().ok());
  const uint64_t first = t.sheetsUploaded() - before;
  CHECK(first > 0);
  CHECK(static_cast<double>(first) < 0.8 * kBarTicks / planeOf(s).frame().each);  // (as wide as the brush)
  s.d.up(s.turn().onLand(6.0 * kBarTicks, 700.0));
}

TEST_CASE("visualizer plane: with many bands at once each one's curve in the front edge steps back, but not that of the band the hand is at") {
  for (const char* view : {"turned", "front"}) {
    CAPTURE(view);
    Turned s(900, 700);
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    s.alone("Pad");
    const doc::DeviceId one = s.bell("Pad", 300.0, 5.0);
    (void)s.bell("Pad", 300.0, 8.0);
    s.to(view);
    // (Tilted, the tops of the lows stand right behind the curve and count as its ink. So: 0.65 of it is left among twenty, in both views; where
    // it does not step back 0.98 in 3D and all of it in Front.)
    s.turn().setSlope(0.0f);
    // How much its line stands out beside its node, where the other band keeps the whole EQ's curve away from it.
    const auto ink = [&] {
      const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
      REQUIRE(eq);
      doc::PaintEq alone = *eq;
      std::erase_if(alone.bands, [&](const doc::PaintBand& b) { return b.id != one; });
      const Image img = s.picture();
      double sum = 0.0;
      for (const double hz : {210.0, 220.0, 230.0, 400.0, 415.0, 430.0}) {
        const Vec2 p = s.turn().place(hz, doneBy(alone, 12.0 * kBarTicks, hz, s.ctx.sampleRate() * eq->oversample, nullptr));
        const auto at = [&](int dy) {
          const uint8_t* v = img.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(static_cast<int>(p.y) + dy));
          return std::array<int, 3>{v[0], v[1], v[2]};
        };
        const std::array<int, 3> over = at(-5), under = at(5);
        int best = 0;
        for (int dy = -1; dy <= 1; ++dy) {
          int off = 0;
          for (size_t k = 0; k < 3; ++k) off += std::abs(2 * at(dy)[k] - over[k] - under[k]);
          best = std::max(best, off);
        }
        sum += best;
      }
      return sum;
    };
    s.d.leave();
    s.settle();
    const double few = ink();
    REQUIRE(few > 200.0);
    s.d.move(*s.turn().nodeOf(one));
    s.settle();
    const double pointed = ink();
    s.d.leave();
    for (int i = 0; i < 18; ++i) (void)s.bell("Pad", 2500.0 * std::exp2(i / 7.0), i % 2 == 0 ? 4.0 : -4.0, 6.0);
    s.settle();
    const double many = ink();
    s.d.move(*s.turn().nodeOf(one));
    s.settle();
    const double held = ink();
    MESSAGE(view << ": one of 2 bands " << few << ", of 20 " << many << "; pointed at " << pointed << ", " << held);
    CHECK(many < 0.75 * few);
    CHECK(many > 0.25 * few);  // (still there)
    CHECK(held > 0.85 * pointed);
  }
}

TEST_CASE("eq plane: ribs stand on the bars, two a bar while there are few, and never too close") {
  constexpr float kLeast = 10.0f;
  CHECK(plane::ribsFor(4.0, 60.0f, kLeast).bars == 1);
  CHECK(plane::ribsFor(4.0, 60.0f, kLeast).halves == 1.0f);
  CHECK(plane::ribsFor(8.0, 40.0f, kLeast).halves == 1.0f);
  CHECK(plane::ribsFor(12.0, 40.0f, kLeast).halves == 0.0f);
  CHECK(plane::ribsFor(64.0, 4.0f, kLeast).bars == 4);
  float lines = 0.0f;
  for (float px = 0.05f; px < 80.0f; px *= 1.01f) {  // coming closer: more of them, one after the other
    const plane::Ribs r = plane::ribsFor(4.0, px, kLeast);
    const float apart = px * static_cast<float>(r.bars);
    CHECK((apart >= kLeast || r.bars == 1024));
    CHECK((r.halves == 0.0f || 0.5f * apart >= kLeast));
    const float now = 1.0f / static_cast<float>(r.bars) * (1.0f + r.halves);
    CHECK(now >= lines * 0.999f);
    CHECK((lines == 0.0f || now <= lines * 1.12f));
    lines = now;
  }
  CHECK(lines == 2.0f);
}

TEST_CASE("eq plane: a hill and a dent have one plumb line each, what runs on one at every mark, a pulse none of its own") {
  constexpr uint32_t kWide = 64, kRowsOf = 100;
  std::vector<float> db(size_t{kWide} * kRowsOf, 0.0f);
  const auto add = [&](uint32_t cell, float most, auto&& at) {
    for (uint32_t n = 0; n < kRowsOf; ++n)
      for (uint32_t c = 0; c < kWide; ++c) db[size_t{n} * kWide + c] += most * at(static_cast<float>(n)) * std::exp(-0.08f * (static_cast<float>(c) - static_cast<float>(cell)) * (static_cast<float>(c) - static_cast<float>(cell)));
  };
  add(10, -6.0f, [](float n) { return std::exp(-0.05f * (n - 40.0f) * (n - 40.0f)); });  // a dent
  add(30, 3.0f, [](float n) { return std::exp(-0.05f * (n - 70.0f) * (n - 70.0f)); });   // a hill
  add(50, -4.0f, [](float n) { return std::exp(-0.3f * std::fmod(n, 10.0f)); });         // on every beat, all the way
  const uint32_t marks[] = {25, 75};
  std::vector<plane::Plumb> out;
  plane::plumbs(db, kWide, marks, 9, out);
  const auto count = [&](uint32_t cell) { return std::count_if(out.begin(), out.end(), [&](const plane::Plumb& p) { return p.cell == cell; }); };
  CHECK(count(10) == 1);
  CHECK(count(30) == 1);
  CHECK(count(50) == 2);
  CHECK(out.size() == 4);
  for (const plane::Plumb& p : out) {
    if (p.cell == 10) {
      CHECK(p.row == 40);
      CHECK(p.db == doctest::Approx(-6.0));
    }
    if (p.cell == 30) {
      CHECK(p.row == 70);
      CHECK(p.db == doctest::Approx(3.0));
    }
  }
}

TEST_CASE("eq plane: under many strokes the plumb lines together have no more light than the eight strongest, and up to eight are as they are") {
  const auto light = [](const std::vector<plane::Plumb>& of) {
    std::vector<std::array<float, 2>> is;
    std::vector<float> scratch;
    for (size_t i = 0; i < of.size(); ++i) is.push_back({-0.9f + 0.07f * static_cast<float>(i), 0.8f});
    plane::thin(of, is, scratch);
    std::vector<float> out;
    for (const auto& x : is) out.push_back(x[1]);
    return out;
  };
  const auto sum = [](const std::vector<float>& v) { return std::accumulate(v.begin(), v.end(), 0.0f); };
  const auto alike = [](size_t n) {  // strokes of one brush
    std::vector<plane::Plumb> v;
    for (size_t i = 0; i < n; ++i) v.push_back({static_cast<uint32_t>(4 * i), static_cast<uint32_t>(5 * i), i % 2 == 0 ? -9.0f : 9.0f});
    return v;
  };
  for (const size_t n : {size_t{5}, plane::kPlumbs}) CHECK(light(alike(n)) == std::vector<float>(n, 0.8f));
  CHECK(sum(light(alike(25))) == doctest::Approx(0.8f * plane::kPlumbs));
  // One more changes them by as little as it is itself strong.
  std::vector<plane::Plumb> more = alike(plane::kPlumbs);
  more.push_back({90, 60, 5.6f});
  for (size_t i = 0; i < plane::kPlumbs; ++i) CHECK(light(more)[i] > 0.79f);
  // The deep ones keep theirs, those that are far less have none.
  std::vector<plane::Plumb> deep = alike(25);
  for (size_t i = plane::kPlumbs; i < deep.size(); ++i) deep[i].db = 3.0f;
  const std::vector<float> of = light(deep);
  for (size_t i = 0; i < deep.size(); ++i) CHECK(of[i] == (i < plane::kPlumbs ? 0.8f : 0.0f));
}

TEST_CASE("eq plot: a curve's fill crosses 0 dB between two neighbouring points, however few points its line needs") {
  constexpr size_t kPoints = 512;
  std::vector<ui::Vec2> at(kPoints), out;
  std::vector<float> db(kPoints);
  const auto bell = [](float x, float c, float w, float g) { return g / (1.0f + (x - c) * (x - c) / (w * w)); };
  for (size_t k = 0; k < kPoints; ++k) {
    const auto x = static_cast<float>(k);
    db[k] = bell(x, 90.0f, 30.0f, 12.0f) + bell(x, 200.0f, 9.0f, -24.0f) + bell(x, 330.0f, 14.0f, 9.0f);
    if (k > 420) db[k] = -12.0f + 0.3f * static_cast<float>(k - 421);  // straight: the line needs its two ends, and it crosses 0 dB
    at[k] = {3.1f * x, 300.0f - 8.0f * db[k]};
  }
  panel::thinCurve(at, db, out);
  CHECK(out.size() < kPoints / 3);
  REQUIRE(out.size() > 2);
  CHECK((out.front().x == at.front().x && out.back().x == at.back().x));
  size_t from = 0, crossed = 0;
  for (size_t i = 1; i < out.size(); ++i) {
    size_t to = from + 1;
    while (to < kPoints && at[to].x != out[i].x) ++to;
    REQUIRE(to < kPoints);  // (only points of the curve, in their order)
    CHECK((to == from + 1 || !panel::fillNeedsPoint(db[from], db[to])));
    if ((db[from] < 0.0f) != (db[to] < 0.0f)) {
      CHECK((to == from + 1 || std::fabs(db[to] - db[from]) < 0.22f));  // (that close to 0 dB there is no fill to see)
      ++crossed;
    }
    for (size_t k = from; k <= to; ++k) {  // the line is where it was
      const float t = (at[k].x - at[from].x) / (at[to].x - at[from].x);
      CHECK(std::fabs(at[from].y + t * (at[to].y - at[from].y) - at[k].y) <= ui::kPathPxTolerance + 0.01f);
    }
    from = to;
  }
  CHECK(crossed == 4);  // the boost to the cut, to the next boost, down to the line, and up along it
}

TEST_CASE("eq plot: a curve that runs to the left, as the front edge does when it is seen from behind, keeps the same points") {
  constexpr size_t kPoints = 512;
  std::vector<ui::Vec2> right(kPoints), left(kPoints), out, mirrored;
  std::vector<float> db(kPoints);
  for (const float most : {0.0f, 9.0f}) {  // straight, and a bell
    CAPTURE(most);
    for (size_t k = 0; k < kPoints; ++k) {
      const float x = static_cast<float>(k), off = (x - 300.0f) / 40.0f;
      db[k] = most / (1.0f + off * off);
      right[k] = {0.3f * x, 300.0f - 8.0f * db[k]}, left[k] = {-right[k].x, right[k].y};
    }
    panel::thinCurve(right, db, out);
    panel::thinCurve(left, db, mirrored);
    REQUIRE(out.size() >= 2);
    REQUIRE(mirrored.size() == out.size());
    for (size_t i = 0; i < out.size(); ++i) CHECK((mirrored[i].x == -out[i].x && mirrored[i].y == out[i].y));
    CHECK((mirrored.front().x == left.front().x && mirrored.back().x == left.back().x));
  }
}
