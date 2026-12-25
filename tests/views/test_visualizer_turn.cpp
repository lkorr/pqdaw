// VS.10 (docs/plans/VS.md): the Visualizer's spectrogram seen from anywhere (src/views/src/visualizer/turn_view.h).
//   the mapping    from above the terrain is the spectrogram: corner by corner on paper, pixel by pixel on the GPU; along every way
//                  between the views nothing is mirrored, upside down or rolled
//   the lens       at every angle and in panes of every shape what is upright stands upright, the floor is one floor, nothing jumps (VS.22)
//   a drag         turns a rigid land on a turntable, about the middle of what is seen: six points of the box keep their distances, measured
//                  from the picture alone (VS.28)
//   the hand       right drag, middle drag, the wheel, double-clicks, releases near an end: the pose event by event, by real dispatch
//   the window     the buttons, the choice remembered (painting in it: test_visualizer_land.cpp)
//   time           the front edge: the start marker, the playhead; what comes before and after it
//   the terrain    peaks kept when slices are coarse, wherever the box stands; one upload a slice; nothing rendered flat or at rest
//   the EQ         its bands taken in the front edge by real dispatch: frequency and gain, one undo step, wheel, menu, Esc
//   dynamic bands  the front edge pushed down and the outline without them; nothing drawn of ticks nobody knows about
// "visualizer turn pictures" (slow) leaves visualizer_turn_*.png in the working directory for a person to look at;
// "visualizer turn costs" (perf) prints what a frame costs.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/views/src/panel/eq_plot.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../ui/thread_cpu.h"
#include "pq/document/commands.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/overlay.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_fixture.h"
#include "visualizer_stage.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::centre;
using pq::views::vtest::inSight;
using pq::views::vtest::kBar;
using pq::views::vtest::ledTo;
using pq::views::vtest::Stage;
using pq::views::vtest::Turned;
using pq::views::vtest::apart;

namespace {

constexpr double kC = static_cast<double>(PrintStore::kColumnTicks);

// The way from one view to another, as TurnView::setMode takes it.
std::vector<cam3d::Pose> way(const cam3d::Pose& a, const cam3d::Pose& b) {
  cam3d::Orbit o;
  o.pose = a;
  o.turnTo(b, 1.0f, turn::leadOf(a, b));
  std::vector<cam3d::Pose> out{a};
  while (o.tick(0.01f)) out.push_back(o.pose);
  return out;
}

// Panes as wide and low as they come, and as tall: the flat picture, and what the land fills of it.
constexpr std::pair<Rect, Rect> kPanes[] = {{{0, 0, 1240, 236}, {34, 16, 1246, 214}},   {{0, 0, 880, 235}, {34, 16, 886, 234}},   {{0, 0, 922, 300}, {34, 16, 928, 298}},
                                            {{0, 0, 1200, 480}, {34, 16, 1206, 478}}, {{0, 0, 760, 560}, {34, 16, 766, 558}}, {{0, 0, 420, 760}, {34, 16, 426, 758}}};
// The angles a drag can reach, and some of them again as they are zoomed and moved.
std::vector<cam3d::Pose> poses() {
  std::vector<cam3d::Pose> out;
  for (float yaw = turn::kLimits.yaw0; yaw <= turn::kLimits.yaw1; yaw += 7.5f)
    for (float pitch = turn::kLimits.pitch0; pitch <= turn::kLimits.pitch1; pitch += 7.5f) out.push_back({yaw, pitch});
  out.push_back({33.0f, 32.0f, 0.0f, 2.5f, 0.4f, -0.3f}), out.push_back({-40.0f, 20.0f, 0.0f, 0.6f, -0.2f, 0.1f}), out.push_back({70.0f, 60.0f, 0.0f, 1.4f, 0.0f, 0.5f});
  return out;
}
// What is seen on a button's way from a to b.
turn::Lens onWay(const cam3d::Pose& p, const cam3d::Pose& a, const cam3d::Pose& b, const Rect& flat, const Rect& turned) { return turn::projector(p, flat, turned, turn::kHeight, turn::endsOf(a, b)); }
// Angles between which a drag changes nothing but the angles: not in the last degrees before Flat or Front.
bool between(const cam3d::Pose& p) { return turn::awayOf(p) == 1.0f && turn::frontOf(p) == 0.0f; }

// A place in the box as it stands before the viewer, measured from the screen alone: a short upright there is the shorter the further away it
// is, and by the same measure a way across the screen is a longer one. In lengths of that upright, right, up and towards the viewer.
struct Stands {
  double x = 0.0, y = 0.0, z = 0.0;
};
struct Six {
  std::array<Stands, 6> at;
  double tall = 0.0;  // px of an upright in the box' middle, seen from the side
};
constexpr float kSix[6][3] = {{-1, -0.58f, 1}, {1, -0.58f, 1}, {1, 0.3f, -1}, {-0.4f, 0.58f, -0.7f}, {0.1f, -0.2f, 0.2f}, {-1, 0.58f, -1}};
// `focal`: how large a thing is, times how far away; no drag changes it.
Six six(const turn::Lens& v, double pitch, double focal) {
  constexpr float eps = 0.05f;
  const double cp = std::cos(pitch / 57.29577951), sp = std::sin(pitch / 57.29577951);
  const auto tall = [&](float f, float h, float t) { return static_cast<double>(v(f, h - eps, t).y - v(f, h + eps, t).y) / cp; };
  const Vec2 o = v(0, 0, 0);
  Six s;
  s.tall = tall(0, 0, 0);
  const double away = focal / s.tall;  // from the viewer to the box' middle
  for (size_t i = 0; i < 6; ++i) {
    const float* const q = kSix[i];
    const double unit = tall(q[0], q[1], q[2]);
    const Vec2 p = v(q[0], q[1], q[2]);
    const double floor = away * (1.0 - s.tall / unit);  // (the depth its place on the floor has)
    s.at[i] = {static_cast<double>(p.x - o.x) / unit, static_cast<double>(o.y - p.y) / unit, floor + sp * static_cast<double>(q[1]) / static_cast<double>(2.0f * eps)};
  }
  return s;
}
double focalOf(const turn::Lens& v) { return static_cast<double>(v.s) / static_cast<double>(v.perspK); }

double degreesOf(Vec2 way) { return std::atan2(static_cast<double>(way.x), -static_cast<double>(way.y)) * 57.29577951; }  // from upright

}  // namespace

// ---- the mapping -------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer turn: Flat's corners, Front's corners") {
  const Rect flat{100, 50, 900, 450}, turned{60, 20, 940, 470};
  const turn::Lens f = turn::projector(turn::kFlat, flat, turned);
  CHECK(f.perspK == 0.0f);
  // Time to the right, frequency up, whatever the height.
  for (const float h : {-turn::kHeight, 0.0f, turn::kHeight}) {
    const Vec2 a = f(-1, h, -1), b = f(1, h, -1), c = f(-1, h, 1), d = f(1, h, 1);
    CHECK(a.x == doctest::Approx(100.0f)); CHECK(a.y == doctest::Approx(450.0f));
    CHECK(b.x == doctest::Approx(100.0f)); CHECK(b.y == doctest::Approx(50.0f));
    CHECK(c.x == doctest::Approx(900.0f)); CHECK(c.y == doctest::Approx(450.0f));
    CHECK(d.x == doctest::Approx(900.0f)); CHECK(d.y == doctest::Approx(50.0f));
  }
  // Frequency to the right, level up, whatever the time.
  const turn::Lens e = turn::projector(turn::kFront, flat, turned);
  CHECK(e.perspK == 0.0f);
  for (const float t : {-1.0f, 0.0f, 1.0f}) {
    const Vec2 a = e(-1, -turn::kHeight, t), b = e(1, turn::kHeight, t);
    CHECK(a.x == doctest::Approx(60.0f)); CHECK(a.y == doctest::Approx(470.0f));
    CHECK(b.x == doctest::Approx(940.0f)); CHECK(b.y == doctest::Approx(20.0f));
  }
  CHECK(e.depth(0, 0, 1) > e.depth(0, 0, -1));  // now is at the front
  CHECK(f.depth(0, 1, 0) > f.depth(0, -1, 0));  // from above
}

TEST_CASE("visualizer turn: on no way between two views is anything mirrored, upside down or rolled") {
  const Rect flat{0, 0, 800, 400}, turned{40, 20, 760, 380};
  const cam3d::Pose home = turn::home(turned);
  for (const auto& [a, b] : {std::pair{turn::kFlat, turn::kFront}, std::pair{turn::kFlat, home}, std::pair{home, turn::kFront}, std::pair{turn::kFront, turn::kFlat}, std::pair{home, turn::kFlat}}) {
    float before[3] = {};
    bool first = true;
    for (const cam3d::Pose& p : way(a, b)) {
      const turn::Lens v = onWay(p, a, b, flat, turned);
      const float* R = v.R;
      const float det = R[0] * (R[4] * R[8] - R[5] * R[7]) - R[1] * (R[3] * R[8] - R[5] * R[6]) + R[2] * (R[3] * R[7] - R[4] * R[6]);
      CHECK(det == doctest::Approx(1.0f).epsilon(1e-4));
      CHECK(v.s > 0.0f); CHECK(v.len[0] > 0.0f); CHECK(v.len[1] > 0.0f); CHECK(v.len[2] > 0.0f);
      // (right, up) of the three axes: higher is right or up, louder is up, later is right or down (towards the viewer).
      CHECK(R[0] >= -1e-5f); CHECK(R[3] >= -1e-5f);
      CHECK(std::fabs(R[1]) < 1e-5f); CHECK(R[4] >= -1e-5f);
      CHECK(R[2] >= -1e-5f); CHECK(R[5] <= 1e-5f);
      CHECK(R[7] >= -1e-5f); CHECK(R[8] >= -1e-5f);  // from above, and from in front
      // The angles of the frequency axis and of now go one way only.
      const float now[3] = {std::atan2(R[3], R[0]), R[4], R[8]};
      if (!first)
        for (int k = 0; k < 3; ++k) {
          CAPTURE(k);
          const float sign = (k == 0 ? -1.0f : 1.0f) * (b.yaw < a.yaw ? 1.0f : -1.0f);
          CHECK(sign * (now[k] - before[k]) >= -1e-4f);
        }
      std::copy_n(now, 3, before);
      first = false;
      // It stays in the pane, but for a corner of it that swings past an edge halfway (VS.28: it is not made smaller for that).
      const Rect o = turn::outlineOf(v);
      CHECK(o.x0 >= -80.0f); CHECK(o.x1 <= 880.0f); CHECK(o.y0 >= -40.0f); CHECK(o.y1 <= 440.0f);
    }
  }
  // Wherever a drag may go: the floor is seen from above, the front edge from in front.
  for (float yaw = turn::kLimits.yaw0; yaw <= turn::kLimits.yaw1; yaw += 5.0f)
    for (float pitch = turn::kLimits.pitch0; pitch <= turn::kLimits.pitch1; pitch += 5.0f) {
      const turn::Lens v = turn::projector({yaw, pitch}, flat, turned);
      CHECK(v.R[7] >= -1e-5f); CHECK(v.R[8] >= -1e-5f); CHECK(v.R[4] >= -1e-5f); CHECK(v.R[0] >= -1e-5f);
    }
}

TEST_CASE("visualizer turn: at every angle and in every pane what is upright stands upright, and the floor is one floor seen from there") {
  for (const auto& [flat, turned] : kPanes) {
    CAPTURE(turned.x1 - turned.x0); CAPTURE(turned.y1 - turned.y0);
    double leans = 0.0, off = 0.0, stretched = 0.0;
    for (const cam3d::Pose& p : poses()) {
      const turn::Lens v = turn::projector(p, flat, turned);
      // Upright, wherever it stands: the edges of the box, the wall, a peak in the middle.
      for (const float f : {-1.0f, -0.3f, 0.4f, 1.0f})
        for (const float t : {-1.0f, 0.1f, 1.0f}) {
          const Vec2 foot = v(f, -turn::kHeight, t), top = v(f, turn::kHeight, t), way{top.x - foot.x, top.y - foot.y};
          if (std::hypot(way.x, way.y) > 1.0f) leans = std::max(leans, std::fabs(degreesOf(way)));
          CHECK(way.y <= 1e-3f);  // (louder is up)
        }
      // The three axes from the middle, in the box' own lengths, are those of one rotation seen with one scale: what is seen of them is a
      // right angle from there exactly when the two rows are as long as each other and at a right angle.
      const Vec2 o = v(0, 0, 0);
      const float eps = 1e-2f;
      const Vec2 F = v(eps, 0, 0), H = v(0, eps, 0), T = v(0, 0, eps);
      const auto axis = [&](Vec2 q, int k) { return std::pair{static_cast<double>(q.x - o.x) / static_cast<double>(eps * v.len[k] * v.s), static_cast<double>(o.y - q.y) / static_cast<double>(eps * v.len[k] * v.s)}; };
      const auto [fx, fy] = axis(F, 0);
      const auto [hx, hy] = axis(H, 1);
      const auto [tx, ty] = axis(T, 2);
      off = std::max(off, std::fabs(fx * fy + hx * hy + tx * ty));
      stretched = std::max({stretched, std::fabs(fx * fx + hx * hx + tx * tx - 1.0), std::fabs(fy * fy + hy * hy + ty * ty - 1.0)});
      CHECK(fx * ty - fy * tx <= 1e-3);  // from above: from the axis of the frequencies to that of the time it goes clockwise
    }
    MESSAGE("a pane of " << (turned.x1 - turned.x0) << " x " << (turned.y1 - turned.y0) << ": leans by " << leans << " degrees at most, off a right angle by " << off << ", stretched by " << stretched);
    CHECK(leans < 0.1);
    CHECK(off < 0.02);
    CHECK(stretched < 0.02);
  }
}

TEST_CASE("visualizer turn: where 3D opens all of the land is in the pane, the highest peak there can be included, and fills it") {
  for (const auto& [flat, turned] : kPanes) {
    CAPTURE(turned.x1 - turned.x0); CAPTURE(turned.y1 - turned.y0);
    const turn::Lens v = turn::projector(turn::home(turned), flat, turned);
    const Rect o = turn::outlineOf(v);
    CHECK(o.x0 >= turned.x0 - 0.01f); CHECK(o.x1 <= turned.x1 + 0.01f); CHECK(o.y0 >= turned.y0 - 0.01f); CHECK(o.y1 <= turned.y1 + 0.01f);
    const float across = (o.x1 - o.x0) / (turned.x1 - turned.x0), up = (o.y1 - o.y0) / (turned.y1 - turned.y0);
    CHECK(std::max(across, up) > 0.99f);
    CHECK(across > 0.6f);
    if (turned.x1 - turned.x0 > turned.y1 - turned.y0) CHECK(up > 0.9f);
    CHECK(v(0, 0, 1).y > v(0, 0, -1).y);
  }
  // The taller the pane, the higher the ridges, without a step.
  float before = 0.0f;
  for (float pane = 0.15f; pane < 2.5f; pane *= 1.02f) {
    const turn::Stand s = turn::standIn({0, 0, 1000, 1000 * pane});
    CHECK(s.high >= before);
    if (before > 0.0f) CHECK(s.high < 1.06f * before);
    before = s.high;
  }
}

TEST_CASE("visualizer turn: a drag from anywhere to anywhere turns a rigid land about one point: it is not stretched, not resized, not moved, not rolled") {
  // Zoomed, moved, and from where a drag before it left it.
  constexpr cam3d::Pose kFrom[] = {{0, 0}, {0, 0, 0, 1.8f, 0.3f, -0.4f}, {0, 0, 0, 0.6f, -0.5f, 0.2f}};
  double most = 0.0, moved = 0.0, tilt = 0.0;
  int drags = 0;
  for (const auto& [flat, turned] : kPanes)
    for (const cam3d::Pose& how : kFrom)
      for (const auto& [yaw, pitch] : {std::pair{33.0f, 32.0f}, std::pair{-50.0f, 12.0f}, std::pair{88.0f, 40.0f}, std::pair{-10.0f, 80.0f}}) {
        cam3d::Pose p = how;
        p.yaw = yaw, p.pitch = pitch;
        const turn::Lens from = turn::projector(p, flat, turned);
        const turn::Point about = how.zoom == 1.0f ? turn::Point{} : turn::middleOf(from, turned);
        const turn::Hold hold = turn::holdOf(p, about, flat, turned);
        const double focal = focalOf(from);
        const Six was = six(from, static_cast<double>(pitch), focal);
        const Vec2 there = from(about.F, about.H, about.T);
        for (float y = turn::kLimits.yaw0; y <= turn::kLimits.yaw1; y += 10.0f)
          for (const float x : {0.0f, 14.0f, 30.0f, 47.0f, 70.0f, 84.0f}) {
            cam3d::Pose q = p;
            q.yaw = y, q.pitch = x;
            if (!between(q)) continue;
            turn::turnedAbout(q, hold, flat, turned);
            CAPTURE(turned.x1 - turned.x0); CAPTURE(how.zoom); CAPTURE(yaw); CAPTURE(pitch); CAPTURE(y); CAPTURE(x);
            const turn::Lens v = turn::projector(q, flat, turned);
            CHECK(q.zoom == p.zoom);
            const Vec2 now = v(about.F, about.H, about.T);
            moved = std::max(moved, std::hypot(static_cast<double>(now.x - there.x), static_cast<double>(now.y - there.y)));
            // Level: a line on the floor that runs across the line of sight is a level one on the screen; no roll.
            const Vec2 l = v(-0.5f * v.R[0] / v.len[0], -turn::kHeight, -0.5f * v.R[2] / v.len[2]), r = v(0.5f * v.R[0] / v.len[0], -turn::kHeight, 0.5f * v.R[2] / v.len[2]);
            tilt = std::max(tilt, static_cast<double>(std::fabs(l.y - r.y)));
            CHECK(r.x > l.x);
            const Six is = six(v, static_cast<double>(x), focal);
            for (size_t i = 0; i < 6; ++i)
              for (size_t k = i + 1; k < 6; ++k) {
                const auto gap = [&](const Six& a) { return std::hypot(a.at[i].x - a.at[k].x, a.at[i].y - a.at[k].y, a.at[i].z - a.at[k].z); };
                most = std::max(most, std::fabs(gap(is) / gap(was) - 1.0));
              }
            CHECK(is.tall == doctest::Approx(was.tall).epsilon(0.001));  // (it is as large, and its middle as far away)
            ++drags;
          }
      }
  MESSAGE(drags << " drags: the distances between six points change by " << most << " of themselves, the point it turns about by " << moved << " px, a level line by " << tilt << " px");
  CHECK(drags > 1000);
  CHECK(most < 0.003);
  CHECK(moved < 0.05);
  CHECK(tilt < 0.05);
}

TEST_CASE("visualizer turn: what it turns about is the middle of what is seen of it, and to take hold of it again changes nothing") {
  for (const auto& [flat, turned] : kPanes) {
    CAPTURE(turned.x1 - turned.x0); CAPTURE(turned.y1 - turned.y0);
    const float w = turned.x1 - turned.x0, h = turned.y1 - turned.y0;
    for (const cam3d::Pose& how : {cam3d::Pose{33, 32, 0, 1.0f, 0.25f, 0.1f}, cam3d::Pose{33, 32, 0, 4.0f, 0.6f, -0.8f}, cam3d::Pose{-40, 60, 0, 2.0f, -0.4f, 0.3f}, cam3d::Pose{75, 20, 0, 0.5f, 0.6f, 0.0f}}) {
      const turn::Lens v = turn::projector(how, flat, turned);
      const Rect o = turn::outlineOf(v);
      const Vec2 middle{0.5f * (std::clamp(o.x0, turned.x0, turned.x1) + std::clamp(o.x1, turned.x0, turned.x1)), 0.5f * (std::clamp(o.y0, turned.y0, turned.y1) + std::clamp(o.y1, turned.y0, turned.y1))};
      const turn::Point about = turn::middleOf(v, turned);
      const Vec2 at = v(about.F, about.H, about.T);
      CAPTURE(how.zoom); CAPTURE(how.yaw);
      CHECK(std::fabs(at.x - middle.x) < 0.1f * w); CHECK(std::fabs(at.y - middle.y) < 0.2f * h);
      cam3d::Pose q = how;
      const turn::Hold hold = turn::holdOf(how, about, flat, turned);
      turn::turnedAbout(q, hold, flat, turned);
      CHECK(q.panX == doctest::Approx(how.panX).epsilon(1e-3)); CHECK(q.panY == doctest::Approx(how.panY).epsilon(1e-3));
      // There and back by any way: as it was.
      for (const auto& [y, x] : {std::pair{-60.0f, 0.0f}, std::pair{90.0f, 90.0f}, std::pair{10.0f, 45.0f}, std::pair{how.yaw, how.pitch}}) q.yaw = y, q.pitch = x, turn::turnedAbout(q, hold, flat, turned);
      CHECK(q.panX == doctest::Approx(how.panX).epsilon(1e-3)); CHECK(q.panY == doctest::Approx(how.panY).epsilon(1e-3));
    }
  }
}

TEST_CASE("visualizer turn: on no way and in no drag does the picture jump") {
  for (const auto& [flat, turned] : kPanes) {
    CAPTURE(turned.x1 - turned.x0); CAPTURE(turned.y1 - turned.y0);
    const float across = turned.x1 - turned.x0;
    const auto apartBy = [&](const turn::Lens& v, const turn::Lens& w) {
      float most = 0.0f;
      for (const float f : {-1.0f, 1.0f})
        for (const float h : {-turn::kHeight, turn::kHeight})
          for (const float t : {-1.0f, 1.0f}) {
            const Vec2 p = v(f, h, t), q = w(f, h, t);
            most = std::max(most, std::hypot(p.x - q.x, p.y - q.y));
          }
      return most;
    };
    // The ways of the buttons, 100 steps each: no corner goes further in one of them than a twelfth of the pane.
    const cam3d::Pose home = turn::home(turned);
    float most = 0.0f;
    for (const auto& [a, b] : {std::pair{turn::kFlat, home}, std::pair{home, turn::kFlat}, std::pair{home, turn::kFront}, std::pair{turn::kFront, home}, std::pair{turn::kFlat, turn::kFront}, std::pair{turn::kFront, turn::kFlat}}) {
      const std::vector<cam3d::Pose> w = way(a, b);
      for (size_t i = 0; i + 1 < w.size(); ++i) most = std::max(most, apartBy(onWay(w[i], a, b, flat, turned), onWay(w[i + 1], a, b, flat, turned)));
    }
    // By hand, a pixel at a time, from anywhere: the largest of what turning does and, in the last degrees before the ends, of its lengths.
    float hand = 0.0f;
    for (const cam3d::Pose& p : poses()) {
      if (p.zoom != 1.0f) continue;
      for (const auto& [y, x] : {std::pair{TurnView::kTurn, 0.0f}, std::pair{0.0f, TurnView::kTurn}}) {
        cam3d::Pose q = p;
        q.yaw = std::min(q.yaw + y, 90.0f), q.pitch = std::min(q.pitch + x, 90.0f);
        hand = std::max(hand, apartBy(turn::projector(p, flat, turned), turn::projector(q, flat, turned)));
      }
    }
    MESSAGE("a pane of " << across << " x " << (turned.y1 - turned.y0) << ": a step of a way " << most << " px, a pixel of a drag " << hand << " px");
    CHECK(most < std::max(across, turned.y1 - turned.y0) / 12.0f);
    CHECK(hand < 0.016f * std::max(across, turned.y1 - turned.y0));
  }
}

TEST_CASE("visualizer turn: moved, zoomed about a place, and never lost") {
  for (const auto& [flat, turned] : kPanes) {
    cam3d::Pose p = turn::home(turned);
    const Vec2 at{turned.x0 + 0.3f * (turned.x1 - turned.x0), turned.y0 + 0.6f * (turned.y1 - turned.y0)};
    float F = 0.0f, H = 0.0f;
    REQUIRE(turn::onPlane(turn::projector(p, flat, turned), at, 1.0f, F, H));
    for (const float by : {1.3f, 1.3f, 0.7f, 1.5f, 0.4f}) {
      turn::zoomAt(p, by, at, turn::projector(p, flat, turned), turned);
      const Vec2 now = turn::projector(p, flat, turned)(F, H, 1.0f);
      CHECK(std::hypot(now.x - at.x, now.y - at.y) < 0.05f);
    }
    turn::moveBy(p, {40.0f, -25.0f}, turned);
    const Vec2 now = turn::projector(p, flat, turned)(F, H, 1.0f);
    CHECK(now.x == doctest::Approx(at.x + 40.0f).epsilon(0.001)); CHECK(now.y == doctest::Approx(at.y - 25.0f).epsilon(0.001));
    // However far it is thrown, a third of it, or of the pane, stays.
    for (const float zoom : {turn::kZoom0, 1.0f, turn::kZoom1})
      for (const Vec2 d : {Vec2{9000, 0}, Vec2{-9000, 0}, Vec2{0, 9000}, Vec2{0, -9000}, Vec2{9000, 9000}}) {
        cam3d::Pose q = turn::home(turned);
        q.zoom = zoom;
        turn::moveBy(q, d, turned);
        turn::keepIn(q, turn::outlineOf(turn::projector(q, flat, turned)), turned);
        const turn::Lens v = turn::projector(q, flat, turned);
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (const float f : {-1.0f, 1.0f})
          for (const float h : {-turn::kHeight, turn::kHeight})
            for (const float t : {-1.0f, 1.0f}) {
              const Vec2 c = v(f, h, t);
              x0 = std::min(x0, c.x), x1 = std::max(x1, c.x), y0 = std::min(y0, c.y), y1 = std::max(y1, c.y);
            }
        const float w = turned.x1 - turned.x0, tall = turned.y1 - turned.y0;
        CHECK(std::min(x1, turned.x1) - std::max(x0, turned.x0) >= 0.33f * std::min(w, x1 - x0));
        CHECK(std::min(y1, turned.y1) - std::max(y0, turned.y0) >= 0.33f * std::min(tall, y1 - y0));
      }
  }
}

TEST_CASE("visualizer turn: the pointer's place in the front edge, the frequency axis there and back") {
  const Rect flat{0, 0, 800, 400}, turned{40, 20, 760, 380};
  for (const cam3d::Pose& p : {turn::kFront, turn::home(turned), cam3d::Pose{-40.0f, 20.0f}, cam3d::Pose{12.0f, 5.0f, 0.0f, 1.7f, 0.2f, -0.3f}}) {
    const turn::Lens v = turn::projector(p, flat, turned);
    for (const float f : {-0.9f, 0.1f, 0.7f})
      for (const float h : {-0.3f, 0.0f, 0.4f})
        for (const float t : {1.0f, 0.2f}) {
          float F = 9.0f, H = 9.0f;
          REQUIRE(turn::onPlane(v, v(f, h, t), t, F, H));
          CHECK(F == doctest::Approx(f).epsilon(0.002)); CHECK(H == doctest::Approx(h).epsilon(0.002));
        }
  }
  for (const float bend : {0.0f, 0.4f, 1.0f}) {
    const turn::Across a{40.0, 300.0, bend};
    CHECK(a.at(40.0) == doctest::Approx(-1.0f)); CHECK(a.at(300.0) == doctest::Approx(1.0f));
    for (double r = 45.0; r < 300.0; r += 13.0) {
      CHECK(a.at(r + 1.0) > a.at(r));
      CHECK(a.rowOf(a.at(r)) == doctest::Approx(r).epsilon(0.001));
    }
  }
}

TEST_CASE("visualizer turn: from above the terrain is the spectrogram, pixel by pixel") {
  for (const bool zoomed : {false, true}) {
    CAPTURE(zoomed);
    Turned s;
    s.song();
    s.show(zoomed ? 8.0 : 0.0, zoomed ? 12.0 : 24.0);
    if (zoomed) s.w->print().setRows(100, 320);
    s.d.leave();
    const Image flat = s.picture();
    // The first moment of leaving Flat: the terrain is there, and has not begun to turn.
    s.press("turned");
    s.d.leave();
    s.w->turn().setMode(TurnMode::Turned);  // (from the start again: the click's own frame may have passed)
    REQUIRE(s.turn().on());
    const Image above = s.picture();
    CHECK(s.turn().terrain().renders() > 0);
    CHECK(s.turn().pose() == turn::kFlat);
    const IRect r = s.w->print().plotRect();
    const auto [most, mean] = apart(flat, above, r);
    MESSAGE("terrain from above against the spectrogram: mean " << mean << ", most " << most);
    CHECK(mean < 1.0);
    // Corner by corner, so that a mirrored or shifted picture cannot pass by being dark.
    for (const auto& [x, y] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{0, 1}, std::pair{1, 1}}) {
      const IRect corner{r.x + x * (r.w - r.w / 4), r.y + y * (r.h - r.h / 4), r.w / 4, r.h / 4};
      CHECK(apart(flat, above, corner).second < 1.5);
    }
    // … and back in Flat: the same picture as before.
    s.to("flat");
    CHECK_FALSE(s.turn().on());
    s.d.leave();
    CHECK(apart(flat, s.picture(), r).second < 0.02);
  }
}

// ---- the window ----------------------------------------------------------------------------------------------------------------

// ---- the numbers beside it ---------------------------------------------------------------------------------------------------

namespace {
const TurnView::Number* numberOf(const Turned& s, std::string_view text) {
  for (const TurnView::Number& n : s.turn().numbers())
    if (n.text == text) return &n;
  return nullptr;
}
Vec2 middleOf(const Rect& r) { return {0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}; }
}  // namespace

TEST_CASE("visualizer turn: dragged half out of the pane the land still says its frequencies") {
  Turned s;
  s.two();
  s.show(4, 12);
  for (const char* view : {"front", "turned"}) {
    CAPTURE(std::string(view));
    s.to(view);
    const bool front = view[0] == 'f';
    const Rect pane = s.turn().rect().toRect();
    const auto F = s.turn().across().at(static_cast<double>(dsp::sourceRowOf(1000.0f)));
    REQUIRE(numberOf(s, "1k") != nullptr);
    const float light = numberOf(s, "1k")->light;
    // Pulled down by half a pane, step by step.
    const Vec2 a = s.middle();
    const float step = 0.05f * (pane.y1 - pane.y0);
    Vec2 was = middleOf(numberOf(s, "1k")->box);
    int under = 0;
    s.d.down(a, PointerButton::Middle);
    for (int i = 1; i <= 10; ++i) {
      CAPTURE(i);
      s.d.move({a.x, a.y + step * static_cast<float>(i)});
      s.d.advance(0.02);
      REQUIRE(s.d.render().ok());
      for (const TurnView::Number& n : s.turn().numbers()) {
        CHECK(n.box.x0 >= pane.x0); CHECK(n.box.x1 <= pane.x1); CHECK(n.box.y1 <= pane.y1);
      }
      const TurnView::Number* n = numberOf(s, "1k");
      REQUIRE(n != nullptr);
      const Vec2 now = middleOf(n->box), edge = s.turn().projector()(F, -turn::kHeight, 1.0f), rear = s.turn().projector()(F, -turn::kHeight, -1.0f);
      CHECK(std::hypot(now.x - was.x, now.y - was.y) < step + 24.0f);  // (it goes along, it does not jump)
      was = now;
      if (edge.y < pane.y1) continue;
      ++under;
      if (front) {
        CHECK(std::fabs(now.x - edge.x) < 2.0f);
        CHECK(now.y > pane.y1 - 24.0f);
        CHECK(n->light == doctest::Approx(light));
      } else {  // beside its own line of the floor, as far from it as from the edge
        const float dx = rear.x - edge.x, dy = rear.y - edge.y;
        CHECK(std::fabs((now.x - edge.x) * dy - (now.y - edge.y) * dx) / std::hypot(dx, dy) < 24.0f);
        CHECK(now.y > std::min(edge.y, rear.y));
      }
    }
    CHECK(under >= 3);
    s.d.up({a.x, a.y + 10.0f * step}, PointerButton::Middle);
  }
}

TEST_CASE("visualizer turn: one bar in view has its beats' numbers, eight have the bars' alone") {
  Turned s;
  s.two();
  s.show(8, 9);
  s.ctx.setStartMarker(9 * kBar);  // (now, the front edge)
  s.to("turned");
  for (const std::string n : {"9", "9.2", "9.3", "9.4"}) CHECK_MESSAGE(numberOf(s, n) != nullptr, n);
  CHECK(numberOf(s, "9.5") == nullptr);
  REQUIRE(numberOf(s, "9") != nullptr);
  REQUIRE(numberOf(s, "9.4") != nullptr);
  CHECK(numberOf(s, "9.4")->light < numberOf(s, "9")->light);  // (nearer, and still fainter)
  // As many as the signature has.
  REQUIRE(s.ctx.store().dispatch(doc::SetTimeSignatures{{{0, {3, 4}}}}).ok());
  s.bars(*s.w, 6, 6.75);  // (in bars of four)
  s.ctx.setStartMarker(27 * kBar / 4);
  s.settle();
  CHECK(numberOf(s, "9.3") != nullptr);
  CHECK(numberOf(s, "9.4") == nullptr);
  REQUIRE(s.ctx.store().dispatch(doc::SetTimeSignatures{{{0, {4, 4}}}}).ok());
  s.bars(*s.w, 4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.settle();
  REQUIRE(numberOf(s, "5") != nullptr);
  CHECK(numberOf(s, "5")->light >= 0.55f);  // the farthest one
  for (const TurnView::Number& n : s.turn().numbers()) CHECK_MESSAGE(n.text.find('.') == std::string::npos, n.text);
}

TEST_CASE("visualizer turn: Flat costs nothing: no terrain, no frames, the pane's own gestures") {
  Turned s;
  s.song();
  s.show(0, 24);
  CHECK_FALSE(s.turn().visible());
  CHECK(s.turn().mode() == TurnMode::Flat);
  s.d.click(s.middle());
  s.d.wheel(s.middle(), 1.0f, 0.0f, mod::kCtrl);
  s.settle();
  CHECK(s.turn().terrain().renders() == 0);
  CHECK(s.turn().frames() == 0);
  // There and back: nothing of it stays.
  s.to("turned");
  CHECK(s.turn().terrain().renders() > 0);
  s.to("flat");
  const uint64_t renders = s.turn().terrain().renders(), frames = s.turn().frames();
  s.ctx.play();
  s.transport.setPlayheadTick(10 * kBar);
  s.settle();
  s.ctx.togglePlay();
  s.settle();
  CHECK(s.turn().terrain().renders() == renders);
  CHECK(s.turn().frames() == frames);
  CHECK_FALSE(s.turn().visible());
}

TEST_CASE("visualizer turn: at rest nothing is rendered, at any angle; pointing at it renders nothing") {
  Turned s;
  s.song();
  s.show(4, 16);
  for (const char* view : {"turned", "front"}) {
    CAPTURE(view);
    s.to(view);
    CHECK(s.turn().pose() == (view[0] == 't' ? s.home() : turn::kFront));
    const uint64_t renders = s.turn().terrain().renders(), drawn = s.d.framesDrawn(), frames = s.turn().frames();
    s.d.advance(3.0);
    CHECK(s.d.framesDrawn() == drawn);
    CHECK(s.turn().frames() == frames);
    for (int i = 0; i < 10; ++i) {
      s.d.move({s.middle().x + 6.0f * static_cast<float>(i), s.middle().y});
      s.d.advance(0.05);
    }
    CHECK(s.turn().terrain().renders() == renders);
  }
}

TEST_CASE("visualizer turn: turning uploads nothing") {
  Turned s;
  s.song();
  s.show(4, 16);
  s.to("turned");
  const uint64_t slices = s.turn().terrain().slicesUploaded(), columns = s.w->print().picture().stats().columns;
  s.turnBy(-24.0, 9.0, 12);
  s.settle();
  CHECK(s.turn().mode() == TurnMode::Turned);
  CHECK(s.turn().pose().yaw == doctest::Approx(s.home().yaw - 24.0f).epsilon(0.01));
  CHECK(s.turn().pose().pitch == doctest::Approx(s.home().pitch + 9.0f).epsilon(0.01));
  CHECK(s.turn().terrain().slicesUploaded() == slices);
  CHECK(s.w->print().picture().stats().columns == columns);
}

TEST_CASE("visualizer turn: the buttons, and letting go near Flat and Front") {
  Turned s;
  s.song();
  s.show(4, 16);
  auto lit = [&] {
    std::string out;
    for (const char* n : {"flat", "turned", "front"})
      if (dynamic_cast<Toggle*>(s.w->find(n))->on()) out += n;
    return out;
  };
  CHECK(lit() == "flat");
  s.press("front");
  CHECK(lit() == "front");
  s.settle();
  CHECK(s.turn().pose() == turn::kFront);
  s.press("front");  // (again: it stays)
  s.settle();
  CHECK(lit() == "front");
  // Turned by hand it is the 3D view, and stays where it is let go of, also quite near to an end.
  s.turnTo({30.0f, 27.0f});
  CHECK(lit() == "turned");
  for (const cam3d::Pose& p : {cam3d::Pose{8.0f, 7.0f}, cam3d::Pose{81.0f, 83.0f}}) {
    s.turnTo(p);
    s.settle();
    CHECK(s.turn().pose().yaw == doctest::Approx(p.yaw).epsilon(0.01)); CHECK(s.turn().pose().pitch == doctest::Approx(p.pitch).epsilon(0.01));
    CHECK(lit() == "turned");
  }
  // As near as makes no difference to the eye it goes there, once it is let go of …
  s.turnTo({88.0f, 87.0f});
  s.settle();
  CHECK_FALSE(s.turn().on());
  CHECK(lit() == "flat");
  s.to("turned");
  s.turnTo({3.0f, 3.0f});
  s.settle();
  CHECK(s.turn().pose() == turn::kFront);
  CHECK(lit() == "front");
  // … and not before: with the button down it follows the hand through both ends.
  s.to("turned");
  const Vec2 m = s.middle();
  s.d.down(m, PointerButton::Right);
  const float px = 1.0f / TurnView::kTurn, slop = TurnView::kSlop;
  const cam3d::Pose home = s.home();
  s.d.move({m.x + slop + (90.0f - home.yaw) * px, m.y + slop + (90.0f - home.pitch) * px});  // (some px short of it: slop on the longer way)
  s.d.advance(1.0);
  CHECK(s.turn().on());
  CHECK(s.turn().pose().yaw > 80.0f);
  s.d.move({m.x + slop - (home.yaw - 2.0f) * px, m.y + slop - (home.pitch - 2.0f) * px});
  const cam3d::Pose there = s.turn().pose();
  CHECK_FALSE(there == turn::kFront);
  s.d.advance(1.0);
  CHECK(s.turn().pose() == there);
  s.d.press({key::kEscape, mod::kNone});
  s.d.up(m, PointerButton::Right);
  // 3D pressed again: as it opened.
  s.turnBy(20.0, 20.0);
  CHECK_FALSE(s.turn().pose() == home);
  s.to("turned");
  CHECK(s.turn().pose() == home);
}

namespace {
struct Went {  // a drag event by event: the pose after each
  std::vector<cam3d::Pose> at;
  double largest = 0.0, back = 0.0;  // degrees: the largest step, the most it went against the way it had begun
};
Went dragged(Turned& s, Vec2 from, Vec2 each, int moves, PointerButton b = PointerButton::Right) {
  Went w;
  s.d.move(from);
  s.d.down(from, b);
  for (int i = 1; i <= moves; ++i) {
    s.d.move({from.x + each.x * static_cast<float>(i), from.y + each.y * static_cast<float>(i)});
    if (s.turn().on()) w.at.push_back(s.turn().pose());
  }
  s.d.up({from.x + each.x * static_cast<float>(moves), from.y + each.y * static_cast<float>(moves)}, b);
  for (int k = 0; k < 2; ++k) {
    const auto of = [&](const cam3d::Pose& p) { return static_cast<double>(k == 0 ? p.yaw : p.pitch); };
    if (w.at.size() < 2) continue;
    const double way = of(w.at.back()) - of(w.at.front());
    for (size_t i = 0; i + 1 < w.at.size(); ++i) {
      const double step = of(w.at[i + 1]) - of(w.at[i]);
      w.largest = std::max(w.largest, std::fabs(step)), w.back = std::max(w.back, way >= 0.0 ? -step : step);
    }
  }
  return w;
}
}  // namespace

TEST_CASE("visualizer turn: the right button lifts the flat picture off whichever way it is pulled, whatever is in hand, smoothly") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const size_t steps = s.steps();
  const Ticks marker = s.ctx.startMarker();
  for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush}) {
    s.hold(tool);
    for (int way = 0; way < 8; ++way) {
      CAPTURE(way * 45);
      const Vec2 each{3.0f * std::cos(0.7853982f * static_cast<float>(way)), -3.0f * std::sin(0.7853982f * static_cast<float>(way))};
      const Went w = dragged(s, s.middle(), each, 50);
      REQUIRE(w.at.size() >= 48);
      // It begins with Flat itself, not with a leap; each event as far as the hand went; it never turns round.
      CHECK(std::max(90.0f - w.at.front().yaw, 90.0f - w.at.front().pitch) <= 1.05f * 2.0f * 3.0f * TurnView::kTurn);
      CHECK(w.largest <= 1.05 * 3.0 * static_cast<double>(TurnView::kTurn));
      CHECK(w.back < 1e-4);
      CHECK(w.at.back().pitch < 65.0f);                       // it is off
      if (each.x < -1.0f) CHECK(w.at.back().yaw < 65.0f);     // to the left: time turns away
      if (each.x > -0.1f) CHECK(w.at.back().yaw >= 89.9f);
      CHECK(s.turn().mode() == TurnMode::Turned);
      CHECK(s.w->tools().mode() == tool);
      s.to("flat");
      CHECK_FALSE(s.turn().on());
    }
  }
  CHECK(s.steps() == steps);
  CHECK(s.ctx.startMarker() == marker);
  CHECK_FALSE(s.w->readout().tool(HighlightReadout::On::Song).has());
}

TEST_CASE("visualizer turn: the right button turns it as fast sideways as up and down, wherever it is and however it is zoomed") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  for (const char* view : {"turned", "front"})
    for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine}) {
      CAPTURE(std::string(view));
      s.to(view);
      s.hold(tool);
      const cam3d::Pose was = s.turn().pose();
      const Went across = dragged(s, s.middle(), {2.0f, 0.0f}, 42);  // 80 px beyond what is a click
      s.settle();
      CHECK(s.turn().pose().yaw - was.yaw == doctest::Approx(80.0f * TurnView::kTurn).epsilon(0.001));
      CHECK(s.turn().pose().pitch == was.pitch);
      CHECK(across.largest == doctest::Approx(2.0 * static_cast<double>(TurnView::kTurn)).epsilon(0.001));
      CHECK(across.back < 1e-4);
      const cam3d::Pose then = s.turn().pose();
      (void)dragged(s, s.middle(), {0.0f, 2.0f}, 42);
      CHECK(s.turn().pose().pitch - then.pitch == doctest::Approx(80.0f * TurnView::kTurn).epsilon(0.001));
      CHECK(s.turn().pose().yaw == then.yaw);
    }
  // Zoomed: about the middle of what is seen, wherever it was taken; it stays where it is.
  s.to("turned");
  s.hold(PlotMode::Find);
  const Vec2 at{s.middle().x - 60.0f, s.middle().y + 20.0f};
  for (int i = 0; i < 4; ++i) s.d.wheel(at, 1.0f);
  s.settle(0.1);
  const turn::Point about = turn::middleOf(s.turn().projector(), s.turn().rect().toRect());
  const Vec2 there = s.turn().projector()(about.F, about.H, about.T);
  CHECK(std::hypot(there.x - s.middle().x, there.y - s.middle().y) < 60.0f);
  s.d.down(at, PointerButton::Right);
  for (int i = 1; i <= 30; ++i) {
    s.d.move({at.x + 2.0f * static_cast<float>(i), at.y + 0.5f * static_cast<float>(i)});
    s.d.advance(0.02);
    const Vec2 now = s.turn().projector()(about.F, about.H, about.T);
    CHECK(std::hypot(now.x - there.x, now.y - there.y) < 0.1f);
  }
  s.d.up({at.x + 60.0f, at.y + 15.0f}, PointerButton::Right);
  CHECK(s.turn().pose().zoom > 1.5f);
}

TEST_CASE("visualizer turn: the middle button moves it, in every view and with every tool, and a double-click of it is the way back") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const size_t steps = s.steps();
  for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush})
    for (const char* view : {"flat", "turned", "front"}) {
      if (tool == PlotMode::EqBrush && view[1] == 'r') continue;  // (none in Front)
      CAPTURE(std::string(view));
      s.to(view);
      s.hold(tool);
      s.w->print().setRows(100.0, 300.0);
      s.settle(0.2);
      const Vec2 a = s.middle(), b{a.x + 70.0f, a.y - 30.0f};
      const auto held = [&](Vec2 p) {  // what is under the pointer: of the picture, or of the box' front
        if (view[1] == 'l') return Vec2{static_cast<float>(s.w->print().tickAtX(p.x) / static_cast<double>(kBar)), static_cast<float>(s.w->print().rowAtY(p.y) / 100.0)};
        float F = 9.0f, H = 9.0f;
        REQUIRE(turn::onPlane(s.turn().projector(), p, 1.0f, F, H));
        return Vec2{F, H};
      };
      const cam3d::Pose was = s.turn().pose();
      const Vec2 first = held(a);
      s.d.down(a, PointerButton::Middle);
      for (int i = 1; i <= 7; ++i) {
        const Vec2 p{a.x + 10.0f * static_cast<float>(i), a.y - 30.0f * static_cast<float>(i) / 7.0f};
        s.d.move(p);
        s.d.advance(0.02);
        const Vec2 now = held(p);
        CHECK(std::hypot(now.x - first.x, now.y - first.y) < 0.01f);
      }
      s.d.up(b, PointerButton::Middle);
      CHECK(s.turn().pose().yaw == was.yaw); CHECK(s.turn().pose().pitch == was.pitch);
      // Back: what the view opens with; Flat the whole song and every frequency.
      s.d.wheel(a, 1.0f, 0.0f, view[1] == 'l' ? mod::kCtrl : mod::kNone);
      s.d.down(a, PointerButton::Middle), s.d.up(a, PointerButton::Middle);
      s.d.down(a, PointerButton::Middle, mod::kNone, 2), s.d.up(a, PointerButton::Middle, mod::kNone, 2);
      s.settle();
      if (view[1] == 'l') {
        CHECK(s.w->print().originTick() == 0.0);
        CHECK(s.w->print().row0() == 0.0); CHECK(s.w->print().row1() == static_cast<double>(kRows));
        CHECK_FALSE(s.turn().on());
        s.bars(*s.w, 4, 12);
      } else {
        CHECK(s.turn().pose() == (view[0] == 't' ? s.home() : turn::kFront));
        CHECK(s.turn().mode() == (view[0] == 't' ? TurnMode::Turned : TurnMode::Front));
      }
      CHECK(s.w->tools().mode() == tool);
    }
  CHECK(s.steps() == steps);
  // Shift and the right button do the same (a touchpad has no middle one), in Flat too.
  s.hold(PlotMode::EqBrush);
  s.to("turned");
  const Vec2 a = s.middle();
  const cam3d::Pose was = s.turn().pose();
  s.d.drag(a, {a.x + 60.0f, a.y + 20.0f}, 6, mod::kShift, PointerButton::Right);
  CHECK(s.turn().pose().yaw == was.yaw); CHECK(s.turn().pose().pitch == was.pitch);
  CHECK(s.turn().pose().panX > was.panX + 0.05f);
  s.to("flat");
  const double tick = s.w->print().tickAtX(a.x);
  s.d.drag(a, {a.x - 60.0f, a.y}, 6, mod::kShift, PointerButton::Right);
  CHECK_FALSE(s.turn().on());
  CHECK(s.w->print().tickAtX(a.x - 60.0f) == doctest::Approx(tick).epsilon(0.001));
  CHECK(s.steps() == steps);
}

TEST_CASE("visualizer turn: the wheel zooms towards the pointer, and scrolls in frequency with Alt; time, frequency and the song as in Flat") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -12.0);
  const size_t steps = s.steps();
  for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush})
    for (const char* view : {"turned", "front"}) {
      if (tool == PlotMode::EqBrush && view[0] == 'f') continue;
      CAPTURE(std::string(view));
      s.to(view);
      s.hold(tool);
      s.w->lines().select({});
      const PaintSettings before = s.w->tools().settings();
      const double row0 = s.w->print().row0(), row1 = s.w->print().row1(), px = s.w->print().devicePxPerTick();
      // Anywhere, over a band of the EQ too: it is not selected, so it is not meant.
      for (const Vec2 at : {Vec2{s.middle().x + 90.0f, s.middle().y + 25.0f}, *s.turn().nodeOf(id)}) {
        s.to(view);
        s.d.move(at);
        float F = 0.0f, H = 0.0f;
        REQUIRE(turn::onPlane(s.turn().projector(), at, 1.0f, F, H));
        for (const float notch : {1.0f, 1.0f, 1.0f, -1.0f, -4.0f}) {
          const float zoom = s.turn().pose().zoom;
          s.d.wheel(at, notch);
          s.d.advance(0.02);
          CHECK((s.turn().pose().zoom > zoom) == (notch > 0.0f));
          const Vec2 now = s.turn().projector()(F, H, 1.0f);
          CHECK(std::hypot(now.x - at.x, now.y - at.y) < 0.1f);
        }
      }
      CHECK(s.turn().mode() == (view[0] == 't' ? TurnMode::Turned : TurnMode::Front));
      CHECK(s.w->print().row0() == row0); CHECK(s.w->print().row1() == row1); CHECK(s.w->print().devicePxPerTick() == px);
      CHECK(s.w->tools().settings().size == before.size); CHECK(s.w->tools().settings().width == before.width);
      CHECK(s.steps() == steps);
      s.to(view);
    }
  // … selected it is: its Q.
  s.hold(PlotMode::Find);
  s.to("turned");
  s.d.click(*s.turn().nodeOf(id));
  REQUIRE(s.w->lines().selected() == id);
  s.d.wheel(*s.turn().nodeOf(id), 1.0f);
  CHECK(s.steps() == steps + 1);
  CHECK(s.turn().pose() == s.home());
  s.w->lines().select({});
  // With keys it does what it does in Flat.
  const double px = s.w->print().devicePxPerTick();
  s.d.wheel(s.middle(), 1.0f, 0.0f, mod::kCtrl);
  CHECK(s.w->print().devicePxPerTick() > 1.1 * px);
  s.d.wheel(s.middle(), 2.0f, 0.0f, mod::kCtrl | mod::kAlt);
  CHECK(s.w->print().row1() - s.w->print().row0() < 0.95 * kRows);
  const double low = s.w->print().row0();
  s.d.wheel(s.middle(), 1.0f, 0.0f, mod::kAlt);
  CHECK(s.w->print().row0() > low);
  const Ticks marker = s.ctx.startMarker();
  const double from = s.turn().window().t0;
  s.d.wheel(s.middle(), -2.0f, 0.0f, mod::kShift);
  s.settle();
  CHECK(s.turn().window().t0 > from);  // (VS.48: it goes through the song, as flat; it was the start marker that went)
  CHECK(s.turn().window().t0 == s.w->print().originTick());
  CHECK(s.ctx.startMarker() == marker);
  CHECK(s.turn().pose() == s.home());
}

TEST_CASE("visualizer turn: the left button draws a highlight on the land, what it holds is what is seen there") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.to("turned");
  const cam3d::Pose was = s.turn().pose();
  const auto& tool = s.w->readout().tool(HighlightReadout::On::Song);
  const auto bar = static_cast<double>(kBar);
  // Two places on the land with nothing before them; Shift: a box from one to the other.
  std::vector<std::pair<double, double>> open;
  for (double b = 11.0; b > 6.0; b -= 0.25)
    for (const double hz : {150.0, 300.0, 700.0, 1500.0, 3000.0}) {
      if (inSight(s, b * bar, hz)) open.push_back({b * bar, hz});
    }
  REQUIRE(open.size() >= 2);
  const auto a = open.front(), b = *std::max_element(open.begin(), open.end(), [&](const auto& x, const auto& y) {
    const auto far = [&](const auto& q) { return std::fabs(q.first - a.first) / bar + 2.0 * std::fabs(std::log2(q.second / a.second)); };
    return far(x) < far(y);
  });
  for (const bool box : {true, false}) {
    CAPTURE(box);
    const Mods m = box ? mod::kShift : mod::kNone;
    const Vec2 from = s.turn().onLand(a.first, a.second), to = ledTo(s, from, b.first, b.second);
    const Ticks marker = s.ctx.startMarker();
    s.d.move(from, m);
    s.d.down(from, PointerButton::Left, m);
    s.d.move({0.5f * (from.x + to.x), 0.5f * (from.y + to.y) - (box ? 0.0f : 40.0f)}, m);
    s.d.move(to, m);
    CHECK(s.turn().pose() == was);
    if (!box) s.d.move({0.5f * (from.x + to.x), 0.5f * (from.y + to.y) + 40.0f}, m), s.d.move(from, m);
    s.settle(0.05);
    // It is drawn while it is drawn.
    const Image drawing = s.picture();
    s.d.press({key::kEscape, mod::kNone});
    s.settle(0.05);
    const IRect over{static_cast<int32_t>(std::min(from.x, to.x)) - 4, static_cast<int32_t>(std::min(from.y, to.y)) - 44, static_cast<int32_t>(std::fabs(to.x - from.x)) + 8, static_cast<int32_t>(std::fabs(to.y - from.y)) + 88};
    CHECK(apart(drawing, s.picture(), over).first > 60);
    s.d.up(from, PointerButton::Left, m);
    CHECK_FALSE(tool.has());
    CHECK(s.ctx.startMarker() == marker);
    // And now to its end.
    s.d.down(from, PointerButton::Left, m);
    if (!box) s.d.move({0.5f * (from.x + to.x), 0.5f * (from.y + to.y) - 40.0f}, m);
    s.d.move(to, m);
    if (!box) s.d.move({0.5f * (from.x + to.x), 0.5f * (from.y + to.y) + 40.0f}, m);
    s.d.up(box ? to : from, PointerButton::Left, m);
    s.settle(0.1);
    REQUIRE(tool.has());
    const HighlightShape::Bounds h = tool.shape().bounds();
    CHECK(h.x0 <= std::min(a.first, b.first) + 0.1 * bar); CHECK(h.x1 >= a.first - 0.1 * bar);
    if (box) {
      CHECK(h.x0 == doctest::Approx(std::min(a.first, b.first)).epsilon(0.05)); CHECK(h.x1 == doctest::Approx(std::max(a.first, b.first)).epsilon(0.05));
      const auto rowOf = [](double hz) { return static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))); };
      CHECK(std::fabs(h.row0 - rowOf(std::min(a.second, b.second))) < 8.0); CHECK(std::fabs(h.row1 - rowOf(std::max(a.second, b.second))) < 8.0);
    }
    CHECK(s.turn().pose() == was);
    CHECK(s.w->readout().clear());
    s.ctx.setStartMarker(12 * kBar);
    s.settle();
  }
  // A click: the start marker is put there, as in the flat picture, and nothing slides away under the pointer.
  s.ctx.setStartMarker(12 * kBar);
  const double lies = s.turn().window().t0;
  s.d.click(s.turn().onLand(a.first, a.second));
  CHECK(static_cast<double>(s.ctx.startMarker()) == doctest::Approx(a.first).epsilon(0.005));
  CHECK(s.turn().window().t0 == lies);
  // From the front there is no time to draw in: there the left button turns it.
  s.to("front");
  s.d.drag(s.middle(), {s.middle().x + 60.0f, s.middle().y + 40.0f});
  CHECK(s.turn().mode() == TurnMode::Turned);
  CHECK(s.turn().pose().yaw > 10.0f);
  CHECK_FALSE(tool.has());
}

TEST_CASE("visualizer turn: where 3D opens goes with the window, until it is turned") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.to("turned");
  const cam3d::Pose was = s.turn().pose();
  s.w->setGeometry({0.0f, 0.0f, 900.0f, 330.0f});
  s.settle(0.2);
  CHECK(s.turn().pose() == s.home());
  CHECK(s.turn().pose().pitch < was.pitch - 1.0f);  // (lower down)
  s.turnBy(10.0, 5.0);
  const cam3d::Pose mine = s.turn().pose();
  s.w->setGeometry({0.0f, 0.0f, 900.0f, 540.0f});
  s.settle(0.2);
  CHECK(s.turn().pose() == mine);
}

TEST_CASE("visualizer turn: Esc while the right button has just taken the flat picture: it is flat again, to the pixel") {
  Turned s;
  s.song();
  s.show(4, 16);
  s.d.leave();
  s.settle(0.2);
  const Image before = s.picture();
  for (const float way : {8.0f, 60.0f}) {  // (near enough to Flat to go there by itself, and further)
    CAPTURE(way);
    const Vec2 a = s.middle();
    s.d.down(a, PointerButton::Right);
    s.d.move({a.x - 0.5f * way, a.y - 0.5f * way});
    s.d.move({a.x - way, a.y - way});
    REQUIRE(s.turn().on());
    s.d.press({key::kEscape, mod::kNone});
    s.d.move({a.x - way - 20.0f, a.y - way});  // (the rest of the press is nobody's)
    s.d.up({a.x - way - 20.0f, a.y - way}, PointerButton::Right);
    s.settle();
    CHECK_FALSE(s.turn().on());
    CHECK(s.turn().mode() == TurnMode::Flat);
    s.d.leave();
    s.settle(0.2);
    CHECK(apart(before, s.picture(), s.w->print().plotRect()).first == 0);
  }
}

TEST_CASE("visualizer turn: while it is moved by hand nothing is pointed at, and the pointer says so") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  for (const char* view : {"flat", "turned"})
    for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush})
      for (const bool shift : {false, true}) {
        CAPTURE(std::string(view)); CAPTURE(static_cast<int>(tool)); CAPTURE(shift);
        s.to(view);
        s.hold(tool);
        const auto told = [&] { return view[0] == 'f' ? s.w->print().pointerLines().size() : s.turn().pointerLines().size(); };
        const Vec2 a = s.middle(), b{a.x + 70.0f, a.y + 20.0f};
        const PointerButton by = shift ? PointerButton::Right : PointerButton::Middle;
        const Mods m = shift ? mod::kShift : mod::kNone;
        s.d.move(a), s.d.advance(0.05);
        CHECK(told() > 0);
        s.d.down(a, by, m);
        for (int i = 1; i <= 7; ++i) s.d.move({a.x + 10.0f * static_cast<float>(i), a.y + 20.0f * static_cast<float>(i) / 7.0f}, m), s.d.advance(0.02);
        CHECK(told() == 0);  // (it would stay behind at the press, or run along with the picture)
        CHECK(s.d.tree().cursor() == Cursor::Move);
        s.d.up(b, by, m);
        s.d.move({b.x + 1.0f, b.y}), s.d.advance(0.05);
        CHECK(told() > 0);
      }
  // Turned out of Flat the same, with a tool in hand.
  s.to("flat");
  s.hold(PlotMode::EqLine);
  const Vec2 a = s.middle();
  s.d.down(a, PointerButton::Right), s.d.move({a.x - 30.0f, a.y - 30.0f});
  REQUIRE(s.turn().on());
  CHECK(s.d.tree().cursor() == Cursor::Move);
  s.d.up({a.x - 30.0f, a.y - 30.0f}, PointerButton::Right);
}

TEST_CASE("visualizer turn: Esc in a drag that moves it ends that drag alone") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  for (const char* view : {"flat", "turned"}) {
    CAPTURE(std::string(view));
    s.to(view);
    s.hold(PlotMode::EqLine);
    const Vec2 a = s.middle();
    s.d.down(a, PointerButton::Right, mod::kShift), s.d.move({a.x + 40.0f, a.y}, mod::kShift);
    s.d.press({key::kEscape, mod::kNone});
    REQUIRE(visualizerOpen(*s.from));
    CHECK(s.w->tools().mode() == PlotMode::EqLine);
    const double origin = s.w->print().originTick();
    const cam3d::Pose at = s.turn().pose();
    s.d.move({a.x - 90.0f, a.y}, mod::kShift), s.d.up({a.x - 90.0f, a.y}, PointerButton::Right, mod::kShift);
    CHECK(s.w->print().originTick() == origin);
    CHECK(s.turn().pose() == at);
  }
}

TEST_CASE("visualizer turn: what the wheel brings under the pointer is not what the wheel means") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -12.0);
  s.w->print().setRows(40.0, 240.0);
  s.settle();
  // Scrolled in frequency: the selected band comes by.
  for (const char* view : {"turned", "front"}) {
    CAPTURE(std::string(view));
    s.w->print().setRows(40.0, 240.0);
    s.to(view);
    s.d.click(*s.turn().nodeOf(id));
    s.settle(0.1);
    REQUIRE(s.w->lines().selected() == id);
    const size_t steps = s.steps();
    const double row = s.w->print().row0();
    s.w->print().scrollRowsByPx(3.0 * 48.0);
    s.settle(0.1);
    const Vec2 there = *s.turn().nodeOf(id);  // where it will be after three notches
    const double moved = s.w->print().row0() - row;
    s.w->print().setRows(row, row + 200.0);
    s.settle(0.1);
    s.d.move(there);
    for (int i = 0; i < 6; ++i) s.d.wheel(there, 1.0f, 0.0f, mod::kAlt), s.settle(0.02);
    CHECK(s.steps() == steps);
    CHECK(s.w->print().row0() == doctest::Approx(row + 2.0 * moved));
  }
  // Flat, a line of EQ Line.
  s.to("flat");
  s.hold(PlotMode::EqLine);
  s.w->print().setRows(40.0, 240.0);
  s.settle(0.1);
  const size_t steps = s.steps();
  const auto y = [&] { return s.flatAt(6.0 * static_cast<double>(kBar), 1000.0).y; };
  const Vec2 at{s.middle().x, y() + 3.0f * 48.0f * s.d.tree().scale()};
  s.d.move(at);
  for (int i = 0; i < 3; ++i) s.d.wheel(at, 1.0f);
  REQUIRE(std::fabs(y() - at.y) < 2.0f);
  const double row = s.w->print().row0();
  s.d.wheel(at, 1.0f);
  CHECK(s.steps() == steps);
  CHECK(s.w->print().row0() > row + 1.0);
  // Gone to it with the pointer it is the line's width.
  const Vec2 line{at.x + 30.0f, y()};
  s.d.move(line);
  s.d.wheel(line, 1.0f);
  CHECK(s.steps() == steps + 1);
}

TEST_CASE("visualizer turn: the wheel does nothing under a button that is pressed to turn it") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -12.0);
  s.to("turned");
  const Vec2 at = *s.turn().nodeOf(id), aside{at.x + 80.0f, at.y - 60.0f};
  s.d.click(at);
  REQUIRE(s.w->lines().selected() == id);
  const size_t steps = s.steps();
  const cam3d::Pose was = s.turn().pose();
  s.d.down(aside, PointerButton::Right);
  s.d.wheel(aside, 1.0f);
  CHECK(s.turn().pose() == was);
  s.d.wheel(at, 1.0f);  // over the selected band
  s.d.move({aside.x + 30.0f, aside.y});
  if (const auto now = s.turn().nodeOf(id)) s.d.wheel(*now, 1.0f);
  s.d.up({aside.x + 30.0f, aside.y}, PointerButton::Right);
  CHECK(s.steps() == steps);
}

TEST_CASE("visualizer turn: close by it turns about the middle of what is seen, taken over the land or beside it") {
  Turned s;
  s.two();
  s.show(4, 12);
  const IRect r = s.w->print().rect();
  const auto in = [&](float x, float y) { return Vec2{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + y * static_cast<float>(r.h)}; };
  for (const char* view : {"turned", "front"}) {
    CAPTURE(std::string(view));
    for (const Vec2 at : {in(0.3f, 0.08f), in(0.7f, 0.2f), in(0.3f, 0.5f), in(0.7f, 0.8f)}) {
      s.to(view);
      for (int i = 0; i < 12; ++i) s.d.wheel(in(0.7f, 0.5f), 1.0f);
      s.settle(0.1);
      REQUIRE(s.turn().pose().zoom > 4.0f);
      CAPTURE(at.x); CAPTURE(at.y);
      const turn::Point about = turn::middleOf(s.turn().projector(), s.turn().rect().toRect());
      const Vec2 there = s.turn().projector()(about.F, about.H, about.T);
      // Ten degrees to the side: what is seen in the middle runs nowhere, out of Front neither, where the land takes on its own lengths.
      s.d.down(at, PointerButton::Right);
      float far = 0.0f;
      for (int i = 1; i <= 12; ++i) {
        s.d.move({at.x + 3.0f * static_cast<float>(i), at.y}), s.d.advance(0.02);
        const Vec2 now = s.turn().projector()(about.F, about.H, about.T);
        far = std::max(far, std::hypot(now.x - there.x, now.y - there.y));
      }
      s.d.up({at.x + 36.0f, at.y}, PointerButton::Right);
      CHECK(far < 0.1f);
    }
  }
}

TEST_CASE("visualizer turn: whatever is done with the mouse, each drag of the right button turns a rigid land about one point (the ticket of 2026-12-23 18:20)") {
  Turned s(922, 420);
  s.song();
  s.show(8, 24);
  s.to("turned");
  const IRect r = s.turn().rect();
  const auto at = [&](float x, float y) { return Vec2{static_cast<float>(r.x) + (x - 201.0f) / 920.0f * static_cast<float>(r.w), static_cast<float>(r.y) + (y - 535.0f) / 323.0f * static_cast<float>(r.h)}; };
  const auto drag = [&](PointerButton b, Vec2 from, Vec2 to, const auto& each) {
    s.d.move(from);
    s.d.down(from, b);
    for (int k = 1; k <= 20; ++k) {
      const float by = static_cast<float>(k) / 20.0f;
      s.d.move({from.x + (to.x - from.x) * by, from.y + (to.y - from.y) * by}), s.d.advance(1.0 / 60.0);
      each();
    }
    s.d.up(to, b);
    s.d.advance(0.05);
  };
  const turn::Lens home = s.turn().projector();
  const double focal = focalOf(home);
  const Six was = six(home, static_cast<double>(s.turn().pose().pitch), focal);
  double most = 0.0, moved = 0.0;
  int seen = 0;
  const auto turnBy = [&](float x0, float y0, float x1, float y1) {
    // The point that stays: found from the pictures, of all places of the box the one that goes least.
    std::vector<turn::Lens> all;
    if (between(s.turn().pose())) all.push_back(s.turn().projector());
    drag(PointerButton::Right, at(x0, y0), at(x1, y1), [&] {
      if (!between(s.turn().pose())) return;
      const Six is = six(s.turn().projector(), static_cast<double>(s.turn().pose().pitch), focal * static_cast<double>(s.turn().pose().zoom));
      for (size_t i = 0; i < 6; ++i)
        for (size_t k = i + 1; k < 6; ++k) {
          const auto gap = [&](const Six& a) { return std::hypot(a.at[i].x - a.at[k].x, a.at[i].y - a.at[k].y, a.at[i].z - a.at[k].z); };
          most = std::max(most, std::fabs(gap(is) / gap(was) - 1.0));
        }
      all.push_back(s.turn().projector()), ++seen;
    });
    double least = 1e9;
    for (float f = -1.0f; f <= 1.0f; f += 0.05f)
      for (float t = -1.0f; t <= 1.0f; t += 0.05f)
        for (float h = -turn::kHeight; h <= turn::kHeight + 0.01f; h += 0.058f) {
          double far = 0.0;
          const Vec2 a = all.front()(f, h, t);
          for (const turn::Lens& v : all) {
            const Vec2 b = v(f, h, t);
            far = std::max(far, std::hypot(static_cast<double>(b.x - a.x), static_cast<double>(b.y - a.y)));
          }
          least = std::min(least, far);
        }
    moved = std::max(moved, least);
  };
  const auto pan = [&](float x0, float y0, float x1, float y1) { drag(PointerButton::Middle, at(x0, y0), at(x1, y1), [] {}); };
  turnBy(766, 698, 920, 692), pan(906, 677, 923, 675), turnBy(882, 695, 886, 671), turnBy(881, 671, 889, 662), turnBy(817, 653, 545, 614), pan(741, 650, 511, 586);
  turnBy(626, 670, 1055, 640), pan(590, 641, 828, 703), turnBy(801, 683, 800, 748), pan(640, 623, 681, 570), turnBy(875, 678, 876, 625), pan(836, 624, 893, 834);
  turnBy(848, 707, 834, 937), pan(934, 661, 832, 869), turnBy(826, 787, 954, 634), pan(926, 660, 784, 492), turnBy(775, 631, 826, 722), turnBy(897, 648, 892, 638);
  pan(901, 639, 802, 692), turnBy(801, 697, 826, 608);
  MESSAGE(seen << " moves: distances change by " << most << " of themselves; the place that stays, found on a grid, goes " << moved << " px at most");
  CHECK(seen > 100);
  CHECK(most < 0.003);
  CHECK(moved < 9.0);  // (the grid is that coarse: 0.05 of the box is some 13 px)
}

TEST_CASE("visualizer turn: moved aside it is not lost when the window gets another shape") {
  Turned s(1100, 900);
  s.two();
  s.show(4, 12);
  s.w->setGeometry({0.0f, 0.0f, 640.0f, 880.0f});
  s.settle(0.2);
  s.to("turned");
  const Vec2 a = s.middle();
  s.d.down(a, PointerButton::Middle), s.d.move({a.x + 900.0f, a.y - 900.0f}), s.d.up({a.x + 900.0f, a.y - 900.0f}, PointerButton::Middle);
  for (const FloatingWindow::Geometry& to : {FloatingWindow::Geometry{0.0f, 0.0f, 1090.0f, 330.0f}, FloatingWindow::Geometry{0.0f, 0.0f, 640.0f, 880.0f}}) {
    s.w->setGeometry(to);
    s.settle(0.2);
    const Rect all = s.turn().rect().toRect(), in{all.x0 + 34.0f, all.y0 + 16.0f, all.x1 - 34.0f, all.y1 - 26.0f};
    Rect o{1e9f, 1e9f, -1e9f, -1e9f};
    for (const float f : {-1.0f, 1.0f})
      for (const float h : {-turn::kHeight, turn::kHeight})
        for (const float t : {-1.0f, 1.0f}) {
          const Vec2 c = s.turn().projector()(f, h, t);
          o = {std::min(o.x0, c.x), std::min(o.y0, c.y), std::max(o.x1, c.x), std::max(o.y1, c.y)};
        }
    CHECK(std::min(o.x1, in.x1) - std::max(o.x0, in.x0) >= 0.33f * std::min(o.x1 - o.x0, in.x1 - in.x0));
    CHECK(std::min(o.y1, in.y1) - std::max(o.y0, in.y0) >= 0.33f * std::min(o.y1 - o.y0, in.y1 - in.y0));
  }
  // Another shape while it is on its way to where 3D opens: that is where it arrives.
  s.press("turned");
  s.d.advance(0.1), s.d.advance(0.05);
  s.w->setGeometry({0.0f, 0.0f, 1090.0f, 330.0f});
  s.settle();
  CHECK(s.turn().pose() == s.home());
}

TEST_CASE("visualizer turn: a touchpad's parts of a notch sideways take the song as far as a whole one") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.to("turned");
  const Ticks marker = s.ctx.startMarker();
  const auto from = [&] { return s.turn().window().t0; };
  const double was = from();
  double last = was;
  for (int i = 0; i < 10; ++i) {
    s.d.wheel(s.middle(), 0.0f, 0.1f), s.d.advance(0.02);
    CHECK(from() > last);
    last = from();
  }
  s.d.wheel(s.middle(), 0.0f, 1.0f), s.d.advance(0.02);
  CHECK(from() - last == doctest::Approx(last - was).epsilon(0.001));
  CHECK(s.ctx.startMarker() == marker);
}

TEST_CASE("visualizer window: at every width all is there and apart, and no button moves when one is pressed") {
  Turned s(1400, 640);
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  using Names = std::vector<const char*>;
  for (const float wide : {static_cast<float>(VisualizerWindow::kMinW), 480.0f, 520.0f, 560.0f, 599.0f, 600.0f, 640.0f, 700.0f, 780.0f, 860.0f, 900.0f, 1000.0f, 1100.0f, 1180.0f, 1400.0f}) {
    CAPTURE(wide);
    s.w->setGeometry({0.0f, 0.0f, wide, 420.0f});
    s.w->setSound(VisualizerWindow::Sound::Summed, true);  // (then all of them are there)
    s.d.tree().layoutNow();
    ToolStrip& strip = s.w->tools();
    const auto widget = [&](const char* name) -> const Widget& {
      const Widget* c = s.w->find(name) != nullptr ? s.w->find(name) : strip.find(name);
      REQUIRE(c != nullptr);
      return *c;
    };
    const bool tight = wide < VisualizerWindow::kViewBelow;  // (the sounds and the marks are in one button's menu)
    CHECK(widget("view").rect().empty() == !tight);
    CHECK(widget("cancelled").rect().empty() == tight);
    const Names buttons = tight ? Names{"view", "show-stereo", "show-spectrogram", "flat", "turned", "front"}
                                : Names{"cancelled", "summed", "after", "show-stereo", "show-spectrogram", "marks", "flat", "turned", "front"};
    const auto rects = [&](std::span<const char* const> names) {
      std::vector<IRect> out;
      for (const char* n : names) out.push_back(widget(n).rect());
      return out;
    };
    Names kStay{"find", "eq-line", "eq-brush", "eq"};
    kStay.insert(kStay.end(), buttons.begin(), buttons.end());
    const std::vector<IRect> stay = rects(kStay);
    const auto apartAndWhole = [&] {
      std::vector<IRect> all = vtest::placesOf(strip);
      for (const char* n : buttons) all.push_back(widget(n).rect());
      all.push_back(s.w->legend().rect()), all.push_back(s.w->print().rect());
      for (size_t i = 0; i < all.size(); ++i) {
        CHECK(all[i].w >= 14);
        CHECK(all[i].x >= s.w->rect().x);
        CHECK(all[i].right() <= s.w->rect().right());
        for (size_t k = i + 1; k < all.size(); ++k) CHECK(intersect(all[i], all[k]).empty());
        if (i + 2 < all.size()) CHECK(all[i].bottom() <= s.w->print().rect().y);
      }
      CHECK(s.w->legend().rect().y >= s.w->print().rect().bottom());  // (VS.34: the names are under the picture)
    };
    // By their names, the strength with its slider, from 640 px up; without anywhere below.
    const auto spelled = [&](bool dynamic) {
      const bool named = wide >= 640.0f;
      CHECK(strip.find(strip.mode() == PlotMode::EqBrush ? "strength-pass" : "strength")->rect().empty() == !named);  // (VS.16: a pass's)
      CHECK(strip.find("strength-box")->rect().empty() == named);
      if (dynamic) CHECK(strip.find("threshold")->rect().w >= 40);
    };
    apartAndWhole();
    for (const char* tool : {"eq-line", "eq-brush"}) {
      CAPTURE(std::string(tool));
      s.d.click(centre(widget(tool).rect()));
      s.d.tree().layoutNow();
      REQUIRE(strip.mode() != PlotMode::Find);
      CHECK(rects(kStay) == stay);
      apartAndWhole(), spelled(false);
      constexpr const char* kSwitch[] = {"static", "dynamic"};
      const std::vector<IRect> was = rects(kSwitch);
      s.d.click(centre(was[1]));
      s.d.tree().layoutNow();
      CHECK(strip.settings().dynamic);
      CHECK(rects(kStay) == stay);
      CHECK(rects(kSwitch) == was);
      apartAndWhole(), spelled(true);
      s.d.click(centre(was[0]));
      s.d.click(centre(widget("find").rect()));
      s.d.tree().layoutNow();
      CHECK(rects(kStay) == stay);
    }
    // What is off keeps its place too.
    for (const char* n : {"marks", "turned", "flat", "after", "after"}) {
      s.d.click(centre(widget(n).rect()));
      s.d.tree().layoutNow();
      CHECK(rects(kStay) == stay);
    }
    s.d.click(centre(widget("marks").rect()));
  }
}

TEST_CASE("visualizer turn: the view is remembered with the window") {
  Turned s;
  s.song();
  s.show(4, 16);
  s.to("front");
  CHECK(s.ctx.viewPrefs().visualizerTurn == VisualizerTurn::Front);
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  VisualizerWindow& w = s.open();
  // It opens as it was, without turning there.
  CHECK(w.turn().mode() == TurnMode::Front);
  CHECK(w.turn().pose() == turn::kFront);
  s.w = &w;
  s.to("flat");
  CHECK(s.ctx.viewPrefs().visualizerTurn == VisualizerTurn::Flat);
}

// ---- time ----------------------------------------------------------------------------------------------------------------------

// VS.48: the box is the stretch of the song that the flat picture shows, and now's edge stands where now is in it.
TEST_CASE("visualizer turn: the front edge stands where now is: the start marker, the playhead; the land lies still") {
  Turned s;
  s.song();  // the marker is at bar 8
  s.show(6, 10);
  s.to("turned");
  const auto bar = [](double b) { return b * static_cast<double>(kBar); };
  const auto box = [&] { return std::pair{s.turn().window().t0, s.turn().window().t1}; };
  const auto lies = box();
  CHECK(lies.first == s.w->print().originTick());
  CHECK(lies.first == doctest::Approx(bar(6.0)).epsilon(0.001));
  CHECK(lies.second == doctest::Approx(bar(10.0)).epsilon(0.001));
  const auto edge = [&] { return s.turn().rows()[s.turn().frontRow()].T; };
  const auto depth = [&](double tick) { return static_cast<float>(2.0 * (tick - lies.first) / (lies.second - lies.first) - 1.0); };
  CHECK(s.turn().here());
  CHECK(edge() == doctest::Approx(depth(bar(8.0))));
  CHECK(s.turn().eqDepth() == edge());
  // The marker somewhere else in it: only the edge goes there. All of the land is there, before it and after it.
  s.ctx.setStartMarker(9 * kBar);
  s.settle();
  CHECK(box() == lies);
  CHECK(edge() == doctest::Approx(depth(bar(9.0))));
  CHECK(s.turn().eqDepth() == edge());
  CHECK(s.turn().rows().front().T == doctest::Approx(-1.0f));
  CHECK(s.turn().rows().back().T == doctest::Approx(1.0f));
  for (size_t i = 0; i < s.turn().rows().size(); ++i) {
    if (i > 0) CHECK(s.turn().rows()[i].T >= s.turn().rows()[i - 1].T);
    CHECK(s.turn().looks()[i].rise == 1.0f);
    CHECK(s.turn().looks()[i].alpha > 0.2f);
  }
  // Out of the box: there is no edge, and the EQ stands at the box' near end.
  s.ctx.setStartMarker(2 * kBar);
  s.settle();
  CHECK(box() == lies);
  CHECK_FALSE(s.turn().here());
  CHECK(s.turn().terrain().picture().wallAlpha == 0.0f);
  CHECK(s.turn().eqDepth() == 1.0f);
  // From the front what lies after now would be before it: it is gone.
  s.ctx.setStartMarker(8 * kBar);
  s.to("front");
  CHECK(s.turn().frontRow() + 1 == s.turn().rows().size());
  CHECK(edge() == doctest::Approx(depth(bar(8.0))));
  s.to("turned");
  // Playing: the playhead, in the same land.
  s.ctx.play();
  for (const double at : {8.5, 8.515, 9.9}) {
    s.transport.setPlayheadTick(static_cast<Ticks>(bar(at)));
    s.settle();
    CHECK(s.turn().window().now == doctest::Approx(bar(at)));
    CHECK(edge() == doctest::Approx(depth(bar(at))));
    CHECK(box() == lies);
  }
  s.ctx.togglePlay();
}

TEST_CASE("visualizer turn: the land ends at now: what the window showed after it a while ago is not in its front edge") {
  // A pixel there spans several of the picture's columns, and those after the last row are still in its ring, as they were then. Silence up
  // to bar 8, sound after it: seen from bar 8 it is an empty floor, whether the window has been at bar 16 or not.
  const auto seen = [](const char* mode, bool before) {
    Turned s(640, 480);
    for (const auto& [name, rgb] : {std::pair{"Pad", 0x8499F0u}, std::pair{"Bass", 0x4BB416u}}) {
      (void)s.track(name, rgb, doc::TrackKind::Audio);
      vtest::print(s.port.store, s.port.list.back().source, 1, name, 0.0, 32.0, false);
      vtest::print(s.port.store, s.port.list.back().source, 1, name, 32.0, 64.0);
    }
    s.ctx.setStartMarker(8 * kBar);
    s.show(0, 8);
    s.to(mode);
    if (before) {
      s.bars(*s.w, 8, 16);
      s.settle(1.5);
      CHECK(s.turn().window().t1 == doctest::Approx(16.0 * static_cast<double>(kBar)));
      s.bars(*s.w, 0, 8);
      s.settle(1.5);
    }
    REQUIRE(s.turn().window().t1 == doctest::Approx(8.0 * static_cast<double>(kBar)));
    s.d.leave();
    s.settle(0.3);
    return s.picture();
  };
  for (const char* mode : {"turned", "front"}) {
    CAPTURE(mode);
    const Image fresh = seen(mode, false), again = seen(mode, true);
    REQUIRE(fresh.rgba.size() == again.rgba.size());
    const auto [most, mean] = apart(fresh, again, {0, 0, static_cast<int32_t>(fresh.width), static_cast<int32_t>(fresh.height)});
    MESSAGE(std::string(mode) << ": mean " << mean << ", most " << most);
    CHECK(most <= 1);
  }
}

// ---- the terrain -----------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer turn: a long range keeps every peak, wherever the box stands") {
  Turned s;
  s.track("Clicks", 0xE0B32A);
  // Quiet, and in every bar one single column that is loud.
  dsp::SourceColumn quiet, loud;
  quiet.silent = loud.silent = false;
  quiet.power.fill(1e-9f), loud.power.fill(1e-2f);
  const auto every = static_cast<int64_t>(static_cast<double>(kBar) / kC);
  for (int64_t c = 0; c < 64 * every; ++c) s.port.store.write(0, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, 1, c % every == every / 3 ? loud : quiet);
  s.port.store.flush(0);
  s.show(0, 32);
  s.to("turned");
  float first = 0.0f;
  for (const Ticks from : {8 * kBar, 8 * kBar + kPpq / 7, 8 * kBar + kPpq / 3, 9 * kBar + kPpq / 2 + 5, 23 * kBar + 11}) {
    CAPTURE(from);
    s.w->print().setTimeView(static_cast<double>(from), s.w->print().pxPerTick());
    s.settle();
    CHECK(s.turn().sliceColumns() > 1);
    const double each = s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns());
    // One ridge a bar, each as high as every other, now and before.
    std::vector<float> peaks, h(kRows);
    int64_t last = -10;
    for (auto n = static_cast<int64_t>(s.turn().window().t0 / each) + 1; n < static_cast<int64_t>(s.turn().window().t1 / each) - 1; ++n) {
      TurnView::Coat coat;
      (void)s.turn().slice(n, h.data(), coat);
      if (h[200] < 0.4f) continue;
      if (n == last + 1) peaks.back() = std::max(peaks.back(), h[200]);  // (a coarse column of the store on the edge of two slices)
      else peaks.push_back(h[200]);
      last = n;
    }
    CHECK(peaks.size() >= 31);
    CHECK(peaks.size() <= 33);
    if (first == 0.0f && !peaks.empty()) first = peaks.front();
    for (const float p : peaks) CHECK(p == doctest::Approx(first).epsilon(0.02));
  }
}

TEST_CASE("visualizer turn: while it plays one slice is uploaded for each new one, and in place none that is there") {
 for (const bool runs : {true, false}) {
  CAPTURE(runs);
  Turned s;
  s.many(2);
  s.show(0, 4);
  s.to("turned");
  s.w->print().setRuns(runs);
  s.ctx.play();
  double tick = 8.0 * static_cast<double>(kBar);
  s.transport.setPlayheadTick(static_cast<Ticks>(tick));
  s.settle();
  const uint64_t before = s.turn().terrain().slicesUploaded(), renders = s.turn().terrain().renders();
  uint32_t frames = 0;
  const double from = tick;
  for (; tick < from + static_cast<double>(kBar) / 2.0; ++frames) {
    tick += static_cast<double>(kPpq) * 2.0 / 60.0;
    s.transport.setPlayheadTick(static_cast<Ticks>(tick));
    s.d.advance(1.0 / 60.0);
    REQUIRE(s.d.render().ok());
  }
  const double slice = s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns());
  const double fresh = (tick - from) / slice;
  // The wall and the lines in it every frame, and the slices that came.
  const uint64_t live = uint64_t{s.turn().terrain().renders() - renders} * 3;
  const uint64_t uploaded = s.turn().terrain().slicesUploaded() - before;
  MESSAGE(frames << " frames, " << fresh << " new slices, " << uploaded << " uploads, " << live << " of them the wall's");
  CHECK(static_cast<double>(uploaded) <= static_cast<double>(live) + (runs ? fresh + 4.0 : 1.0));  // (in place the one that now stood in when the page came: it is whole when now has left it)
  s.ctx.togglePlay();
 }
}

TEST_CASE("visualizer turn: between 3D and Front, and back from half way, it uploads what it does standing still") {
  for (const bool ahead : {false, true}) {
    CAPTURE(ahead);
    Turned s;
    s.many(4);
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    s.to("turned");
    s.w->print().setAhead(ahead);
    double tick = 9.0 * static_cast<double>(kBar);
    // So many frames, 72 to a turn; the most slices uploaded in one of them. (Without render(), it is another update at the same time.)
    const auto frames = [&](int n, bool playing) {
      uint64_t most = 0;
      for (int i = 0; i < n; ++i) {
        const uint64_t sent = s.turn().terrain().slicesUploaded();
        if (playing) tick += static_cast<double>(kPpq) * 2.0 / 144.0, s.transport.setPlayheadTick(static_cast<Ticks>(tick));
        s.d.advance(1.0 / 144.0);
        most = std::max(most, s.turn().terrain().slicesUploaded() - sent);
      }
      REQUIRE(s.d.render().ok());
      return most;
    };
    for (const bool playing : {false, true}) {
      CAPTURE(playing);
      if (playing) s.transport.setPlayheadTick(static_cast<Ticks>(tick)), s.ctx.play();
      (void)frames(150, playing);
      const uint64_t still = frames(72, playing), renders = s.turn().terrain().renders();
      const auto way = [&] { return s.turn().terrain().picture().second; };
      CHECK(way() == 0.0f);
      s.press("front");
      uint64_t most = frames(30, playing);
      CHECK(way() > 0.0f);
      CHECK(way() < 1.0f);
      s.press("turned");
      most = std::max(most, frames(20, playing));
      CHECK(way() > 0.0f);
      s.press("front");
      most = std::max(most, frames(100, playing));
      CHECK(way() == 1.0f);
      const uint64_t front = frames(72, playing);
      s.press("turned");
      most = std::max(most, frames(100, playing));
      CHECK(way() == 0.0f);
      CHECK(s.turn().terrain().renders() - renders > 150);  // (it did turn)
      MESSAGE(std::string(ahead ? "Ahead, " : "") << (playing ? "playing: " : "stopped: ") << still << " slices in a frame at most in 3D, " << front << " in Front, " << most << " on the way between them");
      CHECK(most <= std::max(still, front) + 1);  // (VS.48: the box is the same one)
      if (!playing) CHECK(most == 0);
    }
    s.ctx.togglePlay();
  }
}

// ---- the EQ ----------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer turn: a minimised application draws nothing, and goes on when it is back") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.to("turned");
  double at = 8.0;
  const auto play = [&](double seconds) {
    for (double t = 0.0; t < seconds; t += 1.0 / 60.0) {
      at += 1.0 / 60.0 / 2.0;
      s.transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kBar)));
      s.d.advance(1.0 / 60.0);
    }
  };
  s.ctx.play();
  play(0.5);
  REQUIRE(s.turn().window().now == doctest::Approx(at * static_cast<double>(kBar)).epsilon(0.005));
  s.d.tree().setPresented(false);
  play(0.1);
  const uint64_t frames = s.turn().frames();
  play(1.0);
  CHECK(s.turn().frames() == frames);
  s.d.tree().setPresented(true);  // (everything is painted again, nothing is laid out)
  play(0.2);
  CHECK(s.turn().frames() > frames);
  CHECK(s.turn().window().now == doctest::Approx(at * static_cast<double>(kBar)).epsilon(0.005));
}

TEST_CASE("visualizer turn: the EQ's bands are taken in the front edge") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -12.0);
  REQUIRE(id.valid());
  auto band = [&] {
    for (const doc::PaintBand& b : s.bandsOf("Pad"))
      if (b.id == id) return b;
    FAIL("the band is gone");
    return doc::PaintBand{};
  };
  for (const char* view : {"front", "turned"}) {
    CAPTURE(view);
    s.to(view);
    REQUIRE(s.turn().nodeOf(id).has_value());
    const Vec2 at = *s.turn().nodeOf(id);
    const double hz = band().frequency.at(0.0), db = band().gain.at(0.0);
    const Vec2 there = s.turn().place(hz, db);
    CHECK(std::hypot(at.x - there.x, at.y - there.y) < 0.6f);
    const size_t steps = s.steps();
    // A slip of the hand moves nothing.
    s.d.down(at);
    s.d.move({at.x + 2.0f, at.y - 3.0f});
    s.d.up({at.x + 2.0f, at.y - 3.0f});
    CHECK(s.steps() == steps);
    CHECK(band().gain.at(0.0) == db);
    // Dragged: its frequency and gain, the sound with every step, one undo step.
    const Vec2 to = s.turn().place(2500.0, 6.0);
    s.d.move(at);
    s.d.down(at);
    s.d.move({0.5f * (at.x + to.x), 0.5f * (at.y + to.y)});
    s.d.advance(0.01);  // (it follows once a frame: VS.23)
    CHECK(band().gain.at(0.0) > db + 1.0);
    s.d.move(to);
    s.d.up(to);
    s.settle(0.1);
    CHECK(s.steps() == steps + 1);
    CHECK(band().frequency.at(0.0) == doctest::Approx(2500.0).epsilon(0.03));
    CHECK(band().gain.at(0.0) == doctest::Approx(6.0).epsilon(0.1));
    CHECK(s.w->lines().selected() == id);
    // Esc while dragging: as if it had never been touched.
    const Vec2 now = *s.turn().nodeOf(id);
    s.d.down(now);
    s.d.move({now.x + 80.0f, now.y + 40.0f});
    CHECK(band().frequency.at(0.0) > 2600.0);
    s.d.press("Escape");
    s.d.up({now.x + 80.0f, now.y + 40.0f});
    CHECK(s.steps() == steps + 1);
    CHECK(band().frequency.at(0.0) == doctest::Approx(2500.0).epsilon(0.03));
    // The wheel: its Q, a run of notches one step.
    const double q = band().q.at(0.0);
    s.d.wheel(now, 1.0f), s.d.wheel(now, 1.0f), s.d.wheel(now, 1.0f);
    CHECK(band().q.at(0.0) > q);
    CHECK(s.steps() == steps + 2);
    REQUIRE(s.ctx.store().undo());
    CHECK(band().q.at(0.0) == doctest::Approx(q));
    REQUIRE(s.ctx.store().undo());
    CHECK(band().frequency.at(0.0) == doctest::Approx(hz));
    s.settle(0.1);
  }
  // A double-click on a node: 0 dB; elsewhere: a new band; Delete: it goes.
  s.to("front");
  s.d.doubleClick(*s.turn().nodeOf(id));
  CHECK(std::fabs(band().gain.at(0.0)) < 0.01);
  s.settle(0.1);
  const size_t many = s.bandsOf("Pad").size();
  const Vec2 empty = s.turn().place(300.0, 9.0);
  s.d.doubleClick(empty);
  s.settle(0.1);
  REQUIRE(s.bandsOf("Pad").size() == many + 1);
  const doc::DeviceId made = s.w->lines().selected();
  REQUIRE(made.valid());
  CHECK(made != id);
  for (const doc::PaintBand& b : s.bandsOf("Pad"))
    if (b.id == made) {
      CHECK(b.frequency.at(0.0) == doctest::Approx(300.0).epsilon(0.03));
      CHECK(b.gain.at(0.0) == doctest::Approx(9.0).epsilon(0.1));
    }
  s.d.press("Delete");
  CHECK(s.bandsOf("Pad").size() == many);
  // The menu is the EQ's own.
  s.settle(0.1);
  s.d.click(*s.turn().nodeOf(id), mod::kNone, PointerButton::Right);
  s.d.advance(0.1);
  const auto* menu = dynamic_cast<Menu*>(s.layer->top());
  REQUIRE(menu != nullptr);
  CHECK(menu->items().front().label == "Type");
  s.d.press("Escape");
}

TEST_CASE("visualizer turn: a cut is a valley, a boost a ridge, in the terrain as in the picture") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  s.to("turned");
  // The loudest row around 1 kHz: with 12 dB less there is still sound in it.
  const auto h = s.turn().nowHeights();
  const auto of = [](float hz) { return static_cast<std::ptrdiff_t>(dsp::sourceRowOf(hz)); };
  const auto r = static_cast<uint32_t>(std::max_element(h.begin() + of(700.0f), h.begin() + of(1400.0f)) - h.begin());
  const double hz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(r) + 0.5f));
  const uint16_t before = h[r];
  const RowHeights law(s.turn().slope());
  REQUIRE(law.moved(r, static_cast<float>(before) / 65535.0f, -12.0f) > 0.02f);
  REQUIRE(s.bell("Pad", hz, -12.0).valid());
  s.settle(0.1);
  const uint16_t cut = s.turn().nowHeights()[r];
  CHECK(cut < before);
  // As far down as 12 dB are, on the scale the heights have.
  CHECK(static_cast<double>(cut) / 65535.0 == doctest::Approx(static_cast<double>(law.moved(r, static_cast<float>(before) / 65535.0f, -12.0f))).epsilon(0.02).scale(1.0));
  s.ctx.setStartMarker(9 * kBar);
  s.settle();
  REQUIRE(s.bell("Pad", hz, 18.0).valid());
  s.settle(0.1);
  CHECK(s.turn().nowHeights()[r] > 0);
}

TEST_CASE("visualizer turn: with everything shown it is the master's EQ, once for all sources") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.to("front");
  const doc::TrackId master = s.ctx.doc()->master->id;
  REQUIRE(s.w->lines().target().track == master);
  const std::vector<uint16_t> before(s.turn().nowHeights().begin(), s.turn().nowHeights().end());
  // No EQ yet: a double-click in the front edge makes it.
  const size_t steps = s.steps();
  s.d.doubleClick(s.turn().place(220.0, -18.0));
  s.settle(0.1);
  CHECK(s.steps() == steps + 1);
  const auto eq = doc::paintEq(*s.ctx.doc(), master);
  REQUIRE(eq.has_value());
  REQUIRE(eq->bands.size() == 1);
  CHECK(eq->bands[0].frequency.at(0.0) == doctest::Approx(220.0).epsilon(0.03));
  CHECK(eq->bands[0].gain.at(0.0) == doctest::Approx(-18.0).epsilon(0.05));
  // A valley in all of them: every row as far down as the bell is there, on the scale of the heights.
  const std::vector<uint16_t> after(s.turn().nowHeights().begin(), s.turn().nowHeights().end());
  alignas(32) std::array<float, kRows> power;
  power.fill(1.0f);
  timesBand(eq->bands[0], 0.0, s.ctx.sampleRate() * eq->oversample, power.data());
  int looked = 0;
  const RowHeights law(s.turn().slope());
  for (uint32_t r = 0; r < kRows; ++r) {
    if (before[r] == 0) continue;
    const double want = static_cast<double>(law.moved(r, static_cast<float>(before[r]) / 65535.0f, 10.0f * std::log10(power[r])));
    if (want < 0.02) continue;
    ++looked;
    CAPTURE(r);
    CHECK(static_cast<double>(after[r]) / 65535.0 == doctest::Approx(want).epsilon(0.02).scale(1.0));
  }
  CHECK(looked > 30);
}

TEST_CASE("visualizer turn: from the front a sound stands where the dB scale says, at every frequency and tilt") {
  Turned s;
  (void)s.track("Tones", 0x8499F0u, doc::TrackKind::Audio);
  vtest::print(s.port.store, s.port.list.back().source, 1, "Tones", 0.0, 64.0);
  s.ctx.setStartMarker(8 * kBar);
  s.show(4, 12);
  s.to("front");
  s.settle();
  const auto rowAt = [](double hz) { return static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz))); };
  const auto* box = dynamic_cast<const DragBox*>(s.turn().find("tilt"));
  REQUIRE(box != nullptr);
  CHECK(box->valueText() == "Tilt 1.5");
  for (const float slope : {-3.0f, -2.0f, 0.0f, 1.5f, 3.0f, 4.5f}) {
    CAPTURE(slope);
    s.turn().setSlope(slope);
    s.settle(1.0);
    const Image img = s.picture();
    const IRect pane = s.turn().rect();
    const RowHeights& law = s.w->print().picture().high();
    for (const double hz : {100.0, 1000.0, 10000.0}) {
      CAPTURE(hz);
      // The tone is a row or two wide: its power is what these hold.
      double power = 0.0;
      uint32_t top = rowAt(hz) - 3;
      for (uint32_t r = rowAt(hz) - 3; r <= rowAt(hz) + 3; ++r) {
        const uint16_t h = s.turn().nowHeights()[r];
        if (h > s.turn().nowHeights()[top]) top = r;
        if (h != 0) power += std::pow(10.0, 0.1 * static_cast<double>(law.levelDb(r, static_cast<float>(h) / 65535.0f)));
      }
      CHECK(10.0 * std::log10(power) == doctest::Approx(-30.0).epsilon(0.03));
      // The scale's line for that level passes through the curve's tip.
      const double tip = static_cast<double>(law.levelDb(top, static_cast<float>(s.turn().nowHeights()[top]) / 65535.0f));
      const float at = s.turn().placeOfLevel(static_cast<double>(dsp::sourceRowHz(static_cast<float>(top) + 0.5f)), tip).y;
      const float want = s.turn().projector()(0.0f, turn::kHeight * (2.0f * static_cast<float>(s.turn().nowHeights()[top]) / 65535.0f - 1.0f), 1.0f).y;
      CHECK(std::fabs(at - want) < 0.6f);
      // … and so does what is drawn, however narrow the tone is and wherever the curve's points lie.
      const auto x = static_cast<uint32_t>(std::lround(s.turn().projector()(s.turn().across().at(static_cast<double>(top) + 0.5), 0.0f, 1.0f).x));
      int32_t drawn = pane.bottom();
      for (int32_t y = pane.y; y < pane.bottom() && drawn == pane.bottom(); ++y)
        for (uint32_t c = x - 3; c <= x + 3; ++c)
          if (img.pixel(c, static_cast<uint32_t>(y))[2] > 200) drawn = y;
      CHECK(std::fabs(static_cast<float>(drawn) - want) < 3.0f);
    }
  }
}

TEST_CASE("visualizer turn: the highs are seen from the front and from the side, however the picture is tilted (VS.51)") {
  // A hi-hat on every quarter of a bar, 35 dB down a row, that has stopped: what is seen of it is the past (from the front each hit is a faint
  // veil, and they lie over each other; now there is nothing that would stand before them). Beside it the same view with nothing in it.
  Turned s, nothing;
  dsp::SourceColumn c{};
  c.silent = false;
  for (uint32_t r = static_cast<uint32_t>(dsp::sourceRowOf(2000.0f)); r < kRows; ++r) c.power[r] = std::pow(10.0f, -3.5f);
  for (Turned* x : {&s, &nothing}) {
    (void)x->track("Hats", 0x46E08A, doc::TrackKind::Audio);
    for (double bar = 4.0; x == &s && bar < 9.5; bar += 0.25)
      x->port.store.write(x->port.list.back().source, bar * static_cast<double>(kBar), (bar + 0.125) * static_cast<double>(kBar), 1, vtest::steady(c));
    x->port.store.flush(x->port.list.back().source);
    x->ctx.setStartMarker(10 * kBar);
    x->show(4, 12);
    x->d.leave();
  }
  const auto light = [](const uint8_t* p) { return int{p[0]} + p[1] + p[2]; };
  for (const char* mode : {"front", "turned"})
    for (const float slope : {3.0f, 1.5f, 0.0f, -2.0f, -3.0f}) {
      CAPTURE(mode);
      CAPTURE(slope);
      for (Turned* x : {&s, &nothing}) x->to(mode), x->turn().setSlope(slope), x->settle(1.0);
      const Image with = s.picture(), without = nothing.picture();
      const bool front = s.turn().mode() == visualizer::TurnMode::Front;
      int all = 0;
      for (const double hz : {3000.0, 5000.0, 7000.0, 11000.0}) {
        CAPTURE(hz);
        // From the front a little under its top (towards the ground it is less and less); from the side on top of it.
        const TurnView::Window& w = s.turn().window();
        const float F = s.turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))), T = static_cast<float>(2.0 * (6.06 * static_cast<double>(kBar) - w.t0) / (w.t1 - w.t0) - 1.0);
        const Vec2 foot = s.turn().projector()(F, -turn::kHeight, T);
        Vec2 p = s.turn().placeOfLevel(hz, -35.0);
        if (front) p.y += 0.15f * (foot.y - p.y);
        else p = s.turn().projector()(F, turn::kHeight * (2.0f * RowHeights(slope).heightOf(static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz))), -35.0f) - 1.0f), T);
        const auto x = static_cast<uint32_t>(std::lround(p.x)), y = static_cast<uint32_t>(std::lround(p.y));
        const int more = light(with.pixel(x, y)) - light(without.pixel(x, y));
        CHECK(more >= 30);
        all += more;
      }
      MESSAGE(std::string(mode) << ", tilt " << slope << ": " << all / 4 << " of 765 brighter than where nothing is");
    }
}

TEST_CASE("visualizer turn: the level that was put in is what the pointer says, above and below the knee, at any tilt (VS.51)") {
  constexpr std::pair<float, float> kPut[] = {{80.0f, -25.0f}, {500.0f, -45.0f}, {2000.0f, -70.0f}, {6000.0f, -52.0f}, {12000.0f, -90.0f}};  // Hz, dB
  Turned s;
  (void)s.track("Steps", 0x46E08A, doc::TrackKind::Audio);
  dsp::SourceColumn c{};
  c.silent = false;
  for (const auto& [hz, db] : kPut)
    for (uint32_t r = static_cast<uint32_t>(dsp::sourceRowOf(hz)) - 8, k = 0; k < 17; ++k) c.power[r + k] = std::pow(10.0f, 0.1f * db);
  s.port.store.write(s.port.list.back().source, 0.0, 16.0 * static_cast<double>(kBar), 1, vtest::steady(c));
  s.port.store.flush(s.port.list.back().source);
  s.ctx.setStartMarker(8 * kBar);
  s.show(4, 12);
  const auto said = [](std::span<const PointerLine> lines) {  // dB of the track's line
    for (const PointerLine& l : lines)
      if (l.text == "Steps" && l.value.size() > 3) return -std::atof(l.value.c_str() + 3);
    return 0.0;
  };
  for (const auto& [hz, db] : kPut) {
    s.d.move(s.flatAt(6.0 * static_cast<double>(kBar), static_cast<double>(hz)));
    s.settle(0.1);
    CAPTURE(hz);
    CHECK(said(s.w->print().pointerLines()) == doctest::Approx(static_cast<double>(db)).epsilon(0.01));
  }
  s.to("front");
  int below = 0;
  for (const float slope : {-3.0f, -2.0f, 0.0f, 1.5f, 3.0f}) {
    s.turn().setSlope(slope);
    s.settle(1.0);
    const RowHeights law(slope);
    for (const auto& [hz, db] : kPut) {
      CAPTURE(slope);
      CAPTURE(hz);
      s.d.move(s.turn().place(static_cast<double>(hz), 6.0));
      s.settle(0.1);
      CHECK(said(s.turn().pointerLines()) == doctest::Approx(static_cast<double>(db)).epsilon(0.015).scale(1.0));
      below += db < law.knee[static_cast<size_t>(dsp::sourceRowOf(hz))] ? 1 : 0;
    }
  }
  CHECK(below > 10);
}

TEST_CASE("visualizer turn: what is highlighted is lit, the rest is dark") {
  Turned s;
  s.song();
  s.show(4, 12);
  // A box around the middle of the picture. Drawing one puts the start marker at its beginning: it lies after now.
  const IRect r = s.w->print().plotRect();
  const Vec2 a{static_cast<float>(r.x) + 0.2f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.55f * static_cast<float>(r.h)};
  const Vec2 b{static_cast<float>(r.x) + 0.45f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.85f * static_cast<float>(r.h)};
  s.d.drag(a, b, 6, mod::kShift);
  const HighlightTool& tool = s.w->readout().tool(HighlightReadout::On::Song);
  REQUIRE(tool.has());
  const HighlightShape::Bounds h = tool.shape().bounds();
  REQUIRE(static_cast<double>(s.ctx.startMarker()) == doctest::Approx(h.x0).epsilon(0.01));
  s.to("turned");
  s.d.leave();
  const TurnView::Window& w = s.turn().window();
  CHECK(w.t0 < h.x0);
  CHECK(w.t1 > h.x1);
  // Inside it and at the same time under it: how bright they are on the screen.
  s.w->readout().setVisible(false);  // (its card may lie over it)
  const auto light = [&](const Image& lit, double t0, double t1, double row0, double row1) {
    double sum = 0.0;
    int n = 0;
    for (int i = 1; i < 16; ++i)
      for (int k = 1; k < 16; ++k) {
        const double tick = t0 + (t1 - t0) * i / 16.0, row = row0 + (row1 - row0) * k / 16.0;
        const Vec2 at = s.turn().projector()(s.turn().across().at(row), -0.6f * turn::kHeight, static_cast<float>(2.0 * (tick - s.turn().window().t0) / (s.turn().window().t1 - s.turn().window().t0) - 1.0));
        const auto px = lit.pixel(static_cast<uint32_t>(std::lround(at.x)), static_cast<uint32_t>(std::lround(at.y)));
        sum += std::max({px[0], px[1], px[2]}), ++n;
      }
    return sum / n;
  };
  const Image at = s.picture();
  const double in = light(at, h.x0, h.x1, h.row0, h.row1), under = light(at, h.x0, h.x1, 10.0, h.row0 - 12.0);
  CAPTURE(in);
  CAPTURE(under);
  CHECK(in > 2.0 * under);
  // Nothing of it in the box: nothing is dark for it.
  s.bars(*s.w, 12, 20);
  s.settle();
  REQUIRE(s.turn().window().t0 > h.x1);
  CHECK(light(s.picture(), 14.0 * static_cast<double>(kBar), 16.0 * static_cast<double>(kBar), 10.0, h.row0 - 12.0) > 1.5 * under);
}

// ---- dynamic bands ---------------------------------------------------------------------------------------------------------------

namespace {
struct Moves final : BandMotion {
  uint64_t stamped = 1;
  std::vector<BandMove> all;
  double from = 0.0;  // before it nothing is known
  mutable uint32_t source = 0;
  size_t at(uint32_t s, double tick, std::span<BandMove> out) const override {
    source = s;
    if (tick < from) return 0;
    std::copy_n(all.begin(), std::min(out.size(), all.size()), out.begin());
    return all.size();
  }
  uint64_t stamp() const noexcept override { return stamped; }
};
// One band that is pushed down on every beat and comes back until the next.
struct Pumping final : BandMotion {
  uint64_t stamped = 1;
  doc::DeviceId band;
  double now = 0.0;     // where it does the most
  float most = 0.0f;
  size_t at(uint32_t, double tick, std::span<BandMove> out) const override {
    const double beat = static_cast<double>(kBar) / 4.0, since = std::fmod(std::fmod(tick - now, beat) + beat, beat) / beat;
    out[0] = {band, most * static_cast<float>(std::exp(-3.0 * since))};
    return most != 0.0f ? 1 : 0;
  }
  uint64_t stamp() const noexcept override { return stamped; }
};
}  // namespace

TEST_CASE("visualizer turn: what dynamic bands do now is asked for the EQ in the front edge") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -3.0);
  s.dynamic(s.trackOf("Pad"), id, -12.0);
  s.to("front");
  Moves m;
  m.all = {{id, -9.0f}};
  s.turn().setMotion(&m);
  s.settle(0.1);
  CHECK(m.source == s.port.byName("Pad")->source);
  const Image with = s.picture();
  // Nothing known: the plain print, no outline.
  m.all.clear();
  ++m.stamped;
  s.turn().wake();
  s.turn().setMotion(&m);
  s.settle(0.1);
  const Image without = s.picture();
  CHECK(apart(with, without, s.w->print().rect()).second > 0.02);
  s.turn().setMotion(nullptr);
  s.settle(0.1);
  CHECK(apart(s.picture(), without, s.w->print().rect()).second < 0.001);
}

TEST_CASE("visualizer turn: the push of a dynamic band is seen among eight sources, in its colour, and says nothing at 0 dB") {
  Turned s(1100, 560);
  s.song();
  s.show(6, 14);
  s.ctx.setStartMarker(13 * kBar);
  s.to("front");
  s.d.doubleClick(s.turn().place(260.0, 0.0));
  s.settle();
  Pumping m;
  m.band = s.w->lines().selected();
  m.now = 13.0 * static_cast<double>(kBar);
  REQUIRE(m.band.valid());
  s.dynamic(s.ctx.doc()->master->id, m.band, -12.0);
  s.press("marks");  // (off: they say it too, in a way of their own: test_visualizer_land.cpp)
  s.turn().setPlaneOn(false);  // (VS.25: it says it instead of the land's colours: test_visualizer_plane.cpp)
  s.d.leave();
  s.settle(0.5);
  const IRect plot = s.w->print().rect();
  for (const char* view : {"turned", "front"}) {
    CAPTURE(std::string(view));
    s.turn().setMotion(nullptr);
    s.to(view);
    s.settle(0.1);
    const Image none = s.picture();
    // How much nearer to the band's colour the picture is where it differs: red over blue.
    const Rgba c = panel::bandColour(0);
    REQUIRE(redOf(c) > blueOf(c) + 100);
    const auto redder = [&] {
      const Image now = s.picture();
      double sum = 0.0;
      for (int32_t y = plot.y; y < plot.bottom(); ++y)
        for (int32_t x = plot.x; x < plot.right(); ++x) {
          const size_t at = (static_cast<size_t>(y) * now.width + static_cast<size_t>(x)) * 4;
          const int was = int{none.rgba[at]} - int{none.rgba[at + 2]}, is = int{now.rgba[at]} - int{now.rgba[at + 2]};
          sum += std::max(0, is - was);
        }
      return sum / 255.0;
    };
    s.turn().setMotion(&m);
    m.most = 0.0f, ++m.stamped;
    s.turn().wake();
    s.settle(0.1);
    CHECK(apart(s.picture(), none, plot).first == 0);
    double before = 100.0;  // pixels as red as can be
    for (const float db : {-3.0f, -9.0f}) {
      m.most = db, ++m.stamped;
      s.turn().wake();
      s.settle(0.1);
      const double is = redder();
      MESSAGE(std::string(view) << " " << db << " dB: " << is);
      CHECK(is > 1.5 * before);  // (3 dB are seen by the band's curve too, not only by the sheet: VS.11)
      before = is;
    }
    // At rest, and with another stamp under which nothing has changed, no slice is sent again: only the front edge is.
    const uint64_t sent = s.turn().terrain().slicesUploaded();
    s.settle(0.2);
    CHECK(s.turn().terrain().slicesUploaded() == sent);
    ++m.stamped;
    s.turn().wake();
    s.settle(0.1);
    CHECK(s.turn().terrain().slicesUploaded() - sent <= 1 + TurnView::kMostCurves + 1);
  }
  // It runs back with the history: a slice of an earlier beat has the coat it had then, one between two beats less.
  const double each = s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns());
  const auto coat = [&](double bar) {
    std::vector<float> h(kRows);
    TurnView::Coat c;
    (void)s.turn().slice(static_cast<int64_t>(bar * static_cast<double>(kBar) / each), h.data(), c);
    return *std::max_element(c.strong.begin(), c.strong.end());
  };
  CHECK(coat(9.04) > 0.6f * 0.25f);  // (of that much a quarter is on the land: a hint, the tracks keep their colours)
  CHECK(coat(9.2) < 0.7f * coat(9.04));
  s.turn().setMotion(nullptr);
}

TEST_CASE("visualizer turn: the master's dynamic bands push down what was printed before them") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.to("front");
  s.d.doubleClick(s.turn().place(400.0, 1.0));
  s.settle(0.1);
  const doc::DeviceId id = s.w->lines().selected();
  REQUIRE(id.valid());
  s.dynamic(s.ctx.doc()->master->id, id, -12.0);
  const double each = s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns());
  const auto early = static_cast<int64_t>(5.5 * static_cast<double>(kBar) / each), late = static_cast<int64_t>(7.5 * static_cast<double>(kBar) / each);
  const auto heights = [&](int64_t n) {
    std::vector<float> h(kRows);
    TurnView::Coat coat;
    (void)s.turn().slice(n, h.data(), coat);
    return h;
  };
  const std::vector<float> early0 = heights(early), late0 = heights(late);
  Moves m;
  m.all = {{id, -12.0f}};
  m.from = 6.5 * static_cast<double>(kBar);  // nothing is known of what it did before
  s.turn().setMotion(&m);
  s.settle(0.1);
  CHECK(m.source == BandMotion::kMaster);
  CHECK(heights(early) == early0);
  const std::vector<float> down = heights(late);
  double most = 0.0;
  for (uint32_t r = 0; r < kRows; ++r) {
    CHECK(down[r] <= late0[r] + 1e-6f);
    most = std::max(most, static_cast<double>(late0[r] - down[r]));
  }
  CHECK(most > 0.08);
  s.turn().setMotion(nullptr);
  s.settle(0.1);
  CHECK(heights(late) == late0);
}

// ---- what a review found --------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer turn: a double-click beside the front edge makes no band") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.to("turned");
  const size_t steps = s.steps();
  const IRect r = s.w->print().rect();
  const doc::TrackId master = s.ctx.doc()->master->id;
  int beside = 0;
  for (const auto& [x, y] : {std::pair{0.97f, 0.05f}, std::pair{0.03f, 0.05f}, std::pair{0.97f, 0.5f}, std::pair{0.03f, 0.9f}, std::pair{0.97f, 0.97f}, std::pair{0.8f, 0.04f}}) {
    const Vec2 at{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + y * static_cast<float>(r.h)};
    float F = 0.0f, H = 0.0f;
    REQUIRE(turn::onPlane(s.turn().projector(), at, 1.0f, F, H));
    if (std::fabs(F) <= 1.0f && std::fabs(H) <= turn::kHeight) continue;
    ++beside;
    CAPTURE(x);
    CAPTURE(y);
    s.d.doubleClick(at);
    s.settle(0.1);
    CHECK(s.steps() == steps);
    CHECK_FALSE(doc::paintEq(*s.ctx.doc(), master).has_value());
  }
  CHECK(beside >= 3);
  // On it, as ever.
  s.d.doubleClick(s.turn().place(1000.0, 6.0));
  s.settle(0.1);
  CHECK(s.steps() == steps + 1);
}

TEST_CASE("visualizer turn: moved or turned on its way to a view it is the 3D view, not that one") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  s.w->tools().setMode(PlotMode::EqLine);
  const auto on = [&](const char* n) { return dynamic_cast<Toggle*>(s.w->find(n))->on(); };
  for (const char* view : {"flat", "front"})
    for (const char* how : {"middle", "right"}) {
      CAPTURE(std::string(view));
      CAPTURE(std::string(how));
      s.to("turned");
      s.press(view);
      s.d.advance(0.1), s.d.advance(0.05);
      REQUIRE(s.turn().on());
      const Vec2 a = s.middle(), b{a.x + 60.0f, a.y + 10.0f};
      if (how[0] == 'r') s.d.drag(a, b, 4, mod::kNone, PointerButton::Right);
      else s.d.down(a, PointerButton::Middle), s.d.move(b), s.d.up(b, PointerButton::Middle);
      s.settle();
      // What stands there and what the window says are the same thing. The tool stays in hand (VS.13).
      CHECK(s.turn().on());
      CHECK(s.turn().mode() == TurnMode::Turned);
      CHECK(on("turned"));
      CHECK_FALSE(on(view));
      CHECK(s.w->tools().mode() == PlotMode::EqLine);
      CHECK(s.bandsOf("Pad").empty());
    }
}

TEST_CASE("visualizer turn: a notch of the wheel on its way to a view does not stop it there") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush})
    for (const char* view : {"flat", "front", "turned"}) {
      if (tool == PlotMode::EqBrush && view[1] == 'r') continue;  // (none in Front)
      CAPTURE(static_cast<int>(tool)); CAPTURE(std::string(view));
      s.to(view[0] == 't' ? "flat" : "turned");
      s.hold(tool);
      s.w->print().setRows(100.0, 300.0);
      s.settle(0.1);
      const Vec2 at = s.middle();
      if (view[0] != 't') s.d.wheel(at, 1.0f), s.settle(0.1);  // zoomed there: another run of the wheel than the one that comes
      const double row = s.w->print().row0(), size = s.w->tools().settings().size;
      s.press(view);
      for (int i = 0; i < 3; ++i) {
        s.d.advance(0.05);
        REQUIRE(s.turn().on());
        s.d.wheel(at, 1.0f);
      }
      s.settle();
      CHECK(s.turn().on() == (view[1] != 'l'));
      CHECK(s.turn().mode() == (view[0] == 't' ? TurnMode::Turned : view[1] == 'l' ? TurnMode::Flat : TurnMode::Front));
      CHECK(s.turn().pose() == (view[0] == 't' ? s.home() : view[1] == 'l' ? turn::kFlat : turn::kFront));
      CHECK(s.w->print().row0() == row);
      CHECK(s.w->tools().settings().size == size);
      // There it does what it does there.
      s.d.wheel(at, 1.0f);
      if (view[1] != 'l') CHECK(s.turn().pose().zoom > 1.0f);
      else if (tool == PlotMode::EqBrush) CHECK(s.w->tools().settings().size > size);
      else CHECK(s.w->print().row0() > row);
      CHECK(s.w->tools().mode() == tool);
    }
}

TEST_CASE("visualizer turn: on the way to Flat the EQ fades, in nobody's hands") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, -12.0);
  s.to("front");
  REQUIRE(s.turn().nodeOf(id).has_value());
  s.press("flat");
  s.d.advance(0.02), s.d.advance(0.02);
  REQUIRE(s.d.render().ok());
  REQUIRE(s.turn().on());
  CHECK(s.turn().nodeOf(id).has_value());  // still drawn
  // … and a press, the wheel, a double-click there do nothing to it.
  const size_t steps = s.steps();
  const double q = s.bandsOf("Pad")[0].q.at(0.0);
  const Vec2 at = *s.turn().nodeOf(id);
  s.d.doubleClick(at);
  s.d.wheel(at, 1.0f);
  CHECK(s.steps() == steps);
  CHECK(s.bandsOf("Pad")[0].q.at(0.0) == q);
  CHECK(s.w->print().row1() - s.w->print().row0() == doctest::Approx(static_cast<double>(kRows)));
  s.press("flat");
  s.settle();
  CHECK_FALSE(s.turn().on());
  CHECK_FALSE(s.turn().nodeOf(id).has_value());
  // And back: they can be taken again.
  s.to("front");
  REQUIRE(s.turn().nodeOf(id).has_value());
  s.d.click(*s.turn().nodeOf(id));
  s.d.wheel(*s.turn().nodeOf(id), 1.0f);
  CHECK(s.steps() == steps + 1);
}

TEST_CASE("visualizer turn: an edit while it plays leaves what falls falling") {
  Turned s;
  (void)s.track("Clicks", 0xE0B32A, doc::TrackKind::Audio);
  s.port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
  dsp::SourceColumn quiet, loud;
  quiet.silent = loud.silent = false;
  quiet.power.fill(1e-9f), loud.power.fill(1e-2f);
  const auto bar = static_cast<int64_t>(static_cast<double>(kBar) / kC);
  for (int64_t c = 0; c < 16 * bar; ++c) s.port.store.write(0, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, 1, c < 8 * bar ? loud : quiet);
  s.port.store.flush(0);
  s.show(4, 12);
  s.to("front");
  s.ctx.play();
  double at = 7.5 * static_cast<double>(kBar);
  const auto play = [&](double until) {
    for (; at < until * static_cast<double>(kBar); at += static_cast<double>(kPpq) * 2.0 / 60.0) {
      s.transport.setPlayheadTick(static_cast<Ticks>(at));
      s.d.advance(1.0 / 60.0);
    }
  };
  play(8.03);  // (some 60 ms after the last loud column)
  const float falls = s.turn().fallen()[200];
  REQUIRE(static_cast<float>(s.turn().nowHeights()[200]) / 65535.0f < 0.5f * falls);
  // The master's EQ is edited, as at every step of a drag: one frame on it has fallen by a frame.
  REQUIRE(s.bell("Clicks", 8000.0, -3.0).valid());
  s.port.changed();
  play(8.03 + 1.0 / 60.0 / 2.0);
  CHECK(s.turn().fallen()[200] > 0.7f * falls);
  CHECK(s.turn().fallen()[200] < falls);
  // The playhead stands for some frames (long audio blocks): they count too.
  const float before = s.turn().fallen()[200];
  for (int i = 0; i < 6; ++i) s.d.advance(1.0 / 60.0);
  s.transport.setPlayheadTick(static_cast<Ticks>(at));
  s.d.advance(1.0 / 60.0);
  CHECK(s.turn().fallen()[200] < 0.62f * before);
  s.ctx.togglePlay();
}

TEST_CASE("visualizer turn: a solo let go while it is turned puts the tool away for good, as in Flat") {
  Turned s;
  s.two();
  s.show(4, 12);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.trackOf("Bass"), true}).ok());
  s.settle(0.1);
  REQUIRE(s.w->tools().mode() == PlotMode::Find);
  REQUIRE(s.w->lines().target().track == s.trackOf("Bass"));  // (VS.35: also without a tool: the filters at the picture's edges are its)
  s.w->tools().setMode(PlotMode::EqLine);
  REQUIRE(s.w->lines().target().track == s.trackOf("Bass"));
  s.to("turned");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.trackOf("Bass"), false}).ok());
  s.settle(0.1);
  CHECK(s.w->tools().mode() == PlotMode::Find);
  s.to("flat");
  CHECK(s.w->tools().mode() == PlotMode::Find);
  const size_t steps = s.steps();
  s.d.click(s.middle());
  CHECK(s.steps() == steps);
}

TEST_CASE("visualizer turn: back in Flat its textures are gone") {
  Turned s;
  s.song();
  s.show(4, 16);
  CHECK_FALSE(s.turn().terrain().attached());
  s.to("turned");
  CHECK(s.turn().terrain().attached());
  const Image before = s.picture();
  s.to("flat");
  CHECK_FALSE(s.turn().terrain().attached());
  s.to("turned");
  s.d.leave();
  CHECK(apart(before, s.picture(), s.w->print().plotRect()).second < 0.5);
}

TEST_CASE("visualizer turn: the wheel and a middle drag over the highlight's card do what they do beside it") {
  Turned s;
  s.song();
  s.show(4, 16);
  const IRect r = s.w->print().plotRect();
  const auto in = [&](float x, float y) { return Vec2{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + y * static_cast<float>(r.h)}; };
  s.d.drag(in(0.4f, 0.4f), in(0.6f, 0.8f), 6, mod::kShift);
  s.settle();
  s.to("turned");
  const IRect card = s.w->readout().card();
  REQUIRE_FALSE(card.empty());
  const Vec2 c{static_cast<float>(card.x) + 0.5f * static_cast<float>(card.w), static_cast<float>(card.bottom()) - 4.0f};
  const double origin = s.w->print().originTick(), row0 = s.w->print().row0();
  const Ticks marker = s.ctx.startMarker();
  s.d.down(c, PointerButton::Middle), s.d.move({c.x - 90.0f, c.y}), s.d.up({c.x - 90.0f, c.y}, PointerButton::Middle);
  CHECK(s.turn().pose().panX < -0.05f);
  CHECK(s.w->print().originTick() == origin);  // (Flat behind it stays where it was)
  CHECK(s.w->print().row0() == row0);
  s.d.wheel(c, -2.0f, 0.0f, mod::kShift);  // (through the song, as flat; it moved the start marker)
  CHECK(s.w->print().originTick() > origin);
  CHECK(s.ctx.startMarker() == marker);
  s.d.wheel(c, 1.0f);
  CHECK(s.turn().pose().zoom > 1.05f);
}

TEST_CASE("visualizer turn: what was printed while the application was minimised is there when it is back") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  s.to("front");
  const auto r = static_cast<size_t>(dsp::sourceRowOf(1000.0f));
  const uint16_t was = s.turn().nowHeights()[r];
  REQUIRE(was > 4000);
  s.d.tree().setPresented(false);
  s.d.advance(0.1);
  dsp::SourceColumn none;
  none.silent = false;
  none.power.fill(1e-9f);
  const uint32_t pad = s.port.byName("Pad")->source;
  for (auto c = static_cast<int64_t>(7.0 * static_cast<double>(kBar) / kC); c < static_cast<int64_t>(9.0 * static_cast<double>(kBar) / kC); ++c) s.port.store.write(pad, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, 1, none);
  s.port.store.flush(pad);
  s.w->print().printsChanged();
  s.d.advance(0.5);
  s.d.tree().setPresented(true);
  s.settle();
  CHECK(s.turn().nowHeights()[r] < was / 2);
}

TEST_CASE("visualizer turn: from the front what was is fainter than what is, what a band did to it is not") {
  // One track in red that ended half a bar ago: nothing of now is in the picture.
  Turned s(1100, 560);
  (void)s.track("Pad", 0xF04848u, doc::TrackKind::Audio);
  s.port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
  vtest::print(s.port.store, s.port.list.back().source, 1, "Pad", 0.0, 30.0);
  vtest::print(s.port.store, s.port.list.back().source, 1, "Pad", 30.0, 48.0, false);
  s.show(0, 8);
  s.ctx.setStartMarker(8 * kBar);
  s.alone("Pad");
  s.to("front");
  // The 200th strongest pixel: how much more it has of one channel than of the other two.
  const auto most = [&](size_t channel) {
    s.d.leave();
    s.settle();
    const Image img = s.picture();
    const IRect r = s.w->print().rect();
    std::vector<int> v;
    for (int32_t y = r.y; y < r.bottom(); ++y)
      for (int32_t x = r.x; x < r.right(); ++x) {
        const uint8_t* p = img.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        v.push_back((3 * int{p[channel]} - int{p[0]} - int{p[1]} - int{p[2]}) / 2);
      }
    std::nth_element(v.begin(), v.begin() + 200, v.end(), std::greater<>{});
    return v[200];
  };
  const int past = most(0);
  // A dynamic band that pushed it down: blue.
  s.d.doubleClick(s.turn().place(500.0, 0.0));
  s.settle();
  Pumping m;
  m.band = s.w->lines().selected(), m.now = 8.0 * static_cast<double>(kBar), m.most = -14.0f, ++m.stamped;
  REQUIRE(m.band.valid());
  s.turn().setMotion(&m);
  const int pushed = most(2);
  MESSAGE("what was " << past << ", what was pushed down " << pushed);
  s.turn().setMotion(nullptr);
  CHECK(past > 20);  // (still there)
  CHECK(past < 40);  // (48 if it did not step back)
  CHECK(pushed > 8);
}

TEST_CASE("visualizer turn: from the front it is drawn in a way of its own, and looks as it does a hair beside it") {
  // (Front draws one sample a pixel and smooths its edges itself, any other pose is multisampled: terrain_front.vert.)
  const auto compare = [](Turned& s, const std::string& what) {
    CAPTURE(what);
    s.to("front");
    const Vec2 m = s.middle();
    const Vec2 there{m.x + TurnView::kSlop, m.y};  // (where it begins to turn)
    s.d.down(m);
    s.d.move(there);
    s.settle(0.1);
    REQUIRE(s.turn().pose() == turn::kFront);
    const Image front = s.picture();
    s.d.move({there.x + 0.01f, m.y});
    s.settle(0.1);
    REQUIRE(s.turn().pose() != turn::kFront);
    REQUIRE(std::fabs(s.turn().pose().yaw) < 0.01f);
    const Image beside = s.picture();
    s.d.move(there);
    s.d.up(m);
    IRect r = s.w->print().rect();
    r.h -= static_cast<int32_t>(28.0f * s.d.tree().scale());  // (without the axis: its words stand on whole pixels)
    const auto [most, mean] = apart(front, beside, r);
    // Squares of 8 x 8 px: a strip, a peak or a mark that is missing or in the wrong colour would show in some of them.
    double worst = 0.0;
    for (int32_t y = r.y; y + 8 <= r.bottom(); y += 8)
      for (int32_t x = r.x; x + 8 <= r.right(); x += 8)
        for (uint32_t k = 0; k < 3; ++k) {
          int sum = 0;
          for (int32_t i = 0; i < 64; ++i) {
            const size_t at = (static_cast<size_t>(y + i / 8) * front.width + static_cast<size_t>(x + i % 8)) * 4 + k;
            sum += int{front.rgba[at]} - int{beside.rgba[at]};
          }
          worst = std::max(worst, std::abs(sum) / 64.0);
        }
    MESSAGE(what << ": mean " << mean << ", a pixel " << most << ", a square " << worst);
    CHECK(mean > 0.0);  // (two ways indeed)
    CHECK(mean < 0.7);
    CHECK(worst < 14.0);
  };
  Turned s;
  s.many(16);
  s.show(0, 8);
  s.ctx.setStartMarker(7 * kBar);
  compare(s, "sixteen sources");
  // A dynamic band over them, then a highlight as well.
  s.d.doubleClick(s.turn().place(260.0, 0.0));
  s.settle();
  Pumping m;
  m.band = s.w->lines().selected(), m.now = 7.0 * static_cast<double>(kBar), m.most = -9.0f, ++m.stamped;
  REQUIRE(m.band.valid());
  s.d.leave();
  s.turn().setMotion(&m);
  compare(s, "a dynamic band");
  s.to("flat");
  const IRect r = s.w->print().plotRect();
  const auto at = [&](float x, float y) { return Vec2{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + y * static_cast<float>(r.h)}; };
  s.d.drag(at(0.4f, 0.35f), at(0.8f, 0.62f), 6, mod::kShift);
  s.w->readout().setVisible(false);  // (its card lies over it)
  s.ctx.setStartMarker(7 * kBar);    // (drawing it put the marker at its beginning, and what lies after now is not seen from the front)
  compare(s, "a highlight");
  s.turn().setMotion(nullptr);
}

// ---- pictures and costs -----------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer turn pictures" * doctest::test_suite("slow")) {
  const auto shoot = [](Turned& s, const std::string& name) {
    static constexpr struct {
      const char* name;
      cam3d::Pose pose;
    } kViews[] = {{"0_flat", turn::kFlat}, {"1_a", {70.0f, 66.0f}}, {"2_b", {51.0f, 48.0f}}, {"3_3d", {33.0f, 32.0f}}, {"4_front", turn::kFront}};
    for (const auto& v : kViews) {
      if (v.name[0] == '0') {
        s.to("flat");
      } else {
        if (!s.turn().on()) s.press("turned");
        s.to("turned");
        if (v.name[0] == '4') s.to("front");
        else if (v.name[0] != '3') s.turnTo(v.pose);
      }
      s.d.leave();
      s.settle(0.3);
      s.save("turn_" + name + "_" + v.name);
    }
  };
  {
    Turned s(1500, 700);
    s.song();
    s.show(6, 14);
    s.ctx.setStartMarker(13 * kBar);
    shoot(s, "eight");
  }
  {
    Turned s(1500, 700);
    s.two();
    s.show(2, 10);
    s.alone("Pad");
    shoot(s, "plain");
    (void)s.bell("Pad", 700.0, -14.0, 1.4);
    (void)s.bell("Pad", 2600.0, 8.0, 2.0);
    shoot(s, "one");
  }
  {  // The master's EQ over all of them, one band held by the pointer; then what is highlighted.
    Turned s(1500, 700);
    s.song();
    s.show(6, 14);
    s.ctx.setStartMarker(13 * kBar);
    s.to("front");
    s.d.leave();
    s.save("turn_master_none");
    s.d.doubleClick(s.turn().place(180.0, -15.0));
    s.d.doubleClick(s.turn().place(3000.0, 9.0));
    s.settle();
    s.save("turn_master_front");
    s.to("turned");
    s.d.leave();
    s.save("turn_master_3d");
    s.to("flat");
    const IRect r = s.w->print().plotRect();
    const auto at = [&](float x, float y) { return Vec2{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + y * static_cast<float>(r.h)}; };
    s.d.drag(at(0.5f, 0.35f), at(0.75f, 0.62f), 6, mod::kShift);
    s.to("turned");
    s.d.leave();
    s.save("turn_lit_3d");
  }
  {  // A dynamic band of the master's EQ over eight sources, at rest, a little, a lot: as it comes and goes with every beat.
    Turned s(1500, 700);
    s.song();
    s.show(6, 14);
    s.ctx.setStartMarker(13 * kBar);
    s.to("front");
    s.d.doubleClick(s.turn().place(260.0, 0.0));
    s.settle();
    const doc::DeviceId id = s.w->lines().selected();
    s.dynamic(s.ctx.doc()->master->id, id, -9.0);
    s.d.leave();
    Pumping m;
    m.band = id, m.now = 13.0 * static_cast<double>(kBar);
    s.turn().setMotion(&m);
    for (const auto& [name, db] : {std::pair{"0", 0.0f}, std::pair{"3", -3.0f}, std::pair{"9", -9.0f}}) {
      m.most = db, ++m.stamped;
      for (const char* view : {"turned", "front"}) {
        s.to(view);
        s.turn().wake();
        s.settle(0.1);
        s.save(std::string("turn_dynamic_") + name + (view[0] == 't' ? "_3d" : "_front"));
      }
    }
    s.turn().setMotion(nullptr);
  }
  {
    Turned s(500, 420);
    s.song();
    s.show(6, 14);
    s.ctx.setStartMarker(13 * kBar);
    s.to("turned");
    s.d.leave();
    s.save("turn_narrow_3d");
  }
  {
    Turned s(1500, 700);
    s.many(16);
    s.show(0, 8);
    s.ctx.setStartMarker(8 * kBar);
    s.to("turned");
    s.d.leave();
    s.save("turn_sixteen_3d");
    s.to("front");
    s.d.leave();
    s.save("turn_sixteen_front");
    s.ctx.setStartMarker(kBar);
    s.to("turned");
    s.d.leave();
    s.save("turn_sixteen_start");
  }
}

TEST_CASE("visualizer turn costs (perf)" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  const auto pct = [](std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
  };
  for (const int sources : {1, 16}) {
    Turned s(2560, 1440);
    s.many(sources);
    s.show(0, 15);
    s.ctx.setStartMarker(8 * kBar);
    const auto run = [&](const std::string& what, int frames, auto&& each) {
      std::vector<double> wall, cpu;
      for (int f = 0; f < frames; ++f) {
        each(f);
        const double c0 = pq::test::threadCpuUs();
        const auto t0 = Clock::now();
        s.d.advance(1.0 / 144.0);
        wall.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        cpu.push_back((pq::test::threadCpuUs() - c0) / 1000.0);
        if (f % 8 == 7) REQUIRE(s.d.render().ok());  // (takes the queued texels along)
      }
      MESSAGE(sources << " sources, " << what << ": UI thread per frame p50 " << pct(wall, 0.5) << " ms, p95 " << pct(wall, 0.95) << " ms (CPU p50 " << pct(cpu, 0.5) << " ms)");
    };
    const auto play = [&](int f) { s.transport.setPlayheadTick(static_cast<Ticks>((8.0 + f / 144.0 / 2.0) * static_cast<double>(kBar))); };
    s.settle();
    s.ctx.play();
    run("flat, playing", 576, play);
    s.ctx.togglePlay();
    s.to("turned");
    run("turned by hand", 288, [&](int f) {
      if (f == 0) s.d.down(s.middle(), PointerButton::Right);
      s.d.move({s.middle().x + 60.0f * std::sin(0.05f * static_cast<float>(f + 1)), s.middle().y + 5.0f});
      if (f == 287) s.d.up(s.middle(), PointerButton::Right);
    });
    s.to("turned");
    s.ctx.play();
    run("3D, playing", 576, play);
    s.to("front");
    run("Front, playing", 576, play);
    s.ctx.togglePlay();
  }
}

// ---- on a screen: the frames of the app's window -------------------------------------------------------------------------------

namespace {

// The stage's tree as the app's window draws it (src/app commands.cpp): frames of what is damaged, over the last one, two in flight,
// on a device of its own. (The driver's own renderer must not have drawn: textures belong to one.)
class Screen {
public:
  Screen(Turned& stage, bool validation) : s_(stage), now_(stage.d.now()) {
    GpuOptions o;
    o.validation = validation;
    auto g = GpuContext::create(o);
    REQUIRE(g.ok());
    gpu = std::move(*g);
    auto r = Renderer::create(*gpu, OffscreenTarget::kFormat, 2);
    REQUIRE(r.ok());
    renderer_ = std::move(*r);
    auto t = createSceneTextures(*renderer_, s_.d.tree().uiScale());
    REQUIRE(t.ok());
    textures_ = std::move(*t);
    res_ = paintResources(textures_);
    s_.d.tree().setResources(&res_);
    resize(s_.d.tree().width(), s_.d.tree().height());
  }
  ~Screen() {
    (void)target_->finish();
    s_.d.tree().setRoot(std::make_unique<Widget>());  // (its textures go before the device)
    s_.d.tree().setResources(nullptr);
  }
  Screen(const Screen&) = delete;
  Screen& operator=(const Screen&) = delete;

  void resize(uint32_t w, uint32_t h) {
    if (target_) REQUIRE(target_->finish().ok());
    s_.d.tree().setViewport(w, h, s_.d.tree().uiScale());
    s_.d.tree().damage().addAll();
    auto t = OffscreenTarget::create(*gpu, w, h, 2);
    REQUIRE(t.ok());
    target_ = std::move(*t);
    REQUIRE(target_->enableProfiling().ok());
  }
  struct Cost {
    double uiMs = 0.0, cpuMs = 0.0;  // the tree's update and paint, the upload and the recording
    GpuFrameStats gpu;
    bool full = false;
  };
  // One turn of the loop. False: nothing had to be drawn.
  bool frame(double dt, Cost* cost = nullptr) {
    using Clock = std::chrono::steady_clock;
    UiTree& tree = s_.d.tree();
    const auto t0 = Clock::now();
    const double c0 = pq::test::threadCpuUs();
    now_ += dt;
    tree.update(now_);
    if (!tree.needsPaint()) return false;
    if (res_.text) res_.text->beginFrame();
    if (res_.tiles) res_.tiles->beginFrame();
    dl_.reset(tree.width(), tree.height());
    IRect regions[Damage::kMaxRects];
    ClipRect rects[Damage::kMaxRects];
    int64_t area = 0;
    uint32_t n = 0;
    const bool all = tree.damage().full() || tree.damage().area() * 2 > int64_t{tree.width()} * tree.height();  // (commands.cpp kPartialMaxPercent)
    if (all) {
      tree.paint(dl_, res_, now_);
    } else {
      n = tree.damageRects(regions, area);
      for (uint32_t i = 0; i < n; ++i) rects[i] = {regions[i].x, regions[i].y, regions[i].right(), regions[i].bottom()};
      tree.paint(dl_, res_, now_, std::span<const IRect>(regions, n));
    }
    const DrawLayer layer{&dl_, kTransientLayer, 0};
    FrameDesc f;
    f.layers = {&layer, 1};
    f.full = all;
    f.damage = {rects, n};
    f.clear = kSceneClearColor;
    REQUIRE(target_->submit(*renderer_, f).ok());
    if (cost != nullptr) {
      cost->uiMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
      cost->cpuMs = (pq::test::threadCpuUs() - c0) / 1000.0;
      cost->full = all;
      const auto st = target_->lastFrameStats();
      REQUIRE(st.ok());
      cost->gpu = *st;
    }
    return true;
  }
  int run(double seconds) {
    int drawn = 0;
    for (int i = 0; i < static_cast<int>(seconds * 144.0); ++i) drawn += frame(1.0 / 144.0) ? 1 : 0;
    return drawn;
  }
  void to(const char* name) {
    s_.press(name);
    (void)run(0.8);
  }
  // Frames that something else in the application asks for.
  void idle(int frames) {
    for (int i = 0; i < frames; ++i) {
      s_.d.tree().damage().add(Rect{0.0f, 0.0f, 2.0f, 2.0f});
      REQUIRE(frame(1.0 / 144.0));
    }
  }
  double megabytes() {
    REQUIRE(target_->finish().ok());
    return static_cast<double>(gpu->memoryStats().bytes) / 1048576.0;
  }
  std::unique_ptr<GpuContext> gpu;

private:
  Turned& s_;
  std::unique_ptr<Renderer> renderer_;
  SceneTextures textures_;
  PaintResources res_;
  std::unique_ptr<OffscreenTarget> target_;
  DrawList dl_;
  double now_ = 0.0;
};

// Sixteen tracks in a window as large as the stage.
void sixteen(Turned& s) {
  s.many(16);
  s.w = &s.open({0, 0, static_cast<float>(s.d.tree().width()), static_cast<float>(s.d.tree().height())});
  s.bars(*s.w, 0, 15);
  s.ctx.setStartMarker(8 * kBar);
}

}  // namespace

TEST_CASE("visualizer turn: 3D, Front, another size, minimised and back to Flat on a screen: the validation layer has nothing to say, nothing is drawn at rest") {
  Turned s(900, 480);
  s.song();
  s.w = &s.open({0, 0, 900, 480});
  s.bars(*s.w, 6, 14);
  s.ctx.setStartMarker(13 * kBar);
  Screen v(s, true);
  if (!v.gpu->validationEnabled()) MESSAGE("the validation layer is not installed: only what is drawn is checked");
  (void)v.run(0.5);
  CHECK(v.run(1.0) == 0);
  const double flat = v.megabytes();
  double turned = 0.0;
  for (const char* view : {"turned", "front", "turned"}) {
    CAPTURE(view);
    v.to(view);
    CHECK(v.run(1.0) == 0);
    s.ctx.play();
    int drawn = 0;
    for (int i = 0; i < 60; ++i) {
      s.transport.setPlayheadTick(static_cast<Ticks>((9.0 + i / 288.0) * static_cast<double>(kBar)));
      drawn += v.run(1.0 / 143.0);
    }
    CHECK(drawn > 50);
    s.ctx.togglePlay();
    (void)v.run(0.6);
    turned = std::max(turned, v.megabytes());
  }
  v.resize(1300, 700);
  (void)v.run(0.5);
  s.d.tree().setPresented(false);
  CHECK(v.run(0.3) == 0);
  s.d.tree().setPresented(true);
  (void)v.run(0.5);
  v.resize(700, 420);
  (void)v.run(0.5);
  v.to("flat");
  CHECK(v.run(1.0) == 0);
  // Its own textures go at once, the target all terrains are drawn in when 600 frames had none (renderer_terrain.cpp kIdleFrames).
  const double landed = v.megabytes();
  v.idle(620);
  MESSAGE("video memory " << flat << " MB flat, " << turned << " MB turned, " << landed << " MB when Flat is reached, " << v.megabytes() << " MB 620 frames later");
  CHECK(turned > flat + 5.0);
  CHECK(landed < turned);
  CHECK(v.megabytes() < flat + 5.0);
  CHECK(v.gpu->validationErrorCount() == 0);
}

TEST_CASE("visualizer land: painting in 3D, its marks and a dynamic line on a screen: the validation layer has nothing to say") {
  Turned s(1100, 560);
  s.two();
  s.w = &s.open({0, 0, 1100, 560});
  s.bars(*s.w, 5, 13);
  s.ctx.setStartMarker(12 * kBar);
  Screen v(s, true);
  if (!v.gpu->validationEnabled()) MESSAGE("the validation layer is not installed: only what is painted is checked");
  (void)v.run(0.3);
  for (size_t i = 0; i < s.w->legend().items().size(); ++i)
    if (s.w->legend().items()[i].name == "Pad") {
      s.d.click(centre(s.w->legend().itemRect(i)));
      break;
    }
  if (!dynamic_cast<Toggle*>(s.w->find("marks"))->on()) s.press("marks");
  v.to("turned");
  s.press("eq-brush");
  s.brushOf(12.0, 26.0, 0.6);
  (void)v.run(0.3);
  // Over the land from side to side while the song plays, a cut and a boost; the ring, its line to the ground, the tint, the marks.
  const IRect r = s.w->print().rect();
  size_t painted = 0;
  for (const bool boost : {false, true}) {
    s.brushOf(12.0, 26.0, 0.6, boost);
    Vec2 p{static_cast<float>(r.x) + 0.35f * static_cast<float>(r.w), static_cast<float>(r.y) + (boost ? 0.55f : 0.7f) * static_cast<float>(r.h)};
    REQUIRE(s.turn().spotAt(p).has_value());
    s.ctx.play();
    s.d.move(p);
    (void)v.run(0.05);
    s.d.down(p);
    for (int i = 0; i < 72; ++i) {
      s.transport.setPlayheadTick(static_cast<Ticks>((12.0 + i / 288.0) * static_cast<double>(kBar)));
      p.x += 3.0f, p.y += 0.4f;
      s.d.move(p);
      (void)v.frame(1.0 / 144.0);
    }
    s.d.up(p);
    s.ctx.togglePlay();
    (void)v.run(0.3);
    s.brush().finish();
    CHECK(s.strokesOf("Pad").size() == ++painted);
    (void)v.run(0.5);
  }
  s.press("eq-line");
  (void)v.run(0.2);
  s.press("dynamic");
  double open = 0.0;
  for (double b = 11.5; b > 6.0 && open == 0.0; b -= 0.25)
    if (inSight(s, b * static_cast<double>(kBar), 300.0)) open = b;
  REQUIRE(open > 0.0);
  s.d.click(s.turn().onLand(open * static_cast<double>(kBar), 300.0));
  (void)v.run(0.5);
  CHECK(s.bandsOf("Pad").size() >= 3);
  for (const char* view : {"front", "turned", "flat"}) v.to(view);
  s.press("marks");
  v.to("turned");
  CHECK(v.gpu->validationErrorCount() == 0);
}

TEST_CASE("visualizer turn costs on the GPU (perf)" * doctest::test_suite("perf")) {
  const auto pct = [](std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
  };
  for (const auto& [wide, high] : {std::pair{1500u, 700u}, std::pair{2560u, 1440u}}) {
    Turned s(wide, high);
    sixteen(s);
    Screen v(s, false);
    (void)v.run(0.5);
    const double flat = v.megabytes();
    // `hz`: 0 one frame after the other (the GPU at its full clock); else as often as that display asks (it may clock down).
    const auto measure = [&](const std::string& what, double hz, bool playing, auto&& each) {
      std::vector<double> gpu, ui, cpu;
      double fragments = 0.0;
      int whole = 0, drawn = 0;
      if (playing) s.ctx.play();
      auto due = std::chrono::steady_clock::now();
      constexpr int kFrames = 288;
      for (int f = 0; f < kFrames; ++f) {
        if (playing) s.transport.setPlayheadTick(static_cast<Ticks>((8.0 + f / 144.0 / 2.0) * static_cast<double>(kBar)));
        each(f);
        Screen::Cost c;
        if (v.frame(1.0 / 144.0, &c)) {
          gpu.push_back(c.gpu.drawMs), ui.push_back(c.uiMs), cpu.push_back(c.cpuMs);
          fragments += static_cast<double>(c.gpu.fragments), whole += c.full ? 1 : 0, ++drawn;
        }
        if (hz > 0.0) {
          due += std::chrono::microseconds(static_cast<int64_t>(1e6 / hz));
          std::this_thread::sleep_until(due);
        }
      }
      if (playing) s.ctx.togglePlay();
      const double px = static_cast<double>(wide) * high;
      MESSAGE(wide << " x " << high << ", 16 sources, " << what << std::string(hz > 0.0 ? ", at 144 Hz" : ", back to back") << ": GPU p50 " << pct(gpu, 0.5) << " ms, p95 " << pct(gpu, 0.95) << "; UI thread p50 "
                   << pct(ui, 0.5) << " ms, p95 " << pct(ui, 0.95) << " (CPU p50 " << pct(cpu, 0.5) << "); " << fragments / std::max(1, drawn) / px << " fragments a pixel; " << drawn << " of " << kFrames
                   << " frames drawn, " << whole << " in full");
    };
    const auto nothing = [](int) {};
    for (const double hz : {0.0, 144.0}) {
      measure("Flat, playing", hz, true, nothing);
      v.to("turned");
      measure("3D, playing", hz, true, nothing);
      v.to("ahead");
      measure("3D, playing, Ahead", hz, true, nothing);
      v.to("ahead");
      (void)v.run(0.8);
      if (hz > 0.0) MESSAGE("video memory " << flat << " MB flat, " << v.megabytes() << " MB in 3D");
      const Vec2 m = s.middle();
      s.d.down(m, PointerButton::Right);
      measure("3D, turned by hand", hz, false, [&](int f) { s.d.move({m.x + 60.0f * std::sin(0.05f * static_cast<float>(f + 1)), m.y + 5.0f}); });
      s.d.up(m, PointerButton::Right);
      v.to("turned");
      measure("3D, at rest", hz, false, nothing);
      v.to("front");
      measure("Front, playing", hz, true, nothing);
      s.d.down(m);
      s.d.move({m.x + 24.0f, m.y});
      measure("held 6 degrees beside Front, playing", hz, true, nothing);
      s.d.move(m);
      s.d.up(m);
      v.to("front");
      (void)v.run(0.8);
      if (hz > 0.0) MESSAGE("video memory in Front " << v.megabytes() << " MB");
      v.to("flat");
      if (hz > 0.0) {
        MESSAGE("video memory just after Flat " << v.megabytes() << " MB");
        measure("Flat again, playing", hz, true, nothing);
        v.idle(620);
        MESSAGE("video memory after 620 frames of Flat " << v.megabytes() << " MB");
      }
    }
    // VS.13: Marks, of twenty strokes and a line of the master's EQ.
    s.press("eq-brush");
    (void)v.run(0.3);
    for (int i = 0; i < 20; ++i) {
      s.brushOf(9.0, 30.0, 0.6, i % 2 == 0);
      const double at = 0.3 + 0.7 * i;
      s.d.drag(s.flatAt(at * static_cast<double>(kBar), 200.0 * std::exp2(i % 5)), s.flatAt((at + 0.6) * static_cast<double>(kBar), 300.0 * std::exp2(i % 5)), 6);
      s.brush().finish();
    }
    (void)s.bellOf(s.ctx.doc()->master->id, 900.0, -9.0);
    CHECK(s.brush().strokes().size() >= 20);
    s.press("find");
    s.d.leave();
    for (const char* view : {"flat", "turned", "front"}) {
      v.to(view);
      for (const bool on : {false, true, false, true}) {
        if (dynamic_cast<Toggle*>(s.w->find("marks"))->on() != on) s.press("marks");
        s.d.leave();
        (void)v.run(0.6);
        measure(std::string(view) + ", 20 strokes and a line, Marks " + (on ? "on" : "off") + ", playing", 0.0, true, nothing);
      }
    }
    // VS.25: the EQ's plane over the land, with a dynamic band too; while the song plays, and while a stroke is painted on the land.
    Pumping pump;
    pump.band = s.bellOf(s.ctx.doc()->master->id, 6500.0, -9.0);
    pump.now = 7.0 * static_cast<double>(kBar), pump.most = -9.0f;
    s.dynamic(s.ctx.doc()->master->id, pump.band, -9.0);
    s.turn().setMotion(&pump);
    v.to("turned");
    for (const bool on : {false, true, false, true}) {
      const std::string with = std::string("3D, 20 strokes, a line and a dynamic band, EQ Plane ") + (on ? "on" : "off");
      if (dynamic_cast<Toggle*>(s.w->find("eq-plane"))->on() != on) s.press("eq-plane");
      s.d.leave();
      (void)v.run(1.0);
      measure(with + ", playing", 0.0, true, [&](int) { ++pump.stamped; });
      s.press("eq-brush");
      (void)v.run(0.6);
      const auto along = [&](int f) { return s.turn().onLand((6.0 + f / 144.0) * static_cast<double>(kBar), 500.0); };
      s.d.down(along(0));
      measure(with + ", a stroke of two bars painted", 0.0, false, [&](int f) { s.d.move(along(f)); });
      s.d.press("Escape");
      s.d.up(along(0));
      s.press("find");
      s.d.leave();
    }
    s.turn().setMotion(nullptr);
  }
}

TEST_CASE("visualizer turn: a double click of the middle button brings the land back at once from wherever it was pulled, out of the pane, too") {
  for (const uint32_t high : {420u, 900u}) {
    CAPTURE(high);
    Turned s(922, high);
    s.two();
    s.show(4, 12);
    s.to("turned");
    const Rect pane = s.turn().rect().toRect();
    const Vec2 mid{0.5f * (pane.x0 + pane.x1), 0.5f * (pane.y0 + pane.y1)};
    const auto ground = [&] {
      std::vector<Vec2> out;
      for (int f = -10; f <= 10; ++f)
        for (int t = -10; t <= 10; ++t) out.push_back(s.turn().projector()(0.1f * static_cast<float>(f), 0.0f, 0.1f * static_cast<float>(t)));
      return out;
    };
    const auto twice = [&](Vec2 p) {
      s.d.down(p, PointerButton::Middle), s.d.up(p, PointerButton::Middle);
      s.d.down(p, PointerButton::Middle, mod::kNone, 2), s.d.up(p, PointerButton::Middle, mod::kNone, 2);
      s.settle();
    };
    const std::vector<Vec2> first = ground();
    const auto isBack = [&] {
      CHECK(s.turn().mode() == TurnMode::Turned);
      CHECK(s.turn().pose() == s.home());
      const std::vector<Vec2> now = ground();
      float off = 0.0f;
      for (size_t i = 0; i < now.size(); ++i) off = std::max(off, std::hypot(now[i].x - first[i].x, now[i].y - first[i].y));
      CHECK(off < 0.6f);
    };
    // Pulled as far as it goes, eight ways: small, as it opened, and as large as it gets. (Some of it always stays in the pane, but for the
    // largest: what is kept is a third of its outline, and that has corners in which there is no land.)
    int gone = 0;
    for (const float notches : {-16.0f, 0.0f, 16.0f})
      for (int way = 0; way < 8; ++way) {
        CAPTURE(notches);
        CAPTURE(way);
        for (int k = 0; k < 8; ++k) s.d.wheel(mid, notches / 8.0f);
        const float a = static_cast<float>(way) * 0.7853982f;
        const Vec2 to{mid.x + 0.45f * (pane.x1 - pane.x0) * std::cos(a), mid.y + 0.45f * (pane.y1 - pane.y0) * std::sin(a)};
        for (int k = 0; k < 8; ++k) {
          s.d.down(mid, PointerButton::Middle), s.d.move(to), s.d.up(to, PointerButton::Middle);
          s.d.advance(0.6);  // (the next press is no double click)
        }
        int seen = 0;
        const auto& lens = s.turn().projector();
        for (int f = -200; f <= 200; ++f)
          for (int t = -200; t <= 200; ++t) {
            const Vec2 p = lens(0.005f * static_cast<float>(f), -turn::kHeight, 0.005f * static_cast<float>(t));
            seen += p.x > pane.x0 && p.x < pane.x1 && p.y > pane.y0 && p.y < pane.y1 ? 1 : 0;
          }
        if (notches <= 0.0f) CHECK(seen > 0);
        gone += seen == 0 ? 1 : 0;
        twice(mid);
        isBack();
      }
    MESSAGE(gone << " of 24 times nothing of it was left in the pane of " << high << " px");
    // And after any mixture of turning, pulling and the wheel.
    std::mt19937 rng(9);
    const auto part = [&] { return 0.02f + 0.96f * static_cast<float>(rng() % 1000) / 1000.0f; };
    const auto somewhere = [&] {
      const float x = part(), y = part();
      return Vec2{pane.x0 + (pane.x1 - pane.x0) * x, pane.y0 + (pane.y1 - pane.y0) * y};
    };
    for (int n = 0; n < 20; ++n) {
      CAPTURE(n);
      for (int k = 0; k < 6; ++k) {
        const Vec2 a = somewhere(), b = somewhere();
        if (k % 3 == 0) {
          s.d.wheel(a, rng() % 2 != 0 ? 3.0f : -3.0f);
          continue;
        }
        const PointerButton by = k % 3 == 1 ? PointerButton::Middle : PointerButton::Right;
        s.d.down(a, by), s.d.move({0.5f * (a.x + b.x), 0.5f * (a.y + b.y)}), s.d.move(b), s.d.up(b, by);
        s.d.advance(0.1);
      }
      if (s.turn().mode() != TurnMode::Turned) s.press("turned"), s.d.advance(0.05);  // (turned as far as Front or Flat, it goes back to that)
      twice(somewhere());
      isBack();
    }
  }
}
