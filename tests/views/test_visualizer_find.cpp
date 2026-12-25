// VS.39: Find's brush.
//   outline      what a stroke covers is what lies within its radius of the way, whatever way that is, and no more for being painted twice; holes;
//                one that is added to a loop or a box; what is added later changes nothing elsewhere; cells that get wider
//   shape        its stretches of time, over a loop's end, moved; the regions it is measured in have its area, thin ones too
//   by hand      paint, paint over it, add (Shift), anew, a click, Esc and a lost pointer in the middle of it; the numbers of known sounds; the size
//                (the strip, Alt + drag), its own and remembered; no ring where another tool is in hand; what is drawn again is all that changed
//   turned       the same places as flat; over the seam of a loop that plays, and added to there; nothing beyond what is seen; lit as it is painted;
//                a light line around it, whatever is in hand, faint behind a ridge; the card beside it on the screen, on one side for all of a stroke
//   stereo image pan × frequency
//
// "visualizer find pictures" (slow) writes pictures to look at; "visualizer find costs" (perf) prints what a move costs.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/highlight.h"
#include "../../src/views/src/visualizer/highlight_brush.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../ui/thread_cpu.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::centre;
using pq::views::vtest::kBar;

namespace {

using On = HighlightReadout::On;
constexpr auto kB = static_cast<double>(kBar);

double away(HighlightPoint p, HighlightPoint a, HighlightPoint b) {
  const double dx = b.x - a.x, dy = b.row - a.row, len = dx * dx + dy * dy, t = len > 0.0 ? std::clamp(((p.x - a.x) * dx + (p.row - a.row) * dy) / len, 0.0, 1.0) : 0.0;
  return std::hypot(p.x - a.x - t * dx, p.row - a.row - t * dy);
}
double away(HighlightPoint p, const std::vector<HighlightPoint>& way) {
  double least = away(p, way.front(), way.front());
  for (size_t i = 1; i < way.size(); ++i) least = std::min(least, away(p, way[i - 1], way[i]));
  return least;
}
void go(BrushOutline& b, const std::vector<HighlightPoint>& way, double radius, const BrushOutline::Limits& in = {}) {
  b.add(way.front(), way.front(), radius, in);
  for (size_t i = 1; i < way.size(); ++i) b.add(way[i - 1], way[i], radius, in);
}
HighlightShape shapeOf(BrushOutline& b) {
  HighlightShape s;
  b.outlines(s);
  return s;
}
HighlightShape stroke(const std::vector<HighlightPoint>& way, double radius, double cell = 2.0) {
  BrushOutline b;
  b.begin(cell, 1.0, 1.0);
  go(b, way, radius);
  return shapeOf(b);
}
HighlightShape boxOf(double x0, double r0, double x1, double r1) {
  HighlightShape s;
  s.box({x0, r0}, {x1, r1});
  return s;
}
size_t outlinesOf(const HighlightShape& s) {
  size_t n = 0;
  s.outlines([&](std::span<const HighlightPoint> p) { n += p.empty() ? 0 : 1; });
  return n;
}
// Its area as its regions have it, in ticks × rows (of those above that row).
double regionArea(const HighlightShape& s, size_t* count = nullptr, double above = 0.0) {
  std::vector<PrintStore::Region> r;
  std::vector<HighlightShape::Stretch> scratch;
  regions(s, r, scratch);
  double sum = 0.0;
  for (const PrintStore::Region& g : r)
    if (static_cast<double>(dsp::sourceRowOf(g.fLo)) >= above) sum += static_cast<double>(g.to - g.from) * static_cast<double>(dsp::sourceRowOf(g.fHi) - dsp::sourceRowOf(g.fLo));
  if (count != nullptr) *count = r.size();
  return sum;
}

}  // namespace

// ---- the outline -----------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer find: a stroke covers what lies within its radius of the way, once") {
  // How far beside the true edge a place may be taken for the other side. Paint that is not there: where two parts of a stroke leave a gap
  // narrower than a cell (2 px at most) between them, no node may lie in it, and it is closed: half a cell, and what the points that are
  // left out make (kLeast). It is 1 px at most in 3000 strokes, and nothing one sees. Paint that is missing: no more than kLeast.
  constexpr double kClosed = 1.0 + BrushOutline::kLeast, kMissing = BrushOutline::kLeast + 0.05;
  std::mt19937 rng(40), places(41);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  for (int round = 0; round < 120; ++round) {
    CAPTURE(round);
    const double radius = 4.0 + 60.0 * u(rng) * u(rng), cell = std::min(2.0, radius / 8.0);
    std::vector<HighlightPoint> way{{100.0 + 600.0 * u(rng), 80.0 + 300.0 * u(rng)}};
    double turn = 6.28 * u(rng);
    for (int i = 0; i < 40 + round * 2; ++i) {  // a hand's scribble: small steps, now and then a long one
      turn += 1.2 * (u(rng) - 0.5) + (u(rng) < 0.05 ? 3.0 : 0.0);
      const double step = u(rng) < 0.06 ? 150.0 : 3.0 + 12.0 * u(rng);
      const HighlightPoint& p = way.back();
      way.push_back({std::clamp(p.x + step * std::cos(turn), 0.0, 900.0), std::clamp(p.row + step * std::sin(turn), 0.0, 500.0)});
    }
    const HighlightShape s = stroke(way, radius, cell);
    REQUIRE_FALSE(s.empty());
    int in = 0, wrong = 0, close = 0, inside = 0;
    constexpr int kTries = 3000;
    const double x0 = -80.0, wide = 1060.0, high = 660.0;
    for (int i = 0; i < kTries; ++i) {
      const HighlightPoint p{x0 + wide * u(rng), x0 + high * u(rng)};
      const double d = away(p, way);
      inside += d < radius ? 1 : 0;
      in += s.contains(p) ? 1 : 0;
      if (d > radius - kMissing && d < radius + kClosed) ++close;
      else wrong += s.contains(p) != (d < radius) ? 1 : 0;
    }
    // … and where it matters: close to the edge.
    for (int i = 0; i < 1000; ++i) {
      const size_t k = 1 + static_cast<size_t>(u(places) * static_cast<double>(way.size() - 1)) % (way.size() - 1);
      const double t = u(places), a = 6.2831853 * u(places), r = radius + 4.0 * (u(places) - 0.5);
      const HighlightPoint p{way[k - 1].x + t * (way[k].x - way[k - 1].x) + r * std::cos(a), way[k - 1].row + t * (way[k].row - way[k - 1].row) + r * std::sin(a)};
      const double d = away(p, way);
      if (d <= radius - kMissing || d >= radius + kClosed) wrong += s.contains(p) != (d < radius) ? 1 : 0;
    }
    CHECK(wrong == 0);
    CHECK(std::abs(in - inside) <= close);
    // As much as that, not more for lying over itself; and painted once more it is the same.
    CHECK(s.area() / (wide * high) == doctest::Approx(static_cast<double>(inside) / kTries).epsilon(0.03).scale(1.0));
    BrushOutline b;
    b.begin(cell, 1.0, 1.0);
    go(b, way, radius);
    const HighlightShape once = shapeOf(b);
    std::reverse(way.begin(), way.end());
    go(b, way, radius);
    const HighlightShape twice = shapeOf(b);
    CHECK(twice.area() == doctest::Approx(once.area()).epsilon(1e-4));
    CHECK(twice.bounds().x1 == doctest::Approx(once.bounds().x1).epsilon(1e-5));
    CHECK(std::fabs(twice.bounds().x0 - once.bounds().x0) <= BrushOutline::kLeast);
    // (Not as many points: a last bit decides whether one of them is left out, so 694 for 692. What it covers is the same everywhere.)
    int other = 0;
    for (int i = 0; i < 1000; ++i) {
      const HighlightPoint p{x0 + wide * u(places), x0 + high * u(places)};
      if (const double d = away(p, way); d <= radius - kMissing || d >= radius + kClosed) other += twice.contains(p) != once.contains(p) ? 1 : 0;
    }
    CHECK(other == 0);
  }
}

TEST_CASE("visualizer find: a small brush goes over a large picture: the grid gets coarser, and what was painted first stays whole") {
  std::mt19937 rng(43);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  for (int round = 0; round < 60; ++round) {
    CAPTURE(round);
    // It begins at one corner and goes away from there, so far that the nodes' distance is doubled two or three times; it does not come back.
    const double radius = 4.0 + 6.0 * u(rng), sx = round % 2 != 0 ? 1.0 : -1.0, sy = round % 4 < 2 ? 1.0 : -1.0;
    const HighlightPoint first{500.0 * u(rng), 300.0 * u(rng)};
    const auto at = [&](double x, double y) { return HighlightPoint{first.x + sx * x, first.row + sy * y}; };
    const std::vector<HighlightPoint> way{first, at(40.0, 30.0), at(900.0, 60.0), at(2400.0, 70.0), at(2380.0, 1300.0)};
    std::vector<HighlightPoint> steps{first};
    for (size_t i = 1; i < way.size(); ++i)
      for (int k = 1; k <= 40; ++k) steps.push_back({way[i - 1].x + (way[i].x - way[i - 1].x) * k / 40.0, way[i - 1].row + (way[i].row - way[i - 1].row) * k / 40.0});
    const HighlightShape s = stroke(steps, radius, radius / 8.0);
    int wrong = 0;
    for (int i = 0; i < 2000; ++i) {
      const size_t k = 1 + static_cast<size_t>(i) % (way.size() - 1);
      const double t = i < 400 ? 0.0 : u(rng), a = 6.2831853 * u(rng), r = i % 2 != 0 ? 0.6 * radius : radius + 4.0;
      const HighlightPoint p{way[k - 1].x + t * (way[k].x - way[k - 1].x) + r * std::cos(a), way[k - 1].row + t * (way[k].row - way[k - 1].row) + r * std::sin(a)};
      const double d = away(p, way);
      if (d <= 0.6 * radius + 1e-6 || d >= radius + 4.0 - 1e-6) wrong += s.contains(p) != (d < radius) ? 1 : 0;
    }
    CHECK(wrong == 0);
    CHECK(outlinesOf(s) == 1);
  }
}

TEST_CASE("visualizer find: a dab is a round disc, a ring keeps its hole, two strokes apart are two") {
  const HighlightShape dab = stroke({{100.0, 100.0}}, 24.0);
  CHECK(outlinesOf(dab) == 1);
  CHECK(dab.area() == doctest::Approx(3.14159265 * 24.0 * 24.0).epsilon(0.01));
  for (const HighlightPoint& p : dab.points()) CHECK(std::hypot(p.x - 100.0, p.row - 100.0) == doctest::Approx(24.0).epsilon(0.003));
  CHECK(dab.points().size() < 48);
  std::vector<HighlightPoint> ring;
  for (int i = 0; i <= 64; ++i) ring.push_back({300.0 + 80.0 * std::cos(0.0981747704 * i), 200.0 + 80.0 * std::sin(0.0981747704 * i)});
  const HighlightShape round = stroke(ring, 15.0);
  CHECK(outlinesOf(round) == 2);
  CHECK(round.contains({380.0, 200.0}));
  CHECK_FALSE(round.contains({300.0, 200.0}));
  CHECK(round.area() == doctest::Approx(3.14159265 * (95.0 * 95.0 - 65.0 * 65.0)).epsilon(0.01));
  BrushOutline b;
  b.begin(2.0, 1.0, 1.0);
  go(b, {{50.0, 50.0}, {90.0, 50.0}}, 10.0), go(b, {{200.0, 50.0}, {240.0, 70.0}}, 10.0);
  CHECK(outlinesOf(shapeOf(b)) == 2);
  go(b, {{90.0, 50.0}, {200.0, 50.0}}, 10.0);
  CHECK(outlinesOf(shapeOf(b)) == 1);
}

TEST_CASE("visualizer find: what is painted stops where there is nothing, in ticks and rows as well") {
  BrushOutline b;
  b.begin(2.0, 0.05, 1.5);  // a px is 20 ticks and two thirds of a row
  go(b, {{100.0, 5.0}, {1000.0, 5.0}}, 20.0, {.x0 = 0.0, .y0 = 0.0, .x1 = 45.0, .y1 = 600.0});
  const HighlightShape s = shapeOf(b);
  CHECK(s.bounds().x0 == doctest::Approx(0.0));
  CHECK(s.bounds().x0 >= 0.0);
  CHECK(s.bounds().row0 >= 0.0);
  CHECK(s.bounds().x1 == doctest::Approx(900.0).epsilon(1e-6));
  CHECK(s.bounds().row1 == doctest::Approx(5.0 + 20.0 / 1.5).epsilon(0.002));
}

TEST_CASE("visualizer find: a stroke that goes on changes nothing but near where it goes") {
  std::mt19937 rng(7);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  BrushOutline b;
  b.begin(2.0, 1.0, 1.0);
  HighlightPoint at{300.0, 200.0};
  b.add(at, at, 14.0, {});
  HighlightShape was = shapeOf(b);
  CHECK_FALSE(b.changed().has_value());  // (it is new: everything)
  int kept = 0;
  for (int i = 0; i < 400; ++i) {
    const HighlightPoint to{std::clamp(at.x + 22.0 * u(rng), 0.0, 600.0), std::clamp(at.row + 22.0 * u(rng), 0.0, 400.0)};
    b.add(at, to, 14.0, {});
    at = to;
    const HighlightShape now = shapeOf(b);
    const auto part = b.changed();
    REQUIRE(part.has_value());
    CHECK((part->x1 - part->x0) * (part->y1 - part->y0) < 200.0 * 200.0);
    const auto beyond = [&](const HighlightShape& s) {
      std::vector<std::pair<double, double>> out;
      for (const HighlightPoint& p : s.points())
        if (p.x < part->x0 || p.x > part->x1 || p.row < part->y0 || p.row > part->y1) out.push_back({p.x, p.row});
      std::sort(out.begin(), out.end());
      return out;
    };
    const auto a = beyond(was), z = beyond(now);
    CHECK(a == z);
    kept += static_cast<int>(a.size());
    was = now;
  }
  CHECK(kept > 10000);
}

TEST_CASE("visualizer find: a stroke is added to what is there, whatever that was drawn with") {
  std::mt19937 rng(3);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  HighlightShape loop;
  for (int i = 0; i < 60; ++i) {
    const double a = 0.104719755 * i, r = 90.0 + 25.0 * std::sin(3.0 * a);
    if (i == 0) loop.begin({250.0 + r, 200.0});
    else (void)loop.extend({250.0 + r * std::cos(a), 200.0 + r * std::sin(a)}, 1.0, 1.0);
  }
  std::vector<HighlightPoint> ring;
  for (int i = 0; i <= 64; ++i) ring.push_back({300.0 + 80.0 * std::cos(0.0981747704 * i), 200.0 + 80.0 * std::sin(0.0981747704 * i)});
  const std::vector<HighlightPoint> way{{150.0, 60.0}, {260.0, 120.0}, {420.0, 90.0}, {380.0, 330.0}};
  const HighlightShape painted = stroke(way, 18.0);
  for (const HighlightShape& was : {loop, boxOf(130.0, 100.0, 330.0, 260.0), stroke(ring, 15.0)}) {
    BrushOutline b;
    b.begin(2.0, 1.0, 1.0);
    b.add(was), b.add(painted);
    const HighlightShape both = shapeOf(b);
    CHECK_FALSE(both.isBox());
    int wrong = 0, holes = 0;
    for (int i = 0; i < 20000; ++i) {
      const HighlightPoint p{600.0 * u(rng), 420.0 * u(rng)};
      const bool want = was.contains(p) || painted.contains(p);
      if (both.contains(p) == want) continue;
      // Wrong only at an edge: with the same answer all around it is.
      int same = 0;
      for (int k = 0; k < 8; ++k) {
        const HighlightPoint q{p.x + 1.2 * std::cos(0.785398163 * k), p.row + 1.2 * std::sin(0.785398163 * k)};
        same += (was.contains(q) || painted.contains(q)) == want ? 1 : 0;
      }
      (same == 8 ? wrong : holes) += 1;
    }
    CHECK(wrong == 0);
    CHECK(holes < 120);
    // Once more the same: nothing moves by it.
    b.begin(2.0, 1.0, 1.0);
    b.add(both), b.add(painted);
    CHECK(shapeOf(b).area() == doctest::Approx(both.area()).epsilon(0.002));
  }
}

TEST_CASE("visualizer find: a very long stroke has wider cells, and is still where it was painted") {
  BrushOutline b;
  b.begin(2.0, 1.0, 1.0);
  HighlightPoint at{0.0, 300.0};
  b.add(at, at, 24.0, {});
  for (int i = 1; i <= 3000; ++i) {
    const HighlightPoint to{10.0 * i, 300.0 + 200.0 * std::sin(0.01 * i)};
    b.add(at, to, 24.0, {});
    at = to;
  }
  const HighlightShape s = shapeOf(b);
  int wrong = 0;
  for (int i = 1; i < 3000; ++i) {
    const double x = 10.0 * i, mid = 300.0 + 200.0 * std::sin(0.01 * i), slope = std::cos(0.01 * i) * 0.2, half = 24.0 * std::sqrt(1.0 + slope * slope);
    for (const double off : {-half - 3.0, -half + 3.0, 0.0, half - 3.0, half + 3.0}) wrong += s.contains({x, mid + off}) != (std::fabs(off) < half) ? 1 : 0;
  }
  CHECK(wrong == 0);
}

// ---- the shape -------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer find: a painted shape's stretches of time; over a loop's end; moved") {
  BrushOutline b;
  b.begin(2.0, 0.05, 1.0);
  const auto way = [](double x0, double x1, double row) { return std::vector<HighlightPoint>{{x0, row}, {0.5 * (x0 + x1), row + 5.0}, {x1, row}}; };
  go(b, way(20000.0, 24000.0, 100.0), 10.0);  // (its radius is 200 ticks; an outline may be a quarter of a px off, 5 ticks)
  go(b, way(22000.0, 26000.0, 200.0), 10.0);
  go(b, way(40000.0, 41000.0, 150.0), 10.0);
  HighlightShape s = shapeOf(b);
  REQUIRE(s.times().size() == 2);
  CHECK(s.times()[0].x0 == doctest::Approx(19800.0).epsilon(2.6e-4));
  CHECK(s.times()[0].x1 == doctest::Approx(26200.0).epsilon(2e-4));
  CHECK(s.times()[1].x0 == doctest::Approx(39800.0).epsilon(2.6e-4));
  CHECK(s.time().x0 == s.times()[0].x0);
  CHECK(s.time().x1 == s.times()[1].x1);
  const HighlightShape was = s;
  s.moveBy(500.0, 3.0);
  CHECK(s.area() == doctest::Approx(was.area()).epsilon(1e-6));
  CHECK(s.contains({22500.0, 107.0}));
  CHECK_FALSE(s == was);
  s.moveBy(-500.0, -3.0);
  // Around a loop's end at 25000, which begins at 10000: every outline of it.
  s.goRound(10000.0, 25000.0);
  REQUIRE(s.goesRound());
  CHECK(s.contains({21000.0, 103.0}));
  CHECK(s.contains({24000.0, 203.0}));
  CHECK(s.contains({10500.0, 202.0}));  // 25500
  CHECK_FALSE(s.contains({10500.0, 103.0}));
  CHECK(s.contains({10500.0, 154.0}));  // 40500, two rounds on
  CHECK(s.area() == doctest::Approx(was.area()).epsilon(0.01));
  REQUIRE(s.times().size() == 2);
  CHECK(s.times()[0].x0 == doctest::Approx(19800.0).epsilon(2.6e-4));
  CHECK(s.times()[0].x1 == 25000.0);
  CHECK(s.times()[1].x0 == doctest::Approx(10000.0));
  CHECK(s.times()[1].x1 == doctest::Approx(11200.0).epsilon(4.5e-4));
  CHECK(s.time().x0 == s.times()[0].x0);
  CHECK(s.time().x1 == 25000.0);
  s.unroll({10500.0, 202.0});
  CHECK_FALSE(s.goesRound());
  CHECK(s.contains({10500.0, 202.0}));
  CHECK(s.contains({21000.0 - 15000.0, 103.0}));
}

TEST_CASE("visualizer find: the regions a painted shape is measured in have its area, those of a dab in it too") {
  const auto columns = static_cast<double>(PrintStore::kColumnTicks);
  std::mt19937 rng(11);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  for (const double perPx : {0.6, 5.0, 37.0}) {  // grid columns: zoomed in, a few bars, a song
    CAPTURE(perPx);
    BrushOutline b;
    b.begin(2.0, 1.0 / (perPx * columns), 1.0);
    HighlightPoint at{0.0, 250.0};
    for (int i = 1; i <= 200; ++i) {
      const HighlightPoint to{(4.0 * i) * perPx * columns, 250.0 + 180.0 * std::sin(0.21 * i)};
      b.add(at, to, 12.0, {});
      at = to;
    }
    HighlightShape s = shapeOf(b);
    size_t n = 0;
    CHECK(regionArea(s, &n) == doctest::Approx(s.area()).epsilon(0.02));
    CHECK(n < 6 * kStrips);
    // Dabs above it, thinner than a strip, anywhere.
    int far = 0;
    for (int i = 0; i < 40; ++i) {
      BrushOutline with;
      with.begin(1.0, 1.0 / (perPx * columns), 1.0);
      const HighlightPoint dab{(20.0 + 760.0 * u(rng)) * perPx * columns, 470.0};
      with.add(s), with.add(dab, dab, 4.0, {});
      const HighlightShape both = shapeOf(with);
      const double area = 3.14159265 * 16.0 * perPx * columns;
      far += std::fabs(regionArea(both, nullptr, 460.0) - area) > 0.25 * area ? 1 : 0;
    }
    CHECK(far <= 2);
  }
}

// ---- by hand ---------------------------------------------------------------------------------------------------------------

namespace {

constexpr auto kBeat = static_cast<double>(kPpq);

struct Tone {
  float hz = 0.0f, db = 0.0f, pan = 0.0f, width = 0.0f;
};
// A column with all of each tone's power in one row.
dsp::SourceColumn column(std::initializer_list<Tone> tones) {
  dsp::SourceColumn c;
  for (const Tone& t : tones) {
    const auto row = static_cast<uint32_t>(dsp::sourceRowOf(t.hz));
    c.power[row] = std::pow(10.0f, 0.1f * t.db);
    c.side[row] = t.pan * c.power[row];
    c.width[row / dsp::SourceColumn::kWidthRows] = t.width;
  }
  c.frames = 512.0;
  c.silent = tones.size() == 0;
  return c;
}
double counted(float db) { return std::pow(10.0, 0.1 * static_cast<double>(db)); }

// The Visualizer with the brush, which is what Find has unless it is told otherwise.
struct Finding : vtest::Turned {
  explicit Finding(uint32_t wide = 1280, uint32_t high = 640, bool withStereo = false) : Turned(wide, high) {
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerFindRegion = ViewPrefs{}.visualizerFindRegion;
    ctx.setViewPrefs(p);
    stereo = withStereo;
  }
  void tone(const char* name, uint32_t rgb, double beat0, double beat1, std::initializer_list<Tone> tones) {
    if (port.byName(name) == nullptr) (void)track(name, rgb);
    const VisualizerSource& v = *port.byName(name);
    port.store.write(v.source, beat0 * kBeat, beat1 * kBeat, v.revision, column(tones));
    port.store.flush(v.source);
  }
  void see(double bar0, double bar1) {
    w = &Stage::open({0, 0, static_cast<float>(d.tree().width()) / d.tree().scale(), static_cast<float>(d.tree().height()) / d.tree().scale()});
    bars(*w, bar0, bar1);
    d.step();
  }
  Vec2 at(double beat, double hz) const { return flatAt(beat * kBeat, hz); }
  Vec2 inImage(float pos, float hz) const { return {w->stereo().plot().xOf(pos), w->stereo().plot().yOf(hz)}; }
  const HighlightTool& tool(On on = On::Song) const { return w->readout().tool(on); }
  const HighlightShape& shape() const { return tool().shape(); }
  // Along those places, a few px at a time; held where it ends.
  Vec2 begin(const std::vector<Vec2>& way, Mods m = mod::kNone) {
    REQUIRE_FALSE((w->readout().visible() && w->readout().card().contains(way.front())));  // (a press on the card is the card's)
    d.move(way.front(), m);
    d.down(way.front(), PointerButton::Left, m);
    for (size_t i = 1; i < way.size(); ++i)
      for (int k = 1; k <= 24; ++k) {
        const float u = static_cast<float>(k) / 24.0f;
        d.move({way[i - 1].x + u * (way[i].x - way[i - 1].x), way[i - 1].y + u * (way[i].y - way[i - 1].y)}, m);
      }
    return way.back();
  }
  void go(const std::vector<Vec2>& way, Mods m = mod::kNone) { d.up(begin(way, m), PointerButton::Left, m); }
  std::map<std::string, float> shares() const {
    std::map<std::string, float> out;
    for (const SourceShare& r : w->readout().shares().rows) out[w->legend().items()[r.source].name] = r.share;
    return out;
  }
  double brushTicks() { return w->tools().finding().size * static_cast<double>(d.tree().scale()) / w->print().devicePxPerTick(); }
  std::optional<Vec2> ring() {  // where one is drawn, by what would be drawn
    std::optional<Vec2> out;
    const PlotMap m = map();
    tool().lines(m, [&](const PlotTool::Line& l) {
      if (l.points.size() > 40) out = Vec2{0.5f * (l.points[0].x + l.points[36].x), 0.5f * (l.points[18].y + l.points[54].y)};
    });
    return out;
  }
  PlotMap map() {
    const PrintPane& p = w->print();
    PlotMap m;
    m.rect = p.plotRect();
    m.scale = d.tree().scale();
    m.tick0 = p.originTick(), m.ticksPerPx = 1.0 / p.devicePxPerTick();
    m.row0 = p.row0(), m.row1 = p.row1();
    return m;
  }
};

}  // namespace

TEST_CASE("visualizer find: a stroke says whose the sound under it is, and says it while it is painted") {
  Finding s;
  s.tone("Low", 0x4BB416, 0.0, 16.0, {{200.0f, -30.0f}});
  s.tone("High", 0xE0B32A, 0.0, 16.0, {{3000.0f, -30.0f}});
  s.tone("Late", 0x8499F0, 0.0, 8.0, {});
  s.tone("Late", 0x8499F0, 8.0, 16.0, {{3000.0f, -30.0f}});
  s.see(0, 4);
  const Vec2 end = s.begin({s.at(2.0, 3000.0), s.at(6.0, 3000.0)});
  s.d.step();
  CHECK(s.tool().drawing());
  CHECK(s.tool().shows());
  CHECK_FALSE(s.w->readout().card().empty());
  CHECK(s.shares()["High"] == doctest::Approx(1.0f));
  s.d.up(end);
  s.d.advance(0.1);
  REQUIRE(s.tool().has());
  CHECK_FALSE(s.tool().drawing());
  // As wide as the brush around the way it went, and as high.
  const double r = s.brushTicks();
  CHECK(s.shape().bounds().x0 == doctest::Approx(2.0 * kBeat - r).epsilon(0.002));
  CHECK(s.shape().bounds().x1 == doctest::Approx(6.0 * kBeat + r).epsilon(0.002));
  CHECK(static_cast<double>(s.ctx.startMarker()) == doctest::Approx(s.shape().bounds().x0).epsilon(0.01));
  auto got = s.shares();
  CHECK(got["High"] == doctest::Approx(1.0f));
  CHECK(got["Low"] == 0.0f);
  CHECK(s.w->readout().rows().size() == 1);
  const double power = s.w->readout().shares().power;
  CHECK(power == doctest::Approx(counted(-30.0f)).epsilon(0.02));
  // There and back again, four times: no more of it than once. Then as much of the Low is as much.
  s.go({s.at(2.0, 3000.0), s.at(6.0, 3000.0), s.at(2.0, 3000.0), s.at(6.0, 3000.0), s.at(2.0, 3000.0)});
  s.d.advance(0.1);
  CHECK(s.w->readout().shares().power == doctest::Approx(power).epsilon(1e-3));
  s.go({s.at(2.0, 200.0), s.at(6.0, 200.0)}, mod::kShift);
  s.d.advance(0.1);
  CHECK(outlinesOf(s.shape()) == 2);
  got = s.shares();
  CHECK(got["Low"] == doctest::Approx(0.5f).epsilon(0.01));
  CHECK(got["High"] == doctest::Approx(0.5f).epsilon(0.01));
  // … added to there once more: still as much; and on to where the Late is.
  s.go({s.at(3.0, 200.0), s.at(5.0, 200.0)}, mod::kShift);
  s.d.advance(0.1);
  CHECK(s.shares()["Low"] == doctest::Approx(0.5f).epsilon(0.01));
  CHECK(s.shares()["Late"] == 0.0f);
  s.go({s.at(14.0, 3000.0), s.at(10.0, 3000.0)}, mod::kShift);
  s.d.advance(0.1);
  got = s.shares();
  CHECK(got["Low"] == doctest::Approx(0.25f).epsilon(0.02));
  CHECK(got["High"] == doctest::Approx(0.5f).epsilon(0.02));
  CHECK(got["Late"] == doctest::Approx(0.25f).epsilon(0.02));
  // Without Shift it is a new one.
  s.go({s.at(14.0, 200.0), s.at(10.0, 200.0)});
  s.d.advance(0.1);
  CHECK(outlinesOf(s.shape()) == 1);
  CHECK(s.shares()["Low"] == doctest::Approx(1.0f));
}

TEST_CASE("visualizer find: a click, Esc and a lost pointer; Ctrl+Z and Ctrl+Y") {
  Finding s;
  s.tone("Tone", 0x4BB416, 0.0, 64.0, {{500.0f, -30.0f}});
  Keymap keys;
  REQUIRE(keys.bind("global", "Ctrl+Z", "edit.undo").ok());
  REQUIRE(keys.bind("global", "Ctrl+Y", "edit.redo").ok());
  s.d.tree().setKeymap(&s.ctx.actions(), &keys);
  s.see(0, 16);
  s.w->readout().setVisible(false);  // (its card may lie where one paints)
  // A shaky click is a click: nothing is painted.
  const Vec2 p = s.at(8.0, 500.0);
  s.d.down(p), s.d.move({p.x + 2.0f, p.y + 1.0f}), s.d.up({p.x + 2.0f, p.y + 1.0f});
  CHECK(s.ctx.startMarker() == 2 * kBar);
  CHECK_FALSE(s.tool().has());
  s.go({s.at(16.0, 400.0), s.at(24.0, 700.0)});
  s.d.advance(0.6);
  const HighlightShape one = s.shape();
  REQUIRE_FALSE(one.empty());
  // Esc in the middle of the next one, of one that adds: the first is there again, what is left of the press does nothing.
  for (const Mods m : {Mods{mod::kNone}, Mods{mod::kShift}}) {
    const Vec2 q = s.begin({s.at(40.0, 400.0), s.at(50.0, 700.0)}, m);
    CHECK_FALSE(s.shape() == one);
    s.d.press("Escape");
    CHECK(s.shape() == one);
    s.d.move({q.x + 60.0f, q.y}, m);
    s.d.up({q.x + 60.0f, q.y}, PointerButton::Left, m);
    CHECK(s.shape() == one);
  }
  // Steps of the view: painted, added, anew; Esc is one too.
  s.go({s.at(40.0, 400.0), s.at(50.0, 700.0)}, mod::kShift);
  s.d.advance(0.6);
  const HighlightShape two = s.shape();
  CHECK(two.contains({20.0 * kBeat, static_cast<double>(dsp::sourceRowOf(530.0f))}));
  s.go({s.at(4.0, 4000.0), s.at(6.0, 5000.0)});
  s.d.advance(0.6);
  const HighlightShape three = s.shape();
  s.d.press("Escape");
  s.d.advance(0.6);
  CHECK_FALSE(s.tool().has());
  for (const HighlightShape* was : {&three, &two, &one}) {
    REQUIRE(s.d.press("Ctrl+Z") == KeyResult::Action);
    s.d.advance(0.6);
    CHECK(s.shape() == *was);
  }
  REQUIRE(s.d.press("Ctrl+Z") == KeyResult::Action);
  s.d.advance(0.6);
  CHECK_FALSE(s.tool().has());
  for (const HighlightShape* is : {&one, &two, &three}) {
    REQUIRE(s.d.press("Ctrl+Y") == KeyResult::Action);
    s.d.advance(0.6);
    CHECK(s.shape() == *is);
  }
  // A click beside it takes it away, as with a loop.
  s.d.click(s.at(30.0, 5000.0));
  CHECK_FALSE(s.tool().has());
}

TEST_CASE("visualizer find: the brush's size: the strip, Alt + drag; its own, and remembered") {
  Finding s;
  s.tone("Tone", 0x4BB416, 0.0, 64.0, {{500.0f, -30.0f}});
  s.see(0, 16);
  const double eq = s.w->tools().settings().size;
  CHECK(s.w->tools().finding() == FindSettings{});
  const Vec2 p = s.at(20.0, 500.0);
  s.d.move(p);
  REQUIRE(s.ring().has_value());
  // Alt + drag sideways: a px for a px. Nothing is painted, no marker set; the ring stays where it was taken hold of.
  s.d.down(p, PointerButton::Left, mod::kAlt);
  s.d.move({p.x + 20.0f, p.y + 9.0f}, mod::kAlt);
  CHECK(s.w->tools().finding().size == 44.0);
  CHECK(s.ring()->x == doctest::Approx(p.x));
  s.d.move({p.x + 36.0f, p.y}, mod::kAlt);
  s.d.up({p.x + 36.0f, p.y}, PointerButton::Left, mod::kAlt);
  CHECK(s.w->tools().finding().size == 60.0);
  CHECK(dynamic_cast<const DragBox&>(*s.w->tools().find("find-size")).value() == 60.0);
  CHECK(s.ctx.viewPrefs().visualizerFindSize == 60);
  CHECK_FALSE(s.tool().has());
  CHECK(s.ctx.startMarker() == 0);
  CHECK(s.w->tools().settings().size == eq);  // (the EQ brush has its own)
  // Esc: as it was. No further than it goes.
  s.d.down(p, PointerButton::Left, mod::kAlt);
  s.d.move({p.x + 500.0f, p.y}, mod::kAlt);
  CHECK(s.w->tools().finding().size == PaintSettings::kMaxSize);
  s.d.press("Escape");
  s.d.up({p.x + 500.0f, p.y}, PointerButton::Left, mod::kAlt);
  CHECK(s.w->tools().finding().size == 60.0);
  s.d.down(p, PointerButton::Left, mod::kAlt);
  s.d.move({p.x - 500.0f, p.y}, mod::kAlt);
  CHECK(s.w->tools().finding().size == PaintSettings::kMinSize);
  s.d.press("Escape");
  s.d.up(p, PointerButton::Left, mod::kAlt);
  // What it paints is as large.
  s.go({s.at(20.0, 500.0), s.at(30.0, 500.0)});
  CHECK(s.shape().bounds().x0 == doctest::Approx(20.0 * kBeat - s.brushTicks()).epsilon(0.002));
  // The strip's box.
  const Vec2 box = centre(s.w->tools().find("find-size")->rect());
  s.d.drag(box, {box.x, box.y + 20.0f}, 5);
  const double less = s.w->tools().finding().size;
  CHECK(less < 60.0);
  CHECK(s.ctx.viewPrefs().visualizerFindSize == static_cast<uint8_t>(less));
  s.go({s.at(20.0, 500.0), s.at(30.0, 500.0)});
  CHECK(s.shape().bounds().x0 == doctest::Approx(20.0 * kBeat - s.brushTicks()).epsilon(0.002));
  // The wheel stays the picture's: who looks for something zooms.
  const double zoom = s.w->print().pxPerTick();
  (void)s.d.wheel(s.at(20.0, 500.0), 2.0f, 0.0f, mod::kCtrl);
  s.d.advance(0.5);
  CHECK(s.w->print().pxPerTick() > zoom);
  CHECK(s.w->tools().finding().size == less);
  // The next window has it, and the way to draw.
  s.press("find-region");
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.5);
  s.see(0, 16);
  CHECK(s.w->tools().finding() == FindSettings{true, less});
  s.go({s.at(20.0, 300.0), s.at(20.0, 900.0), s.at(30.0, 900.0), s.at(30.0, 300.0)});
  CHECK(s.shape().bounds().x0 == doctest::Approx(20.0 * kBeat).epsilon(0.002));  // (a loop)
}

TEST_CASE("visualizer find: Brush and Region: the strip, what is there stays, each draws in its own way") {
  Finding s(1280, 640);
  s.tone("Tone", 0x4BB416, 0.0, 64.0, {{500.0f, -30.0f}});
  s.see(0, 16);
  const auto& strip = s.w->tools();
  const auto on = [&](const char* name) { return dynamic_cast<const Toggle&>(*strip.find(name)).on(); };
  const auto shown = [&](const char* name) { return strip.find(name)->visible() && !strip.find(name)->rect().empty(); };
  CHECK(on("find-brush"));
  CHECK_FALSE(on("find-region"));
  CHECK(shown("find-size"));
  s.go({s.at(20.0, 300.0), s.at(30.0, 900.0)});
  const HighlightShape painted = s.shape();
  s.press("find-region");
  s.d.advance(0.1);
  CHECK(on("find-region"));
  CHECK_FALSE(on("find-brush"));
  CHECK_FALSE(shown("find-size"));
  CHECK(s.shape() == painted);
  CHECK(s.ctx.viewPrefs().visualizerFindRegion);
  s.press("find-region");  // (one of the two it is)
  CHECK(on("find-region"));
  // A drag inside what was painted moves it; Shift a box; else a loop. No ring.
  s.d.move(s.at(22.0, 380.0));
  CHECK_FALSE(s.ring().has_value());
  s.d.drag(s.at(22.0, 370.0), s.at(26.0, 370.0), 6);
  CHECK(s.shape().bounds().x0 == doctest::Approx(painted.bounds().x0 + 4.0 * kBeat).epsilon(0.002));
  CHECK(s.shape().area() == doctest::Approx(painted.area()).epsilon(1e-6));
  s.d.drag(s.at(40.0, 300.0), s.at(50.0, 900.0), 6, mod::kShift);
  CHECK(s.shape().isBox());
  // Back with the brush, over the box: painted anew, not moved; with Shift the box and what is painted.
  const HighlightShape boxed = s.shape();
  s.press("find-brush");
  CHECK(s.shape() == boxed);
  s.go({s.at(50.0, 600.0), s.at(56.0, 600.0)}, mod::kShift);
  CHECK(s.shape().bounds().x0 == doctest::Approx(40.0 * kBeat).epsilon(0.002));
  CHECK(s.shape().bounds().x1 == doctest::Approx(56.0 * kBeat + s.brushTicks()).epsilon(0.002));
  CHECK(outlinesOf(s.shape()) == 1);
  s.go({s.at(44.0, 600.0), s.at(46.0, 600.0)});
  CHECK(s.shape().bounds().x0 == doctest::Approx(44.0 * kBeat - s.brushTicks()).epsilon(0.002));
}

TEST_CASE("visualizer find: a ring where the brush is, and none with another tool in hand or beside the picture") {
  Finding s(1100, 560);
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const Vec2 p = s.middle();
  s.d.move(p);
  REQUIRE(s.ring().has_value());
  CHECK(s.ring()->x == doctest::Approx(p.x));
  CHECK(s.ring()->y == doctest::Approx(p.y));
  s.d.move({p.x + 40.0f, p.y + 12.0f});
  CHECK(s.ring()->x == doctest::Approx(p.x + 40.0f));
  s.d.leave();
  CHECK_FALSE(s.ring().has_value());
  s.d.move(p);
  REQUIRE(s.ring().has_value());
  s.hold(PlotMode::EqBrush);
  s.d.move({p.x + 3.0f, p.y});
  CHECK_FALSE(s.ring().has_value());
  s.hold(PlotMode::EqLine);
  s.d.move({p.x - 3.0f, p.y});
  CHECK_FALSE(s.ring().has_value());
  s.hold(PlotMode::Find);
  s.d.move(p);
  CHECK(s.ring().has_value());
  // Taken up with the pointer over the picture, as by a key: it does not stay behind.
  s.hold(PlotMode::EqBrush);
  CHECK_FALSE(s.ring().has_value());
  // Nor where the picture is turned to the front under a pointer that rests, as by Ctrl+Z.
  s.hold(PlotMode::Find);
  s.to("turned");
  s.d.move(s.turn().onLand(6.0 * kB, 300.0));  // (the land ends at the start marker, at 8)
  s.d.advance(0.05);
  REQUIRE(s.ring().has_value());
  s.turn().setMode(visualizer::TurnMode::Front, false);
  s.d.advance(0.05);
  CHECK_FALSE(s.ring().has_value());
}

TEST_CASE("visualizer find: what is drawn again is all that changed") {
  Finding s(1100, 560);
  s.many(6);
  s.w = &s.Stage::open({0, 0, 1100, 560});
  s.bars(*s.w, 0, 12);
  REQUIRE(s.d.enableGpu().ok());
  s.settle();
  const auto part = [&](Vec2 to, Mods m, const char* what) {  // one move, and nothing of the picture is another one but where it said so
    CAPTURE(what);
    s.settle(0.2);
    const Image before = s.picture();
    s.d.tree().damage().clear();
    std::vector<IRect> said;
    s.d.move(to, m);
    IRect regions[Damage::kMaxRects];
    int64_t area = 0;
    const uint32_t n = s.d.tree().damageRects(regions, area);
    said.assign(regions, regions + n);
    const Image after = s.picture();
    const IRect plot = s.w->print().plotRect(), card = s.w->readout().card();
    int beyond = 0, changed = 0;
    for (int32_t y = plot.y; y < plot.bottom(); ++y)
      for (int32_t x = plot.x; x < plot.right(); ++x) {
        const Vec2 c{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
        if (card.contains(c)) continue;  // (it says its own)
        const uint8_t *a = before.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), *b = after.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        if (std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) < 4) continue;
        ++changed;
        const bool in = std::any_of(said.begin(), said.end(), [&](const IRect& r) { return r.contains(c); });
        beyond += in ? 0 : 1;
      }
    CHECK(changed > 0);
    CHECK(beyond == 0);
    return area;
  };
  const Vec2 p = centre(s.w->print().plotRect());
  s.w->readout().setVisible(false);
  s.d.move({p.x - 200.0f, p.y});
  CHECK(part({p.x - 190.0f, p.y + 5.0f}, mod::kNone, "the ring") < 200 * 200);
  s.d.down({p.x - 190.0f, p.y + 5.0f});
  s.d.move({p.x - 170.0f, p.y});
  const int64_t all = int64_t{s.w->print().plotRect().w} * s.w->print().plotRect().h;
  for (int i = 0; i < 12; ++i) {
    const float a = 0.55f * static_cast<float>(i);
    CHECK(part({p.x - 100.0f + 70.0f * std::cos(a), p.y + 60.0f * std::sin(a)}, mod::kNone, "a stroke") < all / 4);
  }
  s.d.up(p);
}

// ---- turned ----------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer find: turned, a stroke covers what it goes over there, lit as it is painted; the land lies still under the hand") {
  Finding s(1100, 560);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.w->readout().setVisible(false);
  s.to("turned");
  const cam3d::Pose was = s.turn().pose();
  // A way along one frequency on which nothing stands before the land.
  double hz = 0.0, first = 0.0, last = 0.0;
  for (const double f : {3000.0, 2200.0, 1500.0, 1000.0, 700.0, 450.0, 300.0})
    for (double b = 7.0; b < 11.0; b += 0.25) {
      double e = b;
      while (e < 11.5 && vtest::inSight(s, e * kB, f)) e += 0.125;
      if (e - b > last - first) hz = f, first = b, last = e - 0.125;
    }
  CAPTURE(hz); CAPTURE(first); CAPTURE(last);
  REQUIRE(last - first > 0.5);
  const Vec2 from = s.turn().onLand(first * kB, hz);
  const auto window = [&] { return std::pair{s.turn().window().t0, s.turn().window().t1}; };
  const auto still = window();
  s.d.move(from);
  REQUIRE(s.ring().has_value());
  s.d.down(from);
  for (int i = 1; i <= 20; ++i) {
    s.d.move(vtest::ledTo(s, from, (first + (last - first) * i / 20.0) * kB, hz));
    s.d.advance(1.0 / 60.0);
  }
  CHECK(s.tool().shows());
  CHECK(s.turn().pose() == was);
  CHECK(window() == still);
  const Image painting = s.picture();
  s.d.up(vtest::ledTo(s, from, last * kB, hz));
  s.settle();
  REQUIRE(s.tool().has());
  const HighlightShape one = s.shape();
  const double wide = s.brushTicks() / kB, row = static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)));
  CHECK(one.bounds().x0 / kB == doctest::Approx(first - wide).epsilon(0.004));
  CHECK(one.bounds().x1 / kB == doctest::Approx(last + wide).epsilon(0.004));
  for (double b = first; b <= last; b += 0.05) CHECK(one.contains({b * kB, row}));
  CHECK(s.ctx.startMarker() == std::llround(one.begins()));
  CHECK(s.turn().pose() == was);
  CHECK(window() == still);  // (the start marker is where it begins now; both are in the box as it is)
  // All else was dark while it was painted, what is in it was not.
  s.d.leave();
  (void)s.w->readout().clear();
  s.ctx.setStartMarker(12 * kBar);
  s.settle();
  const Image bare = s.picture();
  const auto light = [&](const Image& img, double bar) {
    double sum = 0.0;
    const Vec2 p = s.turn().onLand(bar * kB, hz);
    for (int dy = -4; dy <= 4; ++dy)
      for (int dx = -4; dx <= 4; ++dx) {
        const uint8_t* c = img.pixel(static_cast<uint32_t>(p.x + static_cast<float>(dx)), static_cast<uint32_t>(p.y + static_cast<float>(dy)));
        sum += c[0] + c[1] + c[2];
      }
    return sum;
  };
  CHECK(light(painting, 0.5 * (first + last)) > 0.9 * light(bare, 0.5 * (first + last)));
  const IRect r = s.w->print().rect();
  CHECK(vtest::apart(painting, bare, {r.x + r.w / 8, r.y + r.h / 2, r.w / 8, r.h / 4}).second > 1.0);
  // Anew, and added to: the land lies still under both, from the first px on.
  for (const Mods m : {Mods{mod::kNone}, Mods{mod::kNone}, Mods{mod::kShift}}) {
    const Vec2 again = s.turn().onLand((first + 0.1) * kB, hz);
    const auto at = window();
    s.d.move(again, m), s.d.down(again, PointerButton::Left, m);
    for (int i = 1; i <= 20; ++i) {
      s.d.move({again.x + 2.0f * static_cast<float>(i), again.y}, m);
      s.d.advance(1.0 / 60.0);
      CHECK(window() == at);
    }
    s.d.up({again.x + 40.0f, again.y}, PointerButton::Left, m);
    s.settle();
    CHECK(window() == at);
  }
  // The marker somewhere else, by hand: it lies still for that too (VS.48).
  s.ctx.setStartMarker(8 * kBar);
  s.settle();
  CHECK(window() == still);
}

TEST_CASE("visualizer find: beside what lies on the land a card takes the side with the most room, keeps it, and goes no further than it must") {
  const IRect area{0, 0, 1000, 600}, nowhere{};
  CardSide side = CardSide::None;
  const auto put = [&](const IRect& region, const IRect& card, bool drags) { return placeBeside(region, 200, 150, area, 10, card, drags, side); };
  CHECK(put({400, 100, 100, 100}, nowhere, true) == IRect{510, 100, 200, 150});
  CHECK(side == CardSide::Right);
  side = CardSide::None;
  CHECK(put({600, 100, 100, 100}, nowhere, true) == IRect{390, 100, 200, 150});  // (there would be room on its right, too)
  CHECK(side == CardSide::Left);
  side = CardSide::None;
  CHECK(put({100, 20, 820, 100}, nowhere, true) == IRect{100, 130, 200, 150});
  CHECK(side == CardSide::Below);
  side = CardSide::None;
  CHECK(put({0, 0, 795, 600}, nowhere, true) == IRect{800, 0, 200, 150});  // less than the gap, and beside it all the same
  // A peak comes in, and goes out again: it stays where it is, as long as it is beside it and not far off.
  side = CardSide::Right;
  CHECK(put({400, 20, 100, 200}, {510, 100, 200, 150}, true) == IRect{510, 100, 200, 150});
  CHECK(put({400, 20, 120, 200}, {510, 100, 200, 150}, true) == IRect{530, 100, 200, 150});
  CHECK(put({400, 20, 90, 200}, {530, 100, 200, 150}, true) == IRect{530, 100, 200, 150});
  CHECK(put({400, 20, 20, 200}, {530, 100, 200, 150}, true) == IRect{470, 100, 200, 150});
  CHECK(put({400, 300, 100, 100}, {510, 100, 200, 150}, true) == IRect{510, 190, 200, 150});
  // Painted under it: in the drag it has its side, and after it a place that is free.
  CHECK(put({400, 100, 500, 100}, {510, 100, 200, 150}, true) == IRect{800, 100, 200, 150});
  CHECK(side == CardSide::Right);
  CHECK(put({400, 100, 500, 100}, {800, 100, 200, 150}, false) == IRect{800, 210, 200, 150});
  CHECK(side == CardSide::Below);
  // No room anywhere: the corner, and in a drag no other one.
  const IRect corner = put({20, 20, 900, 560}, {800, 210, 200, 150}, false);
  CHECK(side == CardSide::None);
  CHECK(corner.right() == 1000);
  CHECK(put({200, 10, 780, 560}, corner, true) == corner);
  // Wherever there is room it is never over it.
  std::mt19937 rng(3);
  std::uniform_int_distribution<int32_t> u(0, 1000);
  IRect at{};
  for (int i = 0; i < 4000; ++i) {
    const int32_t x = u(rng), y = u(rng) * 6 / 10;
    const IRect g{x, y, 1 + u(rng) * (1000 - x) / 1000, 1 + u(rng) * (600 - y) / 1000};
    at = put(g, i % 7 == 0 ? nowhere : at, false);
    const bool room = g.x >= 200 || 1000 - g.right() >= 200 || g.y >= 150 || 600 - g.bottom() >= 150;
    REQUIRE(at.x >= 0);
    REQUIRE(at.y >= 0);
    REQUIRE(at.right() <= 1000);
    REQUIRE(at.bottom() <= 600);
    REQUIRE(intersect(at, g).empty() == room);
  }
}

TEST_CASE("visualizer find: the line around a highlight on the land is closed, there as often as a loop has it, and open where it goes on over a seam") {
  HighlightTool tool(0.0, 1e18);
  PlotMap m;
  m.rect = {0, 0, 2000, 500}, m.row1 = 500.0;
  struct Way {
    size_t points = 0;
    bool closed = false;
    float x0 = 1e9f, x1 = -1e9f;
  };
  const auto ways = [&] {
    std::vector<Way> out;
    tool.edge(m, [&](const PlotTool::Line& l) {
      Way w{l.points.size(), l.points.front().x == l.points.back().x && l.points.front().y == l.points.back().y};
      for (const Vec2& p : l.points) w.x0 = std::min(w.x0, p.x), w.x1 = std::max(w.x1, p.x);
      out.push_back(w);
    });
    return out;
  };
  CHECK(ways().empty());
  tool.put(boxOf(100, 50, 300, 90));
  REQUIRE(ways().size() == 1);
  CHECK(ways()[0].closed);
  CHECK(ways()[0].points == 5);
  for (double PlotMap::*seam : {&PlotMap::ends, &PlotMap::begins}) {  // the song goes on elsewhere at one of its sides: that is none
    const double was = m.*seam;
    m.*seam = seam == &PlotMap::ends ? 300.0 : 100.0;
    REQUIRE(ways().size() == 1);
    CHECK_FALSE(ways()[0].closed);
    CHECK(ways()[0].points == 4);
    CHECK(ways()[0].x0 == 100.0f);
    CHECK(ways()[0].x1 == 300.0f);
    m.*seam = was;
  }
  // A hole has one of its own.
  std::vector<HighlightPoint> ring;
  for (int i = 0; i <= 40; ++i) ring.push_back({700.0 + 80.0 * std::cos(0.16 * i), 250.0 + 80.0 * std::sin(0.16 * i)});
  tool.put(stroke(ring, 20.0));
  REQUIRE(ways().size() == 2);
  CHECK(ways()[0].closed);
  CHECK(ways()[1].closed);
  // Over a loop's end: as it was drawn, and once more where the loop has the rest of it.
  HighlightShape s = boxOf(900, 50, 1100, 90);
  s.goRound(200.0, 1000.0);
  tool.put(s);
  REQUIRE(ways().size() == 2);
  for (const Way& w : ways()) CHECK(w.closed);
  CHECK(ways()[0].x1 == 1100.0f);
  CHECK(ways()[1].x1 == 300.0f);
}

TEST_CASE("visualizer find: turned, a light line goes around what is painted, whatever is in hand, and is seen faintly behind a ridge") {
  Finding s(1100, 560);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.w->readout().setVisible(false);
  s.to("turned");
  s.d.leave();
  s.settle();
  const Image bare = s.picture();
  // Across the frequencies, so over ridges and behind them.
  std::optional<Vec2> from;
  double bar = 7.5;
  for (; bar < 10.5 && !from; bar += from ? 0.0 : 0.125)
    if (vtest::inSight(s, bar * kB, 220.0)) from = s.turn().onLand(bar * kB, 220.0);
  REQUIRE(from.has_value());
  const double on = s.turn().spotAt(*from)->tick;
  s.d.move(*from), s.d.down(*from);
  Vec2 end = *from;
  for (int i = 1; i <= 30; ++i) {
    end = vtest::ledTo(s, *from, on, 220.0 * std::pow(12.0, i / 30.0));
    s.d.move(end);
    s.d.advance(1.0 / 60.0);
  }
  REQUIRE(s.tool().shows());
  // How much lighter than without it, in all three colours, in the best place at or over each of its points: the line lies on the peaks there.
  struct Seen {
    int clear = 0, inSight = 0, faint = 0, hidden = 0;
  };
  const auto look = [&](const Image& with, const Image& without, std::optional<Vec2> hand) {
    Seen n;
    const IRect r = s.w->print().rect();
    s.shape().drawn([&](std::span<const HighlightPoint> points) {
      for (const HighlightPoint& h : points) {
        const double hz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(h.row)));
        const Vec2 p = s.turn().onLand(h.x, hz);
        if (!r.contains({p.x - 4.0f, p.y - 44.0f}) || !r.contains({p.x + 4.0f, p.y + 8.0f})) continue;
        if (hand && std::hypot(p.x - hand->x, p.y - hand->y) < 80.0f) continue;  // (the brush's ring is there)
        int most = 0;
        for (int dy = -40; dy <= 4; ++dy)
          for (int dx = -2; dx <= 2; ++dx) {
            const auto x = static_cast<uint32_t>(p.x + static_cast<float>(dx)), y = static_cast<uint32_t>(p.y + static_cast<float>(dy));
            const uint8_t *a = with.pixel(x, y), *b = without.pixel(x, y);
            most = std::max(most, std::min({a[0] - b[0], a[1] - b[1], a[2] - b[2]}));
          }
        const bool sight = vtest::inSight(s, h.x, hz);
        ++(sight ? n.inSight : n.hidden);
        if (sight) n.clear += most > 90 ? 1 : 0;
        else n.faint += most > 30 ? 1 : 0;
      }
    });
    MESSAGE("in sight " << n.clear << " of " << n.inSight << ", hidden " << n.faint << " of " << n.hidden);
    return n;
  };
  const Seen painting = look(s.picture(), bare, end);
  CHECK(painting.inSight > 10);
  CHECK(painting.clear >= 0.9 * painting.inSight);
  CHECK(painting.faint >= 0.7 * painting.hidden);  // (few: the ring is over most of what is hidden here)
  s.d.up(end);
  // Done, and with another tool in hand.
  for (const PlotMode m : {PlotMode::Find, PlotMode::EqLine}) {
    CAPTURE(static_cast<int>(m));
    s.hold(m);
    s.ctx.setStartMarker(12 * kBar);
    s.d.leave();
    s.settle();
    const Image with = s.picture();
    const HighlightShape was = s.shape();
    s.w->readout().put({}, {}, On::None);
    s.settle();
    const Image without = s.picture();
    s.w->readout().put(was, {}, On::Song);
    s.ctx.setStartMarker(12 * kBar);
    s.settle();
    const Seen n = look(with, without, std::nullopt);
    CHECK(n.inSight > 10);
    CHECK(n.clear >= 0.9 * n.inSight);
    CHECK(n.hidden > 5);
    CHECK(n.faint >= 0.7 * n.hidden);
  }
}

TEST_CASE("visualizer find: turned, the light line is where it belongs also in the frames that only move it along") {
  Finding s(1100, 560);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.w->readout().setVisible(false);
  s.to("turned");
  s.go({s.turn().onLand(8.0 * kB, 300.0), s.turn().onLand(9.0 * kB, 700.0)});
  REQUIRE(s.tool().shows());
  const HighlightShape was = s.shape();
  s.ctx.setStartMarker(12 * kBar);
  s.d.leave();
  s.settle();
  using vtest::LightLine;
  const auto frame = [&] {
    REQUIRE(s.d.render().ok());
    return LightLine(s.d.drawList());
  };
  // The same frame with the line laid from the beginning.
  const auto anew = [&] {
    s.w->readout().put({}, {}, On::None);
    REQUIRE(frame().points.empty());
    s.w->readout().put(was, {}, On::Song);
    s.ctx.setStartMarker(12 * kBar);
    return frame();
  };
  const LightLine there = frame();
  REQUIRE(there.points.size() > 40);
  CHECK(LightLine::apart(there, anew()) < 0.01);
  // The land is turned under it, and gets another shape there.
  s.turnBy(25.0, 5.0);
  s.d.leave();
  s.settle();
  const LightLine turned = frame();
  CHECK(LightLine::apart(turned, there) > 30.0);
  CHECK(LightLine::apart(turned, anew()) < 0.01);
  dsp::SourceColumn loud;
  std::fill(loud.power.begin(), loud.power.end(), 1.0e-2f);
  loud.frames = 512.0, loud.silent = false;
  const VisualizerSource& v = *s.port.byName("Pad");
  s.port.store.write(v.source, 32.0 * kBeat, 36.0 * kBeat, v.revision, loud), s.port.store.flush(v.source);
  s.port.changed();
  s.settle();
  const LightLine higher = frame();
  CHECK(LightLine::apart(higher, turned) > 10.0);
  CHECK(LightLine::apart(higher, anew()) < 0.01);
  // The song plays and is scrolled meanwhile, one frame after the other; the land has gone under it for up to a bar and a half when it is
  // looked at. (By itself nothing goes while something is highlighted.)
  s.ctx.play();
  double at = 10.0, most = 0.0, moved = 1.0e9;  // (in view, also when it has been scrolled: else a page is turned)
  LightLine last = frame();
  for (int i = 1; i <= 180; ++i) {
    at += 1.0 / 120.0;
    s.transport.setPlayheadTick(static_cast<Ticks>(at * kB));
    s.w->print().setTimeView(s.w->print().originTick() + kB / 120.0, s.w->print().pxPerTick());
    s.d.advance(1.0 / 60.0);
    LightLine now = frame();
    if (i % 23 != 0) continue;
    moved = std::min(moved, LightLine::apart(now, last));
    most = std::max(most, LightLine::apart(now, anew()));
    last = std::move(now);
  }
  MESSAGE("while the song plays: " << most << " px at most from the line laid anew; it moved by " << moved << " px at least");
  CHECK(moved > 5.0);  // (the land really went on under it; how far depends on how high the picture is)
  CHECK(most < 3.0);
  s.ctx.togglePlay();
}

TEST_CASE("visualizer find: turned, the card stands beside what is painted, on one side from a stroke's beginning to its end; a song that plays leaves it there") {
  Finding s(1400, 860);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.to("turned");
  const HighlightReadout& card = s.w->readout();
  const TurnView& turn = s.turn();
  const auto place = [&] { return turn.placeOf(s.shape()); };
  const auto sideOf = [&]() -> char {
    const IRect c = card.card(), g = *place();
    return c.x >= g.right() ? 'r' : c.right() <= g.x ? 'l' : c.y >= g.bottom() ? 'b' : c.bottom() <= g.y ? 'a' : 'o';
  };
  const IRect land = s.w->print().rect();
  for (const auto& [right, first] : {std::pair{false, true}, std::pair{true, true}, std::pair{false, false}}) {  // where it begins; it goes to the middle
    CAPTURE(right);
    CAPTURE(first);
    if (first) (void)s.w->readout().clear();  // (else there is one, whose card is on the other side)
    Vec2 p{};
    bool found = false;
    for (const float down : {0.55f, 0.65f, 0.45f, 0.75f, 0.35f}) {
      if (found) break;
      p = {static_cast<float>(land.x) + (right ? 0.62f : 0.36f) * static_cast<float>(land.w), static_cast<float>(land.y) + down * static_cast<float>(land.h)};
      found = turn.spotAt(p).has_value() && !card.card().contains(p);
    }
    REQUIRE(found);
    s.d.move(p), s.d.down(p);
    char side = 0;
    IRect was;
    const float by = right ? -6.0f : 6.0f;
    for (int i = 1; i <= 24; ++i) {
      s.d.move({p.x + by * static_cast<float>(i), p.y});
      s.d.advance(1.0 / 60.0);
      if (i < 3) continue;  // (it has numbers by then)
      REQUIRE_FALSE(card.card().empty());
      REQUIRE(place().has_value());
      if (side == 0) side = sideOf(), was = card.card();
      CHECK(sideOf() == side);
      if (card.card().h == was.h) CHECK((side == 'r' || side == 'l' ? card.card().y == was.y : card.card().x == was.x));
      was = card.card();
    }
    CHECK(side == (right ? 'l' : 'r'));  // the one with more room when it began
    s.d.up({p.x + 24.0f * by, p.y});
    s.settle();
    REQUIRE_FALSE(card.card().empty());
    CHECK(sideOf() == side);
    // All that is seen of it is in the box it stands beside.
    const IRect g = *place();
    const HighlightShape::Bounds& b = s.shape().bounds();
    int beyond = 0, there = 0;
    for (int i = 0; i <= 20; ++i)
      for (int k = 0; k <= 20; ++k) {
        const HighlightPoint h{b.x0 + (b.x1 - b.x0) * i / 20.0, b.row0 + (b.row1 - b.row0) * k / 20.0};
        const double hz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(h.row)));
        if (!s.shape().contains(h) || !vtest::inSight(s, h.x, hz)) continue;
        const Vec2 at = turn.onLand(h.x, hz);
        ++there;
        beyond += at.x < static_cast<float>(g.x) - 4.0f || at.x > static_cast<float>(g.right()) + 4.0f || at.y < static_cast<float>(g.y) - 10.0f || at.y > static_cast<float>(g.bottom()) + 4.0f ? 1 : 0;
      }
    CHECK(there > 20);
    CHECK(beyond == 0);
  }
  // Turned, and moved: it goes along, and is never over it.
  s.d.leave();
  for (const auto& [yaw, pitch] : {std::pair{20.0, 0.0}, std::pair{0.0, 15.0}, std::pair{-40.0, -10.0}}) {
    s.turnBy(yaw, pitch);
    s.settle();
    if (!place()) continue;
    REQUIRE_FALSE(card.card().empty());
    CHECK(sideOf() != 'o');
  }
  // Nothing goes on for it at rest.
  const uint64_t frames = turn.frames();
  s.d.advance(1.0);
  CHECK(turn.frames() - frames <= 1);
  // The song plays: what is highlighted stays in view, and the land with it (VS.48).
  REQUIRE(place().has_value());
  s.transport.setPlayheadTick(static_cast<Ticks>(s.shape().bounds().x1));
  const IRect before = card.card(), lay = *place();
  s.ctx.play();
  int moved = 0;
  for (int i = 0; i < 90; ++i) {
    s.transport.setPlayheadTick(static_cast<Ticks>(s.shape().bounds().x1 + 0.02 * kB * i));
    s.d.advance(1.0 / 60.0);
    if (i % 8 == 0) REQUIRE(s.d.render().ok());
    moved += card.card().x != before.x || card.card().y != before.y ? 1 : 0;
  }
  CHECK(moved == 0);
  CHECK(place() == lay);
  s.ctx.togglePlay();
  s.settle(1.0);
  if (place()) CHECK(sideOf() != 'o');
  // Flat again: beside it there.
  s.to("flat");
  const PlotMap m = s.map();
  const HighlightShape::Bounds& b = s.shape().bounds();
  const IRect c = card.card();
  REQUIRE_FALSE(c.empty());
  CHECK((static_cast<float>(c.x) >= m.xOf(b.x1) || static_cast<float>(c.right()) <= m.xOf(b.x0) || static_cast<float>(c.y) >= m.yOf(b.row0) || static_cast<float>(c.bottom()) <= m.yOf(b.row1)));
}

// ---- the stereo image ------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer find: in the stereo image, by pan and frequency; a ring around a place leaves it out") {
  Finding s(1280, 800, true);
  s.tone("Left", 0xEF7B7B, 0.0, 8.0, {{300.0f, -30.0f, -0.6f, 0.0f}});
  s.tone("Right", 0x4BB416, 0.0, 8.0, {{300.0f, -30.0f, 0.6f, 0.0f}});
  s.tone("Middle", 0x8499F0, 0.0, 8.0, {{300.0f, -20.0f, 0.0f, 0.0f}});
  s.tone("High", 0xE0B32A, 0.0, 8.0, {{4000.0f, -10.0f, -0.6f, 0.0f}});
  s.see(0, 8);
  s.d.advance(1.0);
  s.w->readout().setVisible(false);
  const HighlightTool& t = s.tool(On::Stereo);
  s.go({s.inImage(-0.75f, 300.0f), s.inImage(-0.45f, 300.0f)});
  s.d.advance(0.1);
  REQUIRE(t.has());
  CHECK_FALSE(s.tool().has());
  CHECK(s.w->readout().on() == On::Stereo);
  CHECK(s.shares()["Left"] == doctest::Approx(1.0f));
  s.go({s.inImage(0.45f, 300.0f), s.inImage(0.75f, 300.0f)}, mod::kShift);
  s.d.advance(0.1);
  auto got = s.shares();
  CHECK(got["Left"] == doctest::Approx(0.5f).epsilon(0.01));
  CHECK(got["Right"] == doctest::Approx(0.5f).epsilon(0.01));
  CHECK(got["Middle"] == 0.0f);
  // Around the middle, through both of the others.
  const Vec2 mid = s.inImage(0.0f, 300.0f);
  const float rx = s.inImage(0.6f, 300.0f).x - mid.x;
  std::vector<Vec2> ring;
  for (int i = 0; i <= 24; ++i) ring.push_back({mid.x + rx * std::cos(0.261799388f * static_cast<float>(i)), mid.y + 90.0f * std::sin(0.261799388f * static_cast<float>(i))});
  s.go(ring);
  s.d.advance(0.1);
  CHECK(outlinesOf(t.shape()) == 2);
  got = s.shares();
  CHECK(got["Left"] == doctest::Approx(0.5f).epsilon(0.02));
  CHECK(got["Right"] == doctest::Approx(0.5f).epsilon(0.02));
  CHECK(got["Middle"] == 0.0f);
  s.go({s.inImage(-0.02f, 300.0f), s.inImage(0.02f, 300.0f)}, mod::kShift);
  s.d.advance(0.1);
  CHECK(s.shares()["Middle"] == doctest::Approx(counted(-20.0f) / (counted(-20.0f) + 2.0 * counted(-30.0f))).epsilon(0.02));
  // Its own ring, and none when the pointer is out of it. The size is one for both pictures.
  const Vec2 p = s.inImage(0.2f, 1000.0f);
  s.d.down(p, PointerButton::Left, mod::kAlt), s.d.move({p.x - 10.0f, p.y}, mod::kAlt), s.d.up({p.x - 10.0f, p.y}, PointerButton::Left, mod::kAlt);
  CHECK(s.w->tools().finding().size == 14.0);
  int rings = 0;
  const auto count = [&](const HighlightTool& h) {
    rings = 0;
    h.lines(s.map(), [&](const PlotTool::Line&) { ++rings; });
    return rings;
  };
  s.d.move(p);
  CHECK(count(t) == 1);
  CHECK(count(s.tool()) == 0);
  s.d.move(s.at(10.0, 1000.0));
  CHECK(count(t) == 0);
  CHECK(count(s.tool()) == 1);
  // An EQ tool in hand is for the spectrogram; here one still finds.
  s.d.move(p);
  CHECK(count(t) == 1);
}

// ---- a narrow window -------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer find: the strip has Find's controls beside the tools, or in a row under them; none is cut") {
  for (const uint32_t wide : {1400u, 1100u, 900u, 760u, 620u, 480u}) {
    CAPTURE(wide);
    Finding s(wide, 560);
    s.two();
    s.show(4, 12);
    s.alone("Pad");
    const auto& strip = s.w->tools();
    for (const char* way : {"find-region", "find-brush"}) {
      s.press(way);
      s.settle(0.05);
      const std::vector<IRect> at = vtest::placesOf(strip);
      for (size_t i = 0; i < at.size(); ++i) {
        CHECK(at[i].x >= strip.rect().x);
        CHECK(at[i].right() <= strip.rect().right());
        CHECK(at[i].bottom() <= strip.rect().bottom());
        for (size_t k = i + 1; k < at.size(); ++k) CHECK(intersect(at[i], at[k]).empty());
      }
      for (const char* name : {"find-brush", "find-region"}) CHECK_FALSE(strip.find(name)->rect().empty());
      CHECK(strip.find("find-size")->rect().empty() == (std::string(way) == "find-region"));
      for (const char* name : {"summed", "after", "marks"})
        if (const Widget* b = s.w->find(name); b != nullptr && b->visible())
          for (const IRect& r : at) CHECK(intersect(b->rect(), r).empty());
    }
    // An EQ tool has its own instead.
    s.hold(PlotMode::EqBrush);
    CHECK_FALSE(strip.find("find-brush")->visible());
    CHECK_FALSE(strip.find("find-size")->visible());
  }
}

// ---- pictures, costs -------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer find pictures" * doctest::test_suite("slow")) {
  Finding s(1400, 860, true);
  s.song();
  s.see(6, 20);
  REQUIRE(s.d.enableGpu().ok());
  s.settle();
  const auto swing = [&](double beat, double hz, float dx, float dy, int n) {
    const Vec2 a = s.at(beat, hz);
    std::vector<Vec2> way;
    for (int i = 0; i <= n; ++i) way.push_back({a.x + dx * static_cast<float>(i) / static_cast<float>(n), a.y + dy * std::sin(0.9f * static_cast<float>(i))});
    return way;
  };
  s.d.leave();
  s.d.move(s.at(50.0, 700.0));
  s.save("find_flat_ring");
  Vec2 end = s.begin(swing(50.0, 700.0, 190.0f, 26.0f, 10));
  s.d.advance(0.1);
  s.save("find_flat_painting");
  s.d.up(end);
  s.go(swing(42.0, 150.0, 90.0f, 8.0f, 6), mod::kShift);
  s.d.advance(0.4);
  s.save("find_flat");
  s.d.press("Escape");
  end = s.begin({s.inImage(-0.6f, 500.0f), s.inImage(-0.3f, 900.0f), s.inImage(-0.1f, 420.0f)});
  s.d.advance(0.5);
  s.save("find_stereo");
  s.d.up(end);
  s.d.press("Escape");
  s.to("turned");
  s.ctx.setStartMarker(18 * kBar);
  s.settle(1.0);
  const Vec2 m = centre(s.w->print().rect());
  s.d.move({m.x - 130.0f, m.y - 30.0f});
  s.d.advance(0.1);
  s.save("find_turned_ring");
  end = s.begin({{m.x - 130.0f, m.y - 30.0f}, {m.x - 20.0f, m.y - 10.0f}, {m.x + 40.0f, m.y - 60.0f}, {m.x + 100.0f, m.y - 20.0f}});
  s.settle(0.1);
  s.save("find_turned_painting");
  s.d.up(end);
  s.go({{m.x - 220.0f, m.y + 20.0f}, {m.x - 170.0f, m.y + 60.0f}}, mod::kShift);
  s.d.leave();
  s.settle(1.0);
  s.save("find_turned");
  // The same with a loop, as it was.
  s.w->tools().setFind({true, 24.0}), s.w->readout().setFind({true, 24.0});
  end = s.begin({{m.x - 130.0f, m.y - 40.0f}, {m.x + 60.0f, m.y - 70.0f}, {m.x + 100.0f, m.y - 10.0f}, {m.x - 100.0f, m.y}});
  s.settle(0.1);
  s.save("find_turned_region");
  s.d.up(end);
}

TEST_CASE("visualizer find costs (perf)" * doctest::test_suite("perf")) {
  Finding s(2560, 1440, true);
  s.many(16);
  s.see(0, 16);
  s.d.advance(1.0);
  (void)pq::test::threadCpuUs();
  // A move with everything it leads to but drawing: the outline, the frame's measuring and texts. `region`: a loop around as much.
  const auto cost = [&](const std::string& what, On on, Vec2 from, Vec2 by, double size, bool region, Mods m, float turns) {
    s.w->tools().setFind({region, size});
    s.w->readout().setFind(s.w->tools().finding());
    const auto place = [&](float u) {
      return region ? Vec2{from.x + 0.5f * by.x * (1.0f - std::cos(6.2f * u)), from.y + by.y * std::sin(6.2f * u)} : Vec2{from.x + u * by.x, from.y + by.y * std::sin(turns * u)};
    };
    std::vector<double> us;
    if (region) (void)s.w->readout().clear();
    s.w->readout().setVisible(true);
    s.d.move(from, m), s.d.down(from, PointerButton::Left, m);
    for (int i = 1; i <= 240; ++i) {
      const double c0 = pq::test::threadCpuUs();
      s.d.move(place(static_cast<float>(i) / 240.0f), m);
      s.w->readout().onFrame(s.d.tree().now());
      us.push_back(pq::test::threadCpuUs() - c0);
      if (i % 8 == 0) s.d.step();
    }
    s.d.up(place(1.0f), PointerButton::Left, m);
    std::sort(us.begin(), us.end());
    REQUIRE(s.w->readout().on() == on);
    const HighlightShape& h = s.tool(on).shape();
    MESSAGE(what << ": " << us[us.size() / 2] << " us median, " << us[us.size() * 95 / 100] << " us p95, " << us.back() << " us at most; " << h.points().size() << " points");
    return us[us.size() / 2];
  };
  for (const double bars : {8.0, 80.0}) {
    CAPTURE(bars);
    if (bars > 16.0) {
      dsp::SourceColumn full;
      std::fill(full.power.begin(), full.power.end(), 1.0e-4f);
      full.frames = 512.0, full.silent = false;
      for (const VisualizerSource& v : s.port.list) s.port.store.write(v.source, 64.0 * kBeat, 440.0 * kBeat, v.revision, full), s.port.store.flush(v.source);
      s.port.changed();
    }
    s.bars(*s.w, 0, 1.5 * bars);
    s.d.advance(0.2);
    const auto wide = static_cast<float>(bars * kB * s.w->print().devicePxPerTick());
    const Vec2 from = s.at(4.0, 800.0);
    const std::string on = std::to_string(static_cast<int>(bars)) + " bars, ";
    const double loop = cost(on + "a loop", On::Song, from, {wide, 90.0f}, 24.0, true, mod::kNone, 0.0f);
    (void)s.w->readout().clear();
    CHECK(cost(on + "a stroke of 24 px", On::Song, from, {wide, 90.0f}, 24.0, false, mod::kNone, 20.0f) < 1000.0);
    (void)s.w->readout().clear();
    CHECK(cost(on + "a stroke of 90 px, straight", On::Song, from, {wide, 0.0f}, 90.0, false, mod::kNone, 0.0f) < std::max(1000.0, 1.5 * loop));
    (void)s.w->readout().clear();
    CHECK(cost(on + "a stroke of 200 px to and fro", On::Song, from, {wide, 200.0f}, 200.0, false, mod::kNone, 40.0f) < 1500.0);
    s.w->readout().setVisible(false);
    CHECK(cost(on + "24 px added to that", On::Song, s.at(8.0, 120.0), {0.8f * wide, 30.0f}, 24.0, false, mod::kShift, 20.0f) < 2000.0);
    (void)s.w->readout().clear();
  }
  const Vec2 image = s.inImage(-0.6f, 500.0f);
  (void)cost("a loop in the stereo image", On::Stereo, image, {600.0f, 90.0f}, 24.0, true, mod::kNone, 0.0f);
  (void)s.w->readout().clear();
  CHECK(cost("a stroke of 24 px in the stereo image", On::Stereo, image, {600.0f, 90.0f}, 24.0, false, mod::kNone, 20.0f) < 1000.0);
}
