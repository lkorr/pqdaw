// VS.13 (docs/plans/VS.md): the paint tools on the turned spectrogram, and the marks they leave in every view.
//   the land      where the pointer meets it (turn_land.h): there and back at many angles, nothing behind a ridge, held during a press
//   painting      by real dispatch: a dab and a stroke on the land are the edit they are in the flat picture; the land sinks and rises
//                 meanwhile; one undo step, Esc, Alt + drag, right click; the right button turns, the wheel zooms; a line in 3D and in Front;
//                 no brush in Front, and why
//   the marks     (eq_marks.h) where a line or a stroke acts and nowhere else, cut and boost, less over what is loud; the same in Flat
//                 and in 3D; off: not a pixel is another one; only what changed is made again; remembered with the window; a dynamic
//                 one is hollow and filled where its band worked, on a track and on the master (in a sum: test_visualizer_sum.cpp)
//   a delay       behind a Track Delay (VS.15) a stroke that is painted in 3D, its line, its mark and what fills it are at the hit that was
//                 painted over, in 3D and in Flat
//   heard         nothing one does with the mouse, the wheel or the keys in Flat, 3D and Front switches a stroke's automation off (VS.24)
// "visualizer land pictures" (slow) leaves visualizer_land_*.png in the working directory for a person to look at; "visualizer land
// costs", "eq marks perf" (perf) print what a step costs.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_brush_gain.h"
#include "../../src/views/src/visualizer/eq_marks.h"
#include "../../src/views/src/visualizer/eq_plane.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/turn_land.h"
#include "../ui/thread_cpu.h"
#include "pq/core/tap_ring.h"
#include "pq/document/paint_eq.h"
#include "pq/document/panel.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::apart;
using pq::views::vtest::centre;
using pq::views::vtest::inSight;
using pq::views::vtest::kBar;
using pq::views::vtest::ledTo;
using pq::views::vtest::Turned;

namespace {

constexpr double kC = static_cast<double>(PrintStore::kColumnTicks);
constexpr Rect kFlatPane{0, 0, 1000, 500}, kTurnedPane{30, 20, 970, 480};
const cam3d::Pose kHome = turn::home(kTurnedPane);  // where 3D opens in that pane

// A land of hills: `slices` of them, one row each.
struct Hilly {
  Land land;
  std::vector<TerrainRow> rows;
  std::vector<TerrainRowLook> looks;
  turn::Across across;
  std::array<float, kRows> h{};
  static float hill(double row, double T) {
    return static_cast<float>(0.15 + 0.35 * (1.0 + std::sin(row * 0.045 + 1.7 * T)) * (0.5 + 0.5 * std::cos(5.0 * T)));
  }
  explicit Hilly(const cam3d::Pose& p, uint32_t slices = 200, float bend = 0.0f) {
    across.bend = bend;
    for (uint32_t i = 0; i < slices; ++i) {
      TerrainRow r;
      r.T = 2.0f * static_cast<float>(i) / static_cast<float>(slices - 1) - 1.0f;
      r.slotA = r.slotB = static_cast<float>(i);
      rows.push_back(r), looks.push_back({});
      for (uint32_t k = 0; k < kRows; ++k) h[k] = hill(k + 0.5, r.T);
      land.put(i, h.data());
    }
    land.lay(rows, looks, turn::projector(p, kFlatPane, kTurnedPane), across);
  }
};

// How much bluer (below 0) or more amber (above 0) a stretch of a picture became.
double warmer(const Image& a, const Image& b, const IRect& r) {
  double sum = 0.0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x) {
      const size_t at = (static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4;
      sum += (int{b.rgba[at]} - int{a.rgba[at]}) - (int{b.rgba[at + 2]} - int{a.rgba[at + 2]});
    }
  return sum / (1.0 * r.w * r.h);
}
// How much lighter `b` is there, of 255 (a boost's mark lightens, a cut's darkens).
double lighter(const Image& a, const Image& b, const IRect& r) {
  double sum = 0.0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x) {
      const size_t at = (static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4;
      for (size_t c = 0; c < 3; ++c) sum += int{b.rgba[at + c]} - int{a.rgba[at + c]};
    }
  return sum / (3.0 * r.w * r.h);
}
// The display tap of dynamic bands, written as the engine does (band_history.h).
struct Tapped {
  std::shared_ptr<TapRing> ring = std::make_shared<TapRing>(4, 65536, 4096);
  explicit Tapped(Turned& s) {
    s.ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, vtest::kRate);
    s.ctx.setSignalTapSource([r = ring](doc::DeviceId, std::string_view path) -> std::shared_ptr<TapRing> {
      return path == doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput) ? r : nullptr;
    });
  }
  // Played from one bar to another: that much of the band's Gain.
  void play(Turned& s, doc::DeviceId band, double from, double to, float share) const {
    constexpr uint32_t kEach = 1600;
    REQUIRE(s.w->bands().following());
    std::string path = doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput);
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.w->target());
    const auto b = std::find_if(eq.bands.begin(), eq.bands.end(), [&](const doc::PaintBand& x) { return x.id == band; });
    REQUIRE(b != eq.bands.end());
    devices::SpectrumFeed* f = s.ctx.analysisFeed(b->share, path);
    REQUIRE(f != nullptr);
    bool settled = false;
    uint64_t end = f->scopeEnd(settled);
    const std::vector<float> none(kEach, 0.0f), v(kEach, share);
    std::vector<float> beat(kEach);
    const double perFrame = vtest::kBpm / 60.0 / vtest::kRate;
    for (double at = from * vtest::kBeatsPerBar; at < to * vtest::kBeatsPerBar; at += kEach * perFrame) {
      for (uint32_t i = 0; i < kEach; ++i) beat[i] = static_cast<float>(at + i * perFrame);
      const float* ch[4] = {beat.data(), none.data(), v.data(), v.data()};
      ring->write(ch, 4, kEach);
      end += kEach;
      for (int k = 0; k < 2000 && f->scopeEnd(settled) < end; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      s.d.advance(kEach / vtest::kRate);
    }
  }
};
IRect around(Vec2 p, int32_t by) { return {static_cast<int32_t>(p.x) - by, static_cast<int32_t>(p.y) - by, 2 * by, 2 * by}; }

}  // namespace

// ---- the outline ----------------------------------------------------------------------------------------------------------------

TEST_CASE("eq marks: an outline follows its shape, splits and meets again, and ends where it does") {
  constexpr double kWide = 100.0;
  // Two hills over the rows that move apart and together again, between the ticks 1000 and 9000.
  const auto hill = [](double at, double row) { return std::max(0.0, 1.0 - std::fabs(at - row) / 40.0); };
  const auto level = [&](double t, double row) {
    if (t <= 1000.0) return 0.0;
    const double apart = 90.0 * std::sin(3.14159265 * std::clamp((t - 1000.0) / 8000.0, 0.0, 1.0)), grown = std::min(1.0, (t - 1000.0) / 500.0);
    return grown * std::max(hill(250.0 - apart, row), hill(250.0 + apart, row));
  };
  std::vector<double> ticks;
  for (double t = 1000.0; t <= 9000.0; t += kWide) ticks.push_back(t);
  std::vector<OutlinePath> out;
  traceOutline(ticks, [&](double t, float* rows) {
    for (uint32_t r = 0; r < kRows; ++r) rows[r] = static_cast<float>(level(t, r + 0.5));
  }, out);
  REQUIRE_FALSE(out.empty());
  size_t points = 0;
  for (const OutlinePath& p : out) {
    points += p.size();
    for (size_t i = 0; i + 1 < p.size(); ++i) {
      if (p[i].tick == 9000.0 && p[i + 1].tick == 9000.0) continue;  // the wall at its end
      for (const double s : {0.0, 0.5}) {
        const double t = p[i].tick + (p[i + 1].tick - p[i].tick) * s, row = p[i].row + (p[i + 1].row - p[i].row) * s;
        if (t < 1600.0) continue;  // (it grows fast there)
        CAPTURE(t);
        CAPTURE(row);
        CHECK(std::fabs(level(t, row) - 0.5) < 0.05);
      }
    }
  }
  CHECK(points < 400);  // of some 480 crossings; straight parts need two
  // Both hills have their four sides in the middle, two where they are one.
  const auto sides = [&](double t) {
    int n = 0;
    for (const OutlinePath& p : out)
      for (size_t i = 0; i + 1 < p.size(); ++i) n += (p[i].tick < t) != (p[i + 1].tick < t) ? 1 : 0;
    return n;
  };
  CHECK(sides(5050.0) == 4);
  CHECK(sides(1550.0) == 2);
  CHECK(sides(8950.0) == 2);
  CHECK(sides(9050.0) == 0);
  // The same all along: straight lines.
  traceOutline(ticks, [&](double, float* rows) {
    for (uint32_t r = 0; r < kRows; ++r) rows[r] = static_cast<float>(hill(250.0, r + 0.5));
  }, out);
  REQUIRE(out.size() == 1);
  CHECK(out[0].size() == 5);
  CHECK(out[0][0].row == doctest::Approx(270.0).epsilon(0.001));
}

// ---- the land ---------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer land: the cloth over a slice falls by kFall a row from what stands out and spans the gaps") {
  constexpr int kGap = 12;           // (Land::kGap, kFall)
  constexpr float kFall = 0.02f;
  // Lines with nothing between them, noise, both ends of the axis.
  Land land;
  std::vector<TerrainRow> rows(2);
  rows[0].T = -1.0f, rows[1].T = 1.0f;
  const std::vector<TerrainRowLook> looks(2);
  const turn::Across across;
  uint32_t z = 1;
  for (int kind = 0; kind < 6; ++kind) {
    CAPTURE(kind);
    std::array<float, kRows> h{}, want{};
    for (uint32_t r = 0; r < kRows; ++r) {
      z ^= z << 13, z ^= z >> 17, z ^= z << 5;
      const float noise = static_cast<float>(z % 1000) / 1000.0f;
      h[r] = kind == 0 ? (r % 40 == 5 ? 0.9f : 0.0f) : kind == 1 ? noise : kind == 2 ? (r == 0 || r == kRows - 1 ? 1.0f : 0.0f) : kind == 3 ? (z % 23 == 0 ? noise : 0.0f) : kind == 4 ? 0.0f : 1.0f;
    }
    // By its definition, row by row.
    const auto around = [&](int r) {
      float most = 0.0f;
      for (int q = std::max(0, r - kGap); q <= std::min(static_cast<int>(kRows) - 1, r + kGap); ++q) most = std::max(most, h[static_cast<size_t>(q)]);
      return most;
    };
    for (int r = 0; r < static_cast<int>(kRows); ++r) {
      float gap = 2.0f, fall = 0.0f;
      for (int q = std::max(0, r - kGap); q <= std::min(static_cast<int>(kRows) - 1, r + kGap); ++q) gap = std::min(gap, around(q));
      for (int q = 0; q < static_cast<int>(kRows); ++q) fall = std::max(fall, h[static_cast<size_t>(q)] - kFall * static_cast<float>(std::abs(q - r)));
      want[static_cast<size_t>(r)] = std::min(fall, gap);
    }
    land.put(0, h.data());
    land.lay(rows, looks, turn::projector(kHome, kFlatPane, kTurnedPane), across);
    for (float F = -0.99f; F < 0.995f; F += 0.004f) {
      const double row = std::clamp(across.rowOf(F) - 0.5, 0.0, static_cast<double>(kRows) - 1.001);
      const auto r = static_cast<size_t>(row);
      const float is = 0.5f * (land.cloth(F, 0.0f) / turn::kHeight + 1.0f), mix = static_cast<float>(row) - static_cast<float>(r);
      CHECK(is == doctest::Approx(want[r] + mix * (want[r + 1] - want[r])).epsilon(0.002).scale(1.0));
    }
  }
}

TEST_CASE("visualizer land: on the way between a slice's two heights it is between the lands of either, and never under what is drawn") {
  constexpr uint32_t kSlices = 60;
  Hilly eased(kHome, kSlices), printed(kHome, kSlices), both(kHome, kSlices);
  const auto grass = [](uint32_t i, uint32_t r) { return Hilly::hill(r + 0.5, 2.0 * i / (kSlices - 1.0) - 1.0) + 0.14f * static_cast<float>((r * 7u + i * 13u) % 17u) / 16.0f; };
  std::array<float, kRows> a, b;
  for (uint32_t i = 0; i < kSlices; ++i) {
    for (uint32_t r = 0; r < kRows; ++r) a[r] = Hilly::hill(r + 0.5, 2.0 * i / (kSlices - 1.0) - 1.0), b[r] = grass(i, r);
    printed.land.put(i, b.data()), both.land.put(i, a.data(), b.data());
  }
  // What is live has one height.
  a.fill(0.6f);
  for (Hilly* s : {&eased, &printed, &both}) {
    s->land.putNow(a.data());
    s->rows.back().slotA = s->rows.back().slotB = static_cast<float>(kTerrainLiveSlot);
  }
  const turn::Lens v = turn::projector(kHome, kFlatPane, kTurnedPane);
  for (Hilly* s : {&eased, &printed}) s->land.lay(s->rows, s->looks, v, s->across);
  uint64_t stamp = both.land.stamp();
  for (const float way : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
    CAPTURE(way);
    both.land.lay(both.rows, both.looks, v, both.across, way);
    CHECK(both.land.stamp() != stamp);
    stamp = both.land.stamp();
    both.land.lay(both.rows, both.looks, v, both.across, way);
    CHECK(both.land.stamp() == stamp);
    int hidden = 0;
    for (uint32_t i = 0; i < kSlices; i += 3)
      for (uint32_t r = 2; r < kRows - 2; r += 5) {
        const float F = both.across.at(r + 0.5), T = both.rows[i].T, is = both.land.cloth(F, T), e = eased.land.cloth(F, T), p = printed.land.cloth(F, T);
        CHECK(is == doctest::Approx(e + (p - e) * way).epsilon(1e-4).scale(1.0));
        const float drawn = i + 1 == kSlices ? 0.6f : Hilly::hill(r + 0.5, 2.0 * i / (kSlices - 1.0) - 1.0) * (1.0f - way) + grass(i, r) * way;
        CHECK(is >= (2.0f * drawn - 1.0f) * turn::kHeight - 1e-4f);
        const Land::Place at{F, is, T};
        hidden += both.land.seen(at) ? 0 : 1;
        if (way == 0.0f) CHECK(both.land.seen(at) == eased.land.seen(at));
        if (way == 1.0f) CHECK(both.land.seen(at) == printed.land.seen(at));
      }
    CHECK(hidden > 0);
  }
}

TEST_CASE("visualizer land: the pointer meets the first surface, at every angle") {
  for (const float bend : {0.0f, 0.6f, 1.0f})
    for (const cam3d::Pose& p : {kHome, cam3d::Pose{60.0f, 55.0f}, cam3d::Pose{-35.0f, 25.0f}, cam3d::Pose{88.0f, 88.0f}, cam3d::Pose{12.0f, 12.0f, 0.0f, 1.8f, 0.1f, -0.2f}}) {
      CAPTURE(p.yaw); CAPTURE(p.pitch); CAPTURE(bend);
      const Hilly s(p, 200, bend);
      const turn::Lens v = turn::projector(p, kFlatPane, kTurnedPane);
      int seen = 0, hidden = 0, grazed = 0;
      for (float F = -0.95f; F < 0.96f; F += 0.1f)
        for (float T = -0.95f; T < 0.96f; T += 0.1f) {
          const Land::Place at{F, s.land.cloth(F, T), T};
          CHECK(at.H == doctest::Approx((2.0f * Hilly::hill(s.across.rowOf(F), T) - 1.0f) * turn::kHeight).epsilon(0.01).scale(1.0));
          const auto met = s.land.under(v(at.F, at.H, at.T));
          REQUIRE(met.has_value());
          // On the land; or on a cut through it, where the box ends.
          if (std::fabs(met->F) < 0.999f && std::fabs(met->T) < 0.999f) CHECK(met->H == doctest::Approx(s.land.cloth(met->F, met->T)).epsilon(0.002).scale(1.0));
          else CHECK(met->H < s.land.cloth(met->F, met->T) + 0.002f);
          if (s.land.seen(at)) {
            ++seen;
            // (a line of sight that just grazes a crest may meet that instead)
            if (std::hypot(met->F - F, met->T - T) >= 0.05f) ++grazed;
          } else {
            ++hidden;
            CHECK(v.depth(met->F, met->H, met->T) > v.depth(at.F, at.H, at.T));  // a ridge before it
          }
        }
      CHECK(seen > 60);
      CHECK(grazed * 12 < seen);
      if (p.pitch < 30.0f) CHECK(hidden > 10);
    }
  const Hilly s(kHome);
  CHECK_FALSE(s.land.under({2.0f, 2.0f}).has_value());  // beside it
}

TEST_CASE("visualizer land: from its start on a straight way over it is a straight one, at an even speed, whatever the land does there") {
  for (const cam3d::Pose& p : {kHome, cam3d::Pose{60.0f, 55.0f}, cam3d::Pose{-35.0f, 25.0f}, cam3d::Pose{33.0f, 4.0f}, cam3d::Pose{20.0f, 0.0f}, cam3d::Pose{12.0f, 12.0f, 0.0f, 1.8f, 0.1f, -0.2f}}) {
    CAPTURE(p.yaw); CAPTURE(p.pitch);
    Hilly s(p);
    const turn::Lens v = turn::projector(p, kFlatPane, kTurnedPane);
    int ways = 0;
    double most = 0.0;  // of the box, in a pixel
    for (float x = 100.0f; x < 900.0f; x += 90.0f)
      for (float y = 60.0f; y < 460.0f; y += 20.0f) {
        const auto from = s.land.under({x, y});
        if (!from) continue;
        const Land::Place start = s.land.led({x, y}, *from);
        CHECK(std::hypot(start.F - from->F, start.T - from->T) < 1e-3f);
        for (int way = 0; way < 8; ++way) {
          const Vec2 to{std::cos(0.7853982f * static_cast<float>(way)), std::sin(0.7853982f * static_cast<float>(way))};
          std::vector<Land::Place> at{start};
          for (int i = 1; i <= 100; ++i) {
            const Land::Place q = s.land.led({x + static_cast<float>(i) * to.x, y + static_cast<float>(i) * to.y}, *from);
            CHECK(std::fabs(q.F) <= 1.0f); CHECK(std::fabs(q.T) <= 1.0f);
            if (std::fabs(q.F) == 1.0f || std::fabs(q.T) == 1.0f) break;  // (along the edge from there on)
            most = std::max(most, static_cast<double>(std::hypot(q.F - at.back().F, q.T - at.back().T)));
            at.push_back(q);
          }
          if (at.size() < 20) continue;
          ++ways;
          const float dF = at.back().F - start.F, dT = at.back().T - start.T, length = std::hypot(dF, dT);
          float off = 0.0f;
          for (const Land::Place& q : at) off = std::max(off, std::fabs((q.F - start.F) * dT - (q.T - start.T) * dF) / length);
          CHECK(off < 2e-3f);
        }
      }
    CHECK(ways > 100);
    CHECK(most < 0.02);
    // The land sinks away and runs on: it is where it was.
    const auto from = s.land.under(v(0.2f, s.land.cloth(0.2f, 0.3f), 0.3f));
    REQUIRE(from.has_value());
    const Land::Place before = s.land.led({500.0f, 250.0f}, *from);
    std::array<float, kRows> low{};
    for (uint32_t i = 0; i < 200; ++i) s.land.put(i, low.data());
    s.land.lay(s.rows, s.looks, v, s.across);
    const Land::Place after = s.land.led({500.0f, 250.0f}, *from);
    CHECK(after.F == before.F); CHECK(after.T == before.T);
  }
}

TEST_CASE("visualizer land: a way that goes on beyond the land, the window and the plane's horizon stops at the edges and never turns over") {
  for (const float zoom : {1.0f, 0.6f, 0.3f})
    for (const cam3d::Pose& q : {kHome, cam3d::Pose{60.0f, 55.0f}, cam3d::Pose{-35.0f, 25.0f}, cam3d::Pose{20.0f, 0.0f}, cam3d::Pose{90.0f, 25.0f}, cam3d::Pose{80.0f, 25.0f, 0.0f, 1.0f, 0.0f, -1.5f}}) {
      cam3d::Pose p = q;
      p.zoom = zoom;
      CAPTURE(p.yaw); CAPTURE(p.pitch); CAPTURE(zoom);
      const Hilly s(p);
      const turn::Lens v = turn::projector(p, kFlatPane, kTurnedPane);
      double back = 0.0;  // the most it came back
      for (const float H : {-turn::kHeight, 0.0f, turn::kHeight}) {
        const Land::Place from{0.1f, H, 0.2f};
        const Vec2 start = v(from.F, from.H, from.T);
        for (int way = 0; way < 24; ++way) {
          const Vec2 to{std::cos(0.2617994f * static_cast<float>(way)), std::sin(0.2617994f * static_cast<float>(way))};
          Land::Place far = from;
          for (float i = 4.0f; i < 4000.0f; i += 4.0f) {
            const Land::Place at = s.land.led({start.x + i * to.x, start.y + i * to.y}, from);
            // (both only ever go away from where it started)
            back = std::max({back, static_cast<double>(std::fabs(far.F - from.F) - std::fabs(at.F - from.F)), static_cast<double>(std::fabs(far.T - from.T) - std::fabs(at.T - from.T))});
            far = at;
          }
        }
      }
      CHECK(back < 1e-3);
    }
}

TEST_CASE("visualizer land: a cloth over the blades: a pointer that goes over a chord does not fall between its notes") {
  Hilly s(kHome);
  std::array<float, kRows> blades{};
  for (uint32_t r = 100; r < 380; r += 15) blades[r] = 0.7f, blades[r + 1] = 0.6f;
  for (uint32_t i = 0; i < 200; ++i) s.land.put(i, blades.data());
  const auto F = [&](double row) { return s.across.at(row); };
  CHECK(s.land.cloth(F(110.0), 0.0f) > 0.0f);
  CHECK(s.land.cloth(F(100.5), 0.0f) == doctest::Approx((2.0f * 0.7f - 1.0f) * turn::kHeight));
  CHECK(s.land.cloth(F(20.0), 0.0f) == doctest::Approx(-turn::kHeight));  // the open ground is where it is
  const turn::Lens v = turn::projector(kHome, kFlatPane, kTurnedPane);
  const Vec2 a = v(F(120.0), s.land.cloth(F(120.0), 0.2f), 0.2f), b = v(F(380.0), s.land.cloth(F(380.0), 0.2f), 0.2f);
  std::optional<Land::Place> was;
  for (int i = 0; i <= 200; ++i) {
    const float k = static_cast<float>(i) / 200.0f;
    const auto at = s.land.under({a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k});
    REQUIRE(at.has_value());
    CHECK(at->H > 0.0f);
    if (was) CHECK(std::hypot(at->F - was->F, at->T - was->T) < 0.13f);
    was = at;
  }
}

TEST_CASE("visualizer land: open ground that is seen beside a loud note is met where it is seen") {
  Hilly s(kHome);
  std::array<float, kRows> note{};
  for (uint32_t r = 198; r < 203; ++r) note[r] = 0.9f;
  for (uint32_t i = 0; i < 200; ++i) s.land.put(i, note.data());
  const turn::Lens v = turn::projector(kHome, kFlatPane, kTurnedPane);
  int seen = 0;
  float off = 0.0f;
  for (double row = 120.0; row < 290.0; row += 5.0)
    for (float T = -0.6f; T < 0.7f; T += 0.2f) {
      const Land::Place at{s.across.at(row), -turn::kHeight, T};
      if (std::fabs(row - 200.0) < 8.0 || !s.land.seen(at)) continue;
      ++seen;
      const auto met = s.land.under(v(at.F, at.H, at.T));
      REQUIRE(met.has_value());
      off = std::max(off, std::hypot(met->F - at.F, met->T - at.T));
    }
  CHECK(seen > 60);
  CHECK(off < 0.02f);
}

// ---- painting -----------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer land: a dab and a stroke on the land are the edits they are in the flat picture") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(9.0, 34.0, 0.6);
  // A way that begins where nothing stands before the land.
  std::array<std::pair<double, double>, 4> way{};
  s.to("turned");
  bool found = false;
  for (double bar = 11.0; bar > 6.0 && !found; bar -= 0.25)
    for (double hz = 150.0; hz < 5000.0 && !found; hz *= 1.02) {
      way = {{{bar - 0.8, hz}, {bar - 0.5, hz * 1.08}, {bar - 0.2, hz * 1.2}, {bar, hz * 1.12}}};
      found = inSight(s, way[0].first * static_cast<double>(kBar), way[0].second);
    }
  REQUIRE(found);
  const auto stroke = [&](auto&& at, size_t points) {
    s.d.move(at(way[0]));
    s.d.down(at(way[0]));
    for (size_t i = 1; i < points; ++i) s.d.move(at(way[i]));
    s.d.up(at(way[points - 1]));
    s.landed();
  };
  const auto flat = [&](const std::pair<double, double>& p) { return s.flatAt(p.first * static_cast<double>(kBar), p.second); };
  for (const size_t points : {size_t{1}, way.size()}) {
    CAPTURE(points);
    s.to("flat");
    const size_t steps = s.steps();
    stroke(flat, points);
    CHECK(s.steps() == steps + 1);
    const std::vector<doc::PaintedStroke> want = s.strokesOf("Pad");
    REQUIRE(want.size() == 1);
    REQUIRE(s.ctx.store().undo());
    s.to("turned");
    REQUIRE(s.w->tools().mode() == PlotMode::EqBrush);
    std::array<Vec2, 4> px;
    px[0] = s.turn().onLand(way[0].first * static_cast<double>(kBar), way[0].second);
    for (size_t i = 1; i < points; ++i) px[i] = ledTo(s, px[0], way[i].first * static_cast<double>(kBar), way[i].second);
    stroke([&](const std::pair<double, double>& p) { return px[static_cast<size_t>(std::find(way.begin(), way.end(), p) - way.begin())]; }, points);
    CHECK(s.steps() == steps + 1);
    const std::vector<doc::PaintedStroke> got = s.strokesOf("Pad");
    REQUIRE(got.size() == 1);
    CHECK(got[0].from == doctest::Approx(static_cast<double>(want[0].from)).epsilon(0.003));
    CHECK(got[0].to == doctest::Approx(static_cast<double>(want[0].to)).epsilon(0.003));
    CHECK(got[0].db() == doctest::Approx(want[0].db()).epsilon(0.03));
    REQUIRE(got[0].parts.size() == want[0].parts.size());
    for (size_t i = 0; i < got[0].parts.size(); ++i) CHECK(got[0].parts[i].hz == doctest::Approx(want[0].parts[i].hz).epsilon(0.03));
    REQUIRE(s.ctx.store().undo());
    CHECK(s.strokesOf("Pad").empty());
  }
}

TEST_CASE("VS.16 visualizer land: every pass adds there too, and the box at the pointer says how much is painted") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(1.0, 34.0, 1.0);
  s.to("turned");
  double tick = 0.0, hz = 0.0;
  for (double bar = 11.0; bar > 6.0 && tick == 0.0; bar -= 0.25)
    for (double f = 300.0; f < 3000.0 && tick == 0.0; f *= 1.02)
      if (const double t = bar * static_cast<double>(kBar); inSight(s, t, f) && inSight(s, t - 0.5 * kBar, f)) tick = t, hz = f;
  REQUIRE(tick > 0.0);
  const auto says = [](std::span<const PointerLine> lines) {
    std::string out;
    for (const PointerLine& l : lines)
      if (l.text.find("painted") != std::string::npos) out += l.text;
    return out;
  };
  const Vec2 at = s.turn().onLand(tick, hz);
  s.d.move(at);
  CHECK(says(s.turn().pointerLines()).empty());
  // Three dabs, each its undo step: one stroke, stronger each time.
  const size_t steps = s.steps();
  for (int i = 1; i <= 3; ++i) {
    s.d.click(s.turn().onLand(tick, hz));
    s.landed();
    CHECK(s.steps() == steps + static_cast<size_t>(i));
    const std::vector<doc::PaintedStroke> is = s.strokesOf("Pad");
    REQUIRE(is.size() == 1);
    CHECK(is[0].db() == doctest::Approx(-static_cast<double>(i)).epsilon(0.08));  // (the land sinks under it: not quite the same place)
  }
  s.settle();
  s.d.move(s.turn().onLand(tick, hz));
  const std::string land = says(s.turn().pointerLines());
  CHECK(land.find(" dB painted") != std::string::npos);
  s.to("flat");
  s.d.move(s.flatAt(tick, hz));
  const std::string flat = says(s.w->print().pointerLines());
  CHECK(flat.starts_with("\xE2\x88\x92"));
  const auto db = [](const std::string& t) { return t.size() > 3 ? std::strtod(t.c_str() + 3, nullptr) : 0.0; };  // (after the minus sign)
  CHECK(db(land) == doctest::Approx(db(flat)).epsilon(0.06));
  CHECK(db(flat) > 2.6);
}

TEST_CASE("VS.16 visualizer land: while it paints the box says what is painted there, more with every pass; not over the brush") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(1.0, 24.0, 0.5);  // (its middle is flat: of one that is soft up to there the box may say 3.9 after four passes, for a place between two of the mask's)
  s.to("turned");
  double tick = 0.0, hz = 0.0;
  for (double bar = 11.0; bar > 6.0 && tick == 0.0; bar -= 0.25)
    for (double f = 300.0; f < 3000.0 && tick == 0.0; f *= 1.02)
      if (const double t = bar * static_cast<double>(kBar); inSight(s, t, f) && inSight(s, t - 0.5 * kBar, f)) tick = t, hz = f;
  REQUIRE(tick > 0.0);
  const auto box = [&] {
    std::string out;
    for (const PointerLine& l : s.turn().pointerLines()) out += (out.empty() ? "" : "|") + l.text;
    return out;
  };
  const Vec2 p = s.turn().onLand(tick, hz), aside = s.turn().onLand(tick - 1.5 * kBar, hz);
  s.d.move(p);
  s.d.down(p);
  CHECK(box() == "\xE2\x88\x92" "1.0 dB");
  for (int pass = 2; pass <= 4; ++pass) {
    for (int i = 1; i <= 12; ++i) s.d.move({p.x + (aside.x - p.x) * static_cast<float>(i) / 12.0f, p.y + (aside.y - p.y) * static_cast<float>(i) / 12.0f});
    for (int i = 11; i >= 0; --i) s.d.move({p.x + (aside.x - p.x) * static_cast<float>(i) / 12.0f, p.y + (aside.y - p.y) * static_cast<float>(i) / 12.0f});
    CHECK(box() == "\xE2\x88\x92" + std::to_string(pass) + ".0 dB");
  }
  // A frame does not take it away; Esc does.
  s.settle(0.1);
  CHECK(box() == "\xE2\x88\x92" "4.0 dB");
  s.d.press("Escape");
  s.d.up(p);
  s.settle(0.1);
  CHECK(box().find("painted") == std::string::npos);
  CHECK(s.strokesOf("Pad").empty());
}

TEST_CASE("visualizer land: it sinks and rises while one paints, and a pointer that is held still stays where it is") {
  for (const bool boost : {false, true}) {
    CAPTURE(boost);
    Turned s;
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    s.alone("Pad");
    s.to("turned");
    s.hold(PlotMode::EqBrush);
    s.brushOf(12.0, 40.0, 1.0, boost);
    s.settle();  // (VS.25: with a tool in hand the land makes room for the plane)
    // Where the Pad sounds, and nothing stands before it.
    double tick = 0.0, hz = 0.0;
    for (double b = 11.5; b > 6.0 && tick == 0.0; b -= 0.25)
      for (double f = 300.0; f < 3000.0 && tick == 0.0; f *= 1.02)
        if (const double t = b * static_cast<double>(kBar); inSight(s, t, f) && s.turn().ground().cloth(s.turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(f)))), static_cast<float>(2.0 * (b - 4.0) / 8.0 - 1.0)) > 0.0f) tick = t, hz = f;
    REQUIRE(tick > 0.0);
    const Vec2 p = s.turn().onLand(tick, hz);
    const float x0 = p.x, y0 = p.y;
    const double met = s.turn().spotAt(p)->tick;
    const doc::Snapshot before = s.ctx.doc();
    s.d.move(p);
    s.d.down(p);
    s.settle(0.1);
    CHECK(s.ctx.doc() == before);  // (nothing is written before it is let go)
    const float painted = s.turn().onLand(tick, hz).y;
    if (boost) CHECK(painted < y0 - 4.0f);
    else CHECK(painted > y0 + 4.0f);
    for (int i = 0; i < 60; ++i) s.d.move({x0 + (i % 2 == 0 ? 0.25f : 0.0f), y0});
    s.d.up(p);
    s.landed();
    s.settle(0.1);
    const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
    REQUIRE(k.size() == 1);
    // As long as the brush is wide: it did not creep.
    const double wide = 2.0 * 40.0 * 8.0 * static_cast<double>(kBar) / s.w->print().plotRect().w;
    CHECK(static_cast<double>(k[0].to - k[0].from) == doctest::Approx(wide).epsilon(0.05));
    CHECK(0.5 * static_cast<double>(k[0].to + k[0].from) == doctest::Approx(met).epsilon(0.003));
    const float there = s.turn().onLand(tick, hz).y;  // the edit is what was shown
    CHECK(there == doctest::Approx(painted).epsilon(0.01));
    REQUIRE(s.ctx.store().undo());
    s.settle(0.1);
    CHECK(s.turn().onLand(tick, hz).y == doctest::Approx(y0).epsilon(0.002));
  }
}

// The song plays at 120 BPM, two bars a second.
struct Playing : Turned {
  double at = 12.0;  // bars
  Playing() : Turned(1500, 700) {}
  void frames(int n) {
    for (int i = 0; i < n; ++i) {
      at += 1.0 / 120.0;
      transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kBar)));
      d.advance(1.0 / 60.0);
      if (i % 4 == 0) REQUIRE(d.render().ok());
    }
  }
  void start(PlotMode tool) {
    two();
    show(4, 12);
    ctx.setStartMarker(12 * kBar);
    alone("Pad");
    to("turned");
    w->tools().setMode(tool);
    transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kBar)));
    ctx.play();
    frames(60);
  }
  // Where nothing stands before the land, within the bars before now.
  std::pair<double, double> open() {
    for (double b = at - 1.5; b > at - 6.0; b -= 0.1)
      for (double f = 300.0; f < 3000.0; f *= 1.03)
        if (inSight(*this, b * static_cast<double>(kBar), f)) return {b, f};
    return {};
  }
};

// What the bands of the Pad's EQ do at a moment, dB at `hz`.
double heardAt(const Playing& s, double bar, double hz) {
  double db = 0.0;
  const doc::Snapshot p = s.ctx.doc();
  const auto e = doc::paintEq(*p, s.w->target());
  if (!e) return 0.0;
  for (const doc::PaintBand& b : e->bands) db += doc::bellDb(b.frequency.at(bar * static_cast<double>(kBar)), b.q.at(bar * static_cast<double>(kBar)), b.gain.at(bar * static_cast<double>(kBar)), hz);
  return db;
}

// VS.23: the land runs on under a brush: a stroke is where the pointer was over the song at each moment, also while it is still.
TEST_CASE("visualizer land: while the song plays, the land runs on under a stroke") {
  for (const char* what : {"plays on", "the loop goes round", "is stopped", "up through the frequencies"}) {
    CAPTURE(what);
    const std::string w = what;
    Playing s;
    s.start(PlotMode::EqBrush);
    s.brushOf(12.0, 20.0, 0.5);
    const auto [bar, hz] = s.open();
    REQUIRE(bar > 0.0);
    const Vec2 p = s.turn().onLand(bar * static_cast<double>(kBar), hz), q = w[0] == 'u' ? ledTo(s, p, bar * static_cast<double>(kBar), hz * 1.5) : p;
    const size_t steps = s.steps();
    s.d.move(p);
    s.d.down(p);
    const double pressed = s.turn().window().now;
    int still = 0;
    double passed = 0.0;  // bars before the jump
    for (int i = 0; i < 60; ++i) {
      if (i == 30 && w == "the loop goes round") s.at -= 4.0;
      if (i == 30 && w == "is stopped") s.ctx.togglePlay();
      const double was = s.turn().window().now;
      s.frames(1);
      still += s.turn().window().now == was ? 1 : 0;
      if (i == 29) passed = (s.turn().window().now - pressed) / static_cast<double>(kBar);
      if (w[0] == 'u') s.d.move({p.x + (q.x - p.x) * static_cast<float>(i) / 59.0f, p.y + (q.y - p.y) * static_cast<float>(i) / 59.0f});
    }
    CHECK(passed == doctest::Approx(0.25).epsilon(0.03));
    s.d.up(q);
    CHECK(still <= (w == "is stopped" ? 30 : 0));  // (stopped, it stands where the song will begin)
    s.landed();
    REQUIRE(s.strokesOf("Pad").size() >= 1);
    CHECK(s.steps() == steps + 1);
    const double wide = 2.0 * 20.0 * 8.0 / s.w->print().plotRect().w;
    if (w == "plays on" || w[0] == 'u') {
      const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
      REQUIRE(k.size() == 1);
      CHECK(static_cast<double>(k[0].from) / static_cast<double>(kBar) == doctest::Approx(bar - 0.5 * wide).epsilon(0.004));
      CHECK(static_cast<double>(k[0].to) / static_cast<double>(kBar) == doctest::Approx(bar + 0.5 + 0.5 * wide).epsilon(0.004));
      if (w == "plays on") {
        for (const double b : {0.0, 0.2, 0.4, 0.5}) CHECK(std::fabs(heardAt(s, bar + b, hz)) > 9.0);
      } else {
        CHECK(std::fabs(heardAt(s, bar + 0.02, hz)) > 6.0);
        CHECK(std::fabs(heardAt(s, bar + 0.02, hz * 1.5)) < 0.6 * std::fabs(heardAt(s, bar + 0.48, hz * 1.5)));
      }
    } else {
      CHECK(std::fabs(heardAt(s, bar + 0.12, hz)) > 9.0);  // what was painted before
      CHECK(std::fabs(heardAt(s, bar + 0.25 + 0.5 * wide + 0.1, hz)) < 0.3);
      for (double b = bar - 3.2; b < bar - 0.5 * wide - 0.05; b += 0.1) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);  // nothing on the way
      if (w == "the loop goes round") CHECK(std::fabs(heardAt(s, bar - 4.0 + 0.45, hz)) > 6.0);  // where it went on
    }
    s.settle(1.0);
    CHECK(s.turn().window().now == doctest::Approx(static_cast<double>(s.ctx.playing() ? s.ctx.transport().playhead().tick : s.ctx.startMarker())));
    REQUIRE(s.ctx.store().undo());
    CHECK(s.strokesOf("Pad").empty());
  }
}

TEST_CASE("VS.16 visualizer land: the number beside the brush is there with every look of the marks, with Lines and with none, in Flat and in 3D") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(1.0, 24.0, 1.0);
  s.to("turned");
  double tick = 0.0, hz = 0.0;
  for (double bar = 11.0; bar > 6.0 && tick == 0.0; bar -= 0.25)
    for (double f = 300.0; f < 3000.0 && tick == 0.0; f *= 1.02)
      if (const double t = bar * static_cast<double>(kBar); inSight(s, t, f) && inSight(s, t - 0.5 * kBar, f)) tick = t, hz = f;
  REQUIRE(tick > 0.0);
  const std::string minus = "\xE2\x88\x92";
  for (const bool painted : {false, true})  // nothing there; over a stroke of 1 dB
    for (const char* view : {"flat", "turned"}) {
      s.to(view);
      const bool flat = std::string_view(view) == "flat";
      const auto box = [&] {
        std::string out;
        for (const PointerLine& l : flat ? s.w->print().pointerLines() : s.turn().pointerLines()) out += (out.empty() ? "" : "|") + l.text;
        return out;
      };
      const auto at = [&](double t) { return flat ? s.flatAt(t, hz) : s.turn().onLand(t, hz); };
      if (painted && flat) {
        s.d.drag(at(tick - 1.0 * kBar), at(tick + 1.0 * kBar), 12);
        s.landed();
        REQUIRE(s.strokesOf("Pad").size() == 1);
      }
      for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline, MarkLook::Contours, MarkLook::Off})
        for (const bool lines : {false, true}) {
          CAPTURE(painted);
          CAPTURE(std::string(view));
          CAPTURE(static_cast<int>(look));
          CAPTURE(lines);
          s.w->setMarkLines(lines);
          s.w->setMarks(look);
          s.settle();
          const Vec2 p = at(tick), aside = at(tick - 1.5 * kBar);
          s.d.move(p);
          CHECK((box().find("dB painted") != std::string::npos) == painted);
          s.d.down(p);
          CHECK(box() == minus + (painted ? "2.0 dB" : "1.0 dB"));
          for (int i = 1; i <= 24; ++i) {
            const float way = static_cast<float>(i <= 12 ? i : 24 - i) / 12.0f;
            s.d.move({p.x + (aside.x - p.x) * way, p.y + (aside.y - p.y) * way});
          }
          CHECK(box() == minus + (painted ? "3.0 dB" : "2.0 dB"));
          s.d.press("Escape");
          s.d.up(p);
          CHECK(s.strokesOf("Pad").size() == (painted ? 1u : 0u));
        }
    }
}

// Where a loop begins again near the song's start, what lies under the hand then is land from before it. Nothing is painted on that, and
// not at the start instead.
TEST_CASE("VS.16 visualizer land: a loop begins again under a brush over land from before the song's start: nothing is painted at the start") {
  Playing s;
  s.start(PlotMode::EqBrush);
  s.brushOf(12.0, 20.0, 0.5);
  const auto [bar, hz] = s.open();
  REQUIRE(bar > 0.0);
  const Vec2 p = s.turn().onLand(bar * static_cast<double>(kBar), hz);
  const size_t steps = s.steps();
  s.d.move(p);
  s.d.down(p);
  const double behind = s.turn().window().now - bar * static_cast<double>(kBar);  // (the hand is still, the land goes by)
  s.frames(20);
  s.at = 0.1;
  s.frames(60);
  REQUIRE(s.turn().window().now - behind < -0.5 * static_cast<double>(kBar));
  s.d.up(p);
  s.landed();
  CHECK(s.steps() == steps + 1);
  CHECK(std::fabs(heardAt(s, bar + 0.05, hz)) > 9.0);
  for (double b = 0.0; b < bar - 1.0; b += 0.05) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);
  // Nothing can be put down there.
  s.at = 0.1;
  s.frames(60);
  REQUIRE_FALSE(s.turn().spotAt(p).has_value());
  s.d.down(p);
  s.d.move({p.x + 4.0f, p.y});
  s.d.up({p.x + 4.0f, p.y});
  s.landed();
  CHECK(s.steps() == steps + 1);
}

// VS.25: the plane has no time of its own. Its lines are those of the land, a rib stays on its bar while it runs away, a line is worked out once,
// and what a hand paints is in both in the same frame.
TEST_CASE("visualizer land: while the song plays, the plane over it runs with it, and a stroke is in both at once") {
  Playing s;
  s.start(PlotMode::EqBrush);
  s.brushOf(12.0, 20.0, 0.5);
  s.frames(30);
  const EqPlane& plane = s.turn().eqPlane();
  REQUIRE(s.turn().stand().there == 1.0f);
  EqMarks& marks = const_cast<PrintPicture&>(s.w->print().picture()).marking();
  const auto [bar, hz] = s.open();
  REQUIRE(bar > 0.0);
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz)));
  const uint32_t cell = row * EqPlane::kCells / kRows;
  const double each = plane.frame().each, half = 0.5 * static_cast<double>(kBar);
  const auto frame = [&] {
    s.at += 1.0 / 120.0;
    s.transport.setPlayheadTick(static_cast<Ticks>(s.at * static_cast<double>(kBar)));
    s.d.advance(1.0 / 60.0);
    REQUIRE(s.d.render().ok());
  };
  size_t ribs = 0, late = 0, under = 0;
  const auto check = [&] {
    const auto& box = s.turn().window();
    CHECK(plane.frame().t0 == box.t0);
    CHECK(plane.frame().t1 == box.t1);
    for (const TerrainRow& r : plane.ribs()) {  // it stands on a half bar, and is made of what lies on either side of it: of lines that are known, or now's
      const double tick = box.t0 + 0.5 * (static_cast<double>(r.T) + 1.0) * (box.t1 - box.t0);
      CHECK(std::fabs(tick / half - std::round(tick / half)) * half < 0.01 * each);
      const auto sliceIn = [&](float slot) {
        int64_t n = plane.frame().parts.front().first;
        while (n <= plane.frame().parts.back().last && static_cast<float>(n % kTerrainSlots) != slot) ++n;
        return n;
      };
      const int64_t n = sliceIn(r.slotA);
      REQUIRE(n <= plane.frame().parts.back().last);
      if (r.slotB == static_cast<float>(kTerrainSlots)) {
        CHECK(n == plane.frame().parts.back().last);
        CHECK(r.mix * (box.now - (static_cast<double>(n) + 0.5) * each) == doctest::Approx(tick - (static_cast<double>(n) + 0.5) * each).epsilon(0.02).scale(each));
        ++late;
        continue;
      }
      if (r.mix > 0.0f) {
        CHECK(sliceIn(r.slotB) == n + 1);
        CHECK(n + 1 <= plane.frame().parts.back().last);
      }
      CHECK((static_cast<double>(n) + 0.5 + static_cast<double>(r.mix)) * each == doctest::Approx(tick).epsilon(0.02 * each / tick));
      ++ribs;
    }
    for (int64_t n = plane.frame().parts.front().first; n <= plane.frame().parts.back().last; ++n) {
      const std::span<const float> db = plane.at(n);
      if (db.empty()) continue;
      const float mark = marks.at((static_cast<double>(n) + 0.5) * each, row);
      if (mark > 0.6f) {
        CHECK(std::fabs(db[cell]) > 5.0f);
        ++under;
      }
      if (mark == 0.0f && marks.at((static_cast<double>(n) - 0.5) * each, row) == 0.0f && marks.at((static_cast<double>(n) + 1.5) * each, row) == 0.0f) CHECK(std::fabs(db[cell]) < 0.5f);
    }
  };
  // Nothing in hand's way: a line a slice, nothing anew.
  const Terrain& t = s.turn().terrain();
  uint64_t was = t.sheetsUploaded();
  for (int i = 0; i < 60; ++i) frame(), check();
  const double slices = 0.5 * static_cast<double>(kBar) / each;
  CHECK(static_cast<double>(t.sheetsUploaded() - was) <= slices + 2.0);
  CHECK(under == 0);
  // The brush held still for half a bar: no frame sends more than what lies under it and what has just been played.
  const Vec2 p = s.turn().onLand(bar * static_cast<double>(kBar), hz);
  const double wide = 2.0 * 20.0 * 8.0 / s.w->print().plotRect().w * static_cast<double>(kBar) / each;
  s.d.move(p);
  s.d.down(p);
  uint64_t most = 0;
  for (int i = 0; i < 60; ++i) {
    was = t.sheetsUploaded();
    frame(), check();
    most = std::max(most, t.sheetsUploaded() - was);
  }
  MESSAGE("lines a frame under a held brush: at most " << most << ", under the brush lie " << wide);
  CHECK(static_cast<double>(most) <= 2.0 * wide + 4.0);
  CHECK(under > 100);
  s.d.up(p);
  CHECK(ribs > 500);
  CHECK(late > 0);  // (a bar has just begun)
}

// The box glides for a third of a second after a stop, a start or a loop's jump. A brush that is put down on the way is put down where the
// pointer is over the song then, and goes on where the box has arrived: what the box went over between them is nobody's stroke.
TEST_CASE("visualizer land: a brush that is put down while the box glides leaves nothing on the way") {
  for (const std::string what : {"stopped", "started", "the loop went round"}) {
    CAPTURE(what);
    Playing s;
    s.start(PlotMode::EqBrush);
    s.brushOf(12.0, 20.0, 0.5);
    if (what == "the loop went round") s.at -= 3.0;
    else s.frames(240), s.ctx.togglePlay();
    if (what == "started") {
      s.settle(1.0);
      s.transport.setPlayheadTick(static_cast<Ticks>(s.at * static_cast<double>(kBar)));
      s.ctx.play();
    }
    if (what == "stopped") s.settle(0.1);
    else s.frames(6);
    const IRect r = s.w->print().rect();
    const Vec2 p{static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.45f * static_cast<float>(r.h)};
    REQUIRE(s.turn().spotAt(p).has_value());  // (on the land)
    s.d.move(p);
    s.d.down(p);
    if (what == "stopped") s.settle(0.6);
    else s.frames(36);
    s.d.move({p.x + 1.0f, p.y});
    s.d.up({p.x + 1.0f, p.y});
    s.landed();
    const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
    REQUIRE_FALSE(k.empty());
    const double wide = 2.0 * 20.0 * 8.0 / s.w->print().plotRect().w;  // bars
    double a = 1e9, b = 0.0, painted = 0.0;
    for (const doc::PaintedStroke& o : k) a = std::min(a, static_cast<double>(o.from) / static_cast<double>(kBar)), b = std::max(b, static_cast<double>(o.to) / static_cast<double>(kBar));
    const double hz = k.front().parts.front().hz;
    for (double at = a; at < b; at += 0.02) painted += std::fabs(heardAt(s, at, hz)) > 1.0 ? 0.02 : 0.0;
    CHECK(b - a > 1.0);  // (two places far from each other)
    CHECK(painted < 2.0 * wide + 0.4);  // … each as long as the brush is wide, and what ran by since the box arrived
    CHECK(s.steps() > 0);
    REQUIRE(s.ctx.store().undo());
    CHECK(s.strokesOf("Pad").empty());
  }
}

// The loop goes round, or the song starts again, under a hand that holds something, and then there is no song where the hand is: what it
// holds stays as it is, and no ring is drawn, until the song is under it again. (It was led to the land's nearest edge, beat 0.)
TEST_CASE("visualizer land: the box goes to the song's start under a hand that holds a time: nothing is done beside the song") {
  constexpr double kB = static_cast<double>(kBar);
  const auto ringAt = [](const Playing& s) {  // its middle, bars
    const PlotMap m = s.turn().landMap();
    double lo = 1e9, hi = -1e9;
    s.brush().lines(m, [&](const PlotTool::Line& line) {
      if (line.points.size() == 73)
        for (const Vec2& p : line.points) lo = std::min(lo, static_cast<double>(p.x)), hi = std::max(hi, static_cast<double>(p.x));
    });
    const TurnView::Window& w = s.turn().window();
    return hi > lo ? std::optional((w.t0 + (0.5 * (lo + hi) - m.rect.x) / m.rect.w * (w.t1 - w.t0)) / kB) : std::nullopt;
  };
  for (const std::string what : {"painting", "a stroke that is moved", "a highlight", "a line"})
    for (const bool back : {false, true}) {  // it is held until the song is there again, or let go beside it
      CAPTURE(what);
      CAPTURE(back);
      Playing s;
      s.start(what == "a highlight" ? PlotMode::Find : what == "a line" ? PlotMode::EqLine : PlotMode::EqBrush);
      if (s.w->tools().mode() == PlotMode::EqBrush) s.brushOf(12.0, 20.0, 0.5);
      const auto [bar, hz] = s.open();
      REQUIRE(bar > 0.0);
      const Vec2 p = s.turn().onLand(bar * kB, hz);
      const Mods m = what == "a highlight" ? mod::kShift : what == "a stroke that is moved" ? mod::kCtrl : mod::kNone;
      if (m == mod::kCtrl) {
        s.d.move(p), s.d.down(p), s.d.up(p);
        s.landed();
        REQUIRE(s.strokesOf("Pad").size() == 1);
      }
      const Vec2 on = m == mod::kCtrl ? s.turn().onLand(bar * kB, hz) : p;
      s.d.move(on, m), s.d.down(on, PointerButton::Left, m);
      Vec2 q = ledTo(s, on, (bar + 0.15) * kB, hz * 1.2);
      s.d.move(q, m);
      s.frames(6);
      const HighlightTool& highlight = s.w->readout().tool(HighlightReadout::On::Song);
      const HighlightShape::Bounds was = highlight.shape().bounds();
      if (what == "a highlight") REQUIRE(highlight.drawing());
      if (what == "painting") REQUIRE(ringAt(s).has_value());
      s.at = 0.4;  // now is there, and the hand more than a bar before the song
      int wrong = 0;
      for (int i = 0; i < 60; ++i) {
        s.frames(1);
        if (i % 3 == 0) q.x += 0.5f, s.d.move(q, m);
        wrong += ringAt(s).has_value() && what == "painting" ? 1 : 0;
        if (what == "a highlight") wrong += highlight.shape().bounds() == was ? 0 : 1;
      }
      CHECK(wrong == 0);
      if (what == "a line") {  // (it holds no time: only how high the pointer is)
        const auto hzNow = [&] { return s.bandsOf("Pad").back().frequency.at(0.0); };
        REQUIRE_FALSE(s.bandsOf("Pad").empty());
        const double before = hzNow();
        s.d.move({q.x + 60.0f, q.y}, m), s.frames(2);
        CHECK(std::fabs(std::log2(hzNow() / before)) > 0.1);
      }
      if (back) {
        for (int i = 0; i < 400 && s.at < 3.0; ++i) {
          s.frames(1);
          if (const auto r = ringAt(s); r && what == "painting") wrong += *r < 0.0 ? 1 : 0;
        }
        CHECK(wrong == 0);
      }
      s.d.up(q, PointerButton::Left, m);
      if (what == "painting") {
        s.landed();
        CHECK(std::fabs(heardAt(s, bar + 0.05, hz)) > 6.0);
        if (!back) {
          for (double b = 0.0; b < bar - 0.4; b += 0.05) CHECK(std::fabs(heardAt(s, b, hz)) + std::fabs(heardAt(s, b, hz * 1.2)) < 0.3);
        } else {  // from the first beat on, as the song ran on under it
          CHECK(std::fabs(heardAt(s, 0.1, hz * 1.2)) > 3.0);
          CHECK(std::fabs(heardAt(s, 0.4, hz * 1.2)) > 3.0);
        }
      }
      if (what == "a stroke that is moved" && !back) {
        s.landed();
        const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
        REQUIRE(k.size() == 1);
        CHECK(0.5 * static_cast<double>(k[0].from + k[0].to) / kB > bar);
        CHECK(0.5 * static_cast<double>(k[0].from + k[0].to) / kB < bar + 0.4);
      }
      if (what == "a highlight") {
        REQUIRE(highlight.has());
        if (!back) CHECK(highlight.shape().bounds() == was);
        else CHECK(highlight.shape().bounds().x0 > 0.3 * kB);  // (the song ran on: its end is where the hand is now)
      }
    }
}

TEST_CASE("visualizer land: after a jump nothing is painted in front of the land's end, and who goes past the song's start himself paints its first beat") {
  constexpr double kB = static_cast<double>(kBar);
  const auto rings = [](const Playing& s) {
    int n = 0;
    s.brush().lines(s.turn().landMap(), [&](const PlotTool::Line&) { ++n; });
    return n;
  };
  {
    Playing s;
    s.start(PlotMode::EqBrush);
    s.brushOf(12.0, 20.0, 0.5);
    const auto [bar, hz] = s.open();
    REQUIRE(bar > 0.0);
    const Vec2 p = s.turn().onLand(bar * kB, hz);
    const auto from = s.turn().ground().under(p);
    REQUIRE(from.has_value());
    const auto at = [&](float T) { return s.turn().projector()(from->F, from->H, T); };
    s.d.move(p), s.d.down(p);
    s.frames(6);
    CHECK(rings(s) > 0);
    s.at -= 4.0;
    s.frames(4);
    s.d.move(at(1.25f));  // before the end of the land, while the box is on its way
    s.frames(40);
    CHECK(rings(s) == 0);
    const double end = s.at;
    const Vec2 there = ledTo(s.turn(), p, *from, (end - 2.0) * kB, hz);
    s.d.move(there);
    s.frames(2);
    CHECK(rings(s) > 0);
    s.d.up(there);
    s.landed();
    for (double b = end - 0.6; b < end + 0.2; b += 0.05) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);
    CHECK(std::fabs(heardAt(s, end - 2.0, hz)) > 3.0);
  }
  {
    Playing s;
    s.two();
    s.show(0, 8);
    s.ctx.setStartMarker(8 * kBar);
    s.alone("Pad");
    s.to("turned");
    s.w->tools().setMode(PlotMode::EqBrush);
    s.brushOf(12.0, 20.0, 0.5);
    s.settle();
    REQUIRE(s.turn().window().t0 == doctest::Approx(0.0));
    double bar = 0.0, hz = 0.0;
    for (double b = 0.3; b < 2.0 && bar == 0.0; b += 0.1)
      for (double f = 300.0; f < 3000.0 && bar == 0.0; f *= 1.03)
        if (inSight(s, b * kB, f)) bar = b, hz = f;
    REQUIRE(bar > 0.0);
    const Vec2 p = s.turn().onLand(bar * kB, hz);
    const auto from = s.turn().ground().under(p);
    REQUIRE(from.has_value());
    s.d.drag(p, s.turn().projector()(from->F, from->H, -1.2f), 8);
    s.landed();
    CHECK(std::fabs(heardAt(s, 0.0, hz)) > 9.0);
    CHECK(std::fabs(heardAt(s, 0.5 * bar, hz)) > 6.0);
  }
}

// VS.23: the flat picture neither stops at its end under a hand that paints nor turns the page away from it: it runs on, and is a page
// again when the hand lets go.
TEST_CASE("visualizer: the flat picture runs on under a gesture") {
  for (const PlotMode tool : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush}) {
    CAPTURE(static_cast<int>(tool));
    Playing s;
    s.start(tool);
    s.to("flat");
    s.bars(*s.w, 8, 16);
    s.brushOf(12.0, 20.0, 0.5);
    s.at = 13.0;
    s.frames(20);
    const IRect r = s.w->print().plotRect();
    const Vec2 p{static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.45f * static_cast<float>(r.h)};
    const double from = s.w->print().originTick();
    s.d.move(p);
    s.d.down(p);
    s.d.move({p.x + 8.0f, p.y + 6.0f});
    const double a = s.w->print().plotMap().tickAt(p.x + 8.0f);
    const double step = static_cast<double>(kBar) / 120.0;
    double was = from, wasBy = 0.0;
    int still = 0;
    for (int i = 0; i < 480; ++i) {
      s.frames(1);
      const double now = s.w->print().originTick(), by = now - was;
      CHECK(by >= 0.0);
      CHECK(by <= 1.6 * step);                       // no page is turned
      CHECK(std::fabs(by - wasBy) <= 0.75 * step);   // nor does it start or stop at once
      const float x = s.w->print().xOfTick(static_cast<double>(*s.w->print().playhead()));
      CHECK(x < static_cast<float>(r.right()) - 0.01f * static_cast<float>(r.w));
      still += i >= 420 && by == 0.0 ? 1 : 0;
      was = now, wasBy = by;
    }
    CHECK(still == 0);
    CHECK(was - from > 1.0 * static_cast<double>(kBar));
    const double b = a + was - from;
    s.d.up({p.x + 8.0f, p.y + 6.0f});
    if (tool == PlotMode::EqBrush) {
      s.landed();
      const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
      REQUIRE(k.size() == 1);
      const double wide = 2.0 * 20.0 * 8.0 / r.w * static_cast<double>(kBar);
      CHECK(static_cast<double>(k[0].to) == doctest::Approx(b + 0.5 * wide).epsilon(0.004));  // it went on under the pointer, which was still
    }
    if (tool == PlotMode::Find) continue;  // (what is highlighted stays in view)
    s.frames(90);
    CHECK(s.w->print().originTick() - was > 4.0 * static_cast<double>(kBar));  // the next page
  }
}

// Taken hold of while the picture runs on, a highlight goes as far as the pointer does from then on, however long it was only held.
TEST_CASE("visualizer: a highlight that was held before it is dragged does not leap") {
  for (const int held : {1, 120}) {
    CAPTURE(held);
    Playing s;
    s.start(PlotMode::Find);
    s.to("flat");
    s.bars(*s.w, 8, 16);
    const IRect r = s.w->print().plotRect();
    const auto at = [&](float x, float y) { return Vec2{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + y * static_cast<float>(r.h)}; };
    s.d.move(at(0.45f, 0.4f));
    s.d.down(at(0.45f, 0.4f), PointerButton::Left, 1, mod::kShift);
    s.d.move(at(0.6f, 0.6f));
    s.d.up(at(0.6f, 0.6f));
    s.settle(0.3);
    const HighlightTool& t = s.w->readout().tool(HighlightReadout::On::Song);
    REQUIRE(t.has());
    s.at = 15.0;  // (past three quarters: it streams)
    s.frames(30);
    const double origin = s.w->print().originTick();
    const Vec2 p{s.w->print().xOfTick(0.5 * (t.shape().bounds().x0 + t.shape().bounds().x1)), at(0.5f, 0.5f).y};
    s.d.move(p);
    s.d.down(p);
    s.frames(held);
    if (held > 100) CHECK(s.w->print().originTick() - origin > 0.5 * static_cast<double>(kBar));
    const float before = s.w->print().xOfTick(t.shape().bounds().x0);
    s.d.move({p.x + 10.0f, p.y});
    CHECK(s.w->print().xOfTick(t.shape().bounds().x0) - before == doctest::Approx(10.0f).epsilon(0.05));
    s.d.up({p.x + 10.0f, p.y});
  }
}

// VS.23: a mouse reports up to a thousand times a second: a line and a point follow it once a frame, and end where it was let go.
TEST_CASE("visualizer land: a dragged line follows the pointer once a frame") {
  Playing s;
  s.start(PlotMode::EqLine);
  const IRect r = s.w->print().rect();
  const Vec2 p{static_cast<float>(r.x) + 0.45f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.62f * static_cast<float>(r.h)};
  s.d.move(p);
  REQUIRE(s.turn().spotAt(p));
  const size_t steps = s.steps();
  s.d.down(p);
  s.d.move({p.x, p.y + 12.0f});
  s.frames(2);
  int edits = 0;
  const doc::ListenerId id = s.ctx.store().subscribe([&](const doc::StoreEvent&) { ++edits; });
  const auto hz = [&] { return s.bandsOf("Pad").back().frequency.at(0.0); };
  for (int i = 0; i < 30; ++i) {
    for (int k = 0; k < 16; ++k) s.d.move({p.x, p.y + 12.0f + static_cast<float>(i) + static_cast<float>(k) / 16.0f});
    s.d.advance(1.0 / 144.0);  // (the driver's own frame)
  }
  CHECK(edits >= 30);
  CHECK(edits <= 32);
  s.ctx.store().unsubscribe(id);
  const double before = hz();
  for (int k = 0; k < 16; ++k) s.d.move({p.x, p.y - 2.0f * static_cast<float>(k)});
  s.d.up({p.x, p.y - 30.0f});
  const double end = hz();
  CHECK(end > before * 1.01);  // the last place counts, no frame came in between
  s.frames(3);
  CHECK(hz() == end);
  CHECK(s.steps() == steps + 1);
}

// VS.23: on a display that wants a frame in less than 10 ms the picture is made again in parts while a line is dragged (PrintPicture::hurry):
// where the hand is at once. Not with a brush, not on a slow display; let go, all of it is as it is now.
TEST_CASE("visualizer land: on a fast display a dragged line hurries, and nothing else does") {
  for (const char* view : {"turned", "flat"})
    for (const auto& [tool, hz, hurries] : {std::tuple{PlotMode::EqLine, 144.0, true}, {PlotMode::EqLine, 60.0, false}, {PlotMode::EqBrush, 144.0, false}, {PlotMode::Find, 144.0, false}}) {
      CAPTURE(view); CAPTURE(static_cast<int>(tool)); CAPTURE(hz);
      Playing s;
      s.start(tool);
      s.to(view);
      s.d.tree().setReadoutRefresh(1.0 / hz, -1.0);
      const IRect r = s.w->print().rect();
      const Vec2 p{static_cast<float>(r.x) + 0.45f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.62f * static_cast<float>(r.h)};
      s.d.move(p);
      CHECK_FALSE(s.w->print().hurries());
      const std::optional<Land::Place> from = s.turn().on() ? s.turn().ground().under(p) : std::nullopt;
      REQUIRE(from.has_value() == s.turn().on());
      s.d.down(p);
      const PrintPicture& picture = s.w->print().picture();
      int wrong = 0;
      for (int i = 0; i < 24; ++i) {
        const Vec2 q{p.x, p.y + 12.0f + static_cast<float>(i)};
        s.d.move(q);
        s.frames(1);
        CHECK(s.w->print().hurries() == hurries);
        if (tool != PlotMode::EqLine) continue;
        const TurnView::Window& w = s.turn().window();
        const double at = from ? w.t0 + 0.5 * (static_cast<double>(s.turn().ground().led(q, *from).T) + 1.0) * (w.t1 - w.t0) : s.w->print().tickAtX(q.x);
        wrong += picture.upToDate(static_cast<int64_t>(at / picture.columnTicks())) ? 0 : 1;
      }
      CHECK(wrong == 0);
      s.d.up({p.x, p.y + 36.0f});
      CHECK_FALSE(s.w->print().hurries());
      s.landed();
      s.frames(8);
      if (std::string(view) == "flat") continue;
      const double back = std::max(s.turn().window().t0, 0.0), to = s.turn().window().now - 2.0 * static_cast<double>(kBar) / 4.0;
      for (double t = back; t < to; t += 7.0 * picture.columnTicks()) wrong += picture.upToDate(static_cast<int64_t>(t / picture.columnTicks())) ? 0 : 1;
      CHECK(wrong == 0);
    }
}

TEST_CASE("visualizer land: a line that is held still while the song plays keeps its frequency") {
  Playing s;
  s.start(PlotMode::EqLine);
  const IRect r = s.w->print().rect();
  int lines = 0;
  for (const float x : {0.3f, 0.45f, 0.6f}) {
    const Vec2 p{static_cast<float>(r.x) + x * static_cast<float>(r.w), static_cast<float>(r.y) + 0.62f * static_cast<float>(r.h)};
    s.d.move(p);
    if (!s.turn().spotAt(p)) continue;
    ++lines;
    s.d.down(p);
    double lo = 1e9, hi = 0.0;
    const double t1 = s.turn().window().t1;
    for (int i = 0; i < 120; ++i) {
      s.frames(1);
      s.d.move({p.x + (i % 2 == 0 ? 0.5f : 0.0f), p.y});
      const std::vector<doc::PaintBand> bands = s.bandsOf("Pad");
      REQUIRE_FALSE(bands.empty());
      lo = std::min(lo, bands.back().frequency.at(0.0)), hi = std::max(hi, bands.back().frequency.at(0.0));
    }
    s.d.up(p);
    CHECK(12.0 * std::log2(hi / lo) < 0.25);
    CHECK(s.turn().window().t1 > t1 + 0.8 * static_cast<double>(kBar));  // (and the land runs on under it: it is heard while it is turned)
    s.d.click(p, mod::kNone, PointerButton::Right);
  }
  CHECK(lines > 0);
}

TEST_CASE("visualizer land: a stroke that goes over the top of the land ends there, not bars behind it") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.to("turned");
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 20.0, 0.5);
  const IRect r = s.w->print().rect();
  // The place of the skyline with the most bars behind it.
  Vec2 top{};
  double last = 0.0;
  for (float x = static_cast<float>(r.x) + 200.0f; x < static_cast<float>(r.right()) - 200.0f; x += 8.0f)
    for (float y = static_cast<float>(r.bottom()) - 60.0f; y > static_cast<float>(r.y) + 40.0f; y -= 1.0f) {
      const auto a = s.turn().spotAt({x, y});
      if (!a || s.turn().spotAt({x, y - 1.0f})) continue;
      if (a->tick > last) top = {x, y}, last = a->tick;
    }
  REQUIRE(last - s.turn().window().t0 > 1.0 * static_cast<double>(kBar));
  s.d.down(top);
  s.d.move({top.x, top.y - 1.0f});
  s.d.move({top.x, top.y - 3.0f});
  s.d.up({top.x, top.y - 3.0f});
  s.landed();
  const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
  REQUIRE(k.size() == 1);
  CHECK(static_cast<double>(k[0].to - k[0].from) < 0.6 * static_cast<double>(kBar));
  CHECK(std::fabs(0.5 * static_cast<double>(k[0].to + k[0].from) - last) < 0.3 * static_cast<double>(kBar));
}

TEST_CASE("visualizer land: a stroke that is dragged out of the window at the top does not come in again at the front") {
  for (const float up : {60.0f, 330.0f, 900.0f}) {
    CAPTURE(up);
    Turned s(900, 480);
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    s.alone("Pad");
    s.to("turned");
    s.hold(PlotMode::EqBrush);
    s.brushOf(12.0, 20.0, 0.5);
    const IRect r = s.w->print().rect();
    const auto bar = static_cast<double>(kBar);
    Vec2 p{};
    double from = 0.0;
    for (float y = static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h); y > static_cast<float>(r.y) && from == 0.0; y -= 4.0f)
      for (float x = static_cast<float>(r.x) + 0.4f * static_cast<float>(r.w); x < static_cast<float>(r.x) + 0.7f * static_cast<float>(r.w) && from == 0.0; x += 8.0f)
        if (const auto a = s.turn().spotAt({x, y}); a && a->tick > 9.0 * bar && a->tick < 10.0 * bar) p = {x, y}, from = a->tick;
    REQUIRE(from > 0.0);
    const Vec2 end{p.x, static_cast<float>(r.y) - up};
    s.d.down(p);
    for (int i = 1; i <= 60; ++i) s.d.move({p.x, p.y + (end.y - p.y) * static_cast<float>(i) / 60.0f});
    s.d.up(end);
    s.landed();
    const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
    REQUIRE(k.size() == 1);
    CHECK(static_cast<double>(k[0].from) < from - 4.0 * bar);
    CHECK(static_cast<double>(k[0].to) < from + 0.5 * bar);  // (12.2 bars, the newest there is, when it turned over at the horizon)
  }
}

TEST_CASE("visualizer land: a line is taken where it is seen: it lies over the peaks, not on the ground the pointer meets") {
  for (const cam3d::Pose& pose : {cam3d::Pose{33.0f, 32.0f}, cam3d::Pose{60.0f, 50.0f}, cam3d::Pose{-30.0f, 25.0f}})
    for (const double hz : {440.0, 1500.0}) {
      CAPTURE(pose.yaw); CAPTURE(hz);
      Turned s(1500, 700);
      s.two();
      s.show(4, 12);
      s.ctx.setStartMarker(12 * kBar);
      s.alone("Pad");
      s.to("turned");
      s.hold(PlotMode::EqLine);
      const doc::DeviceId line = s.bell("Pad", hz, -9.0);
      s.turnTo(pose);
      REQUIRE(s.turn().pose().yaw == doctest::Approx(pose.yaw).epsilon(0.01));
      REQUIRE(s.turn().pose().pitch == doctest::Approx(pose.pitch).epsilon(0.01));
      s.d.leave();
      s.settle(0.2);
      s.w->lines().select(line);
      const Image lit = s.picture();
      s.w->lines().select({});
      const Image plain = s.picture();
      std::vector<Vec2> at;
      for (size_t i = 0; i < s.turn().grips().size(); i += 5) at.push_back(s.turn().grips()[i].px);
      REQUIRE(at.size() > 8);
      int drawn = 0, taken = 0, second = 0, moved = 0, left = 0, tried = 0;
      for (const Vec2 p : at) {
        drawn += apart(lit, plain, around(p, 2)).first > 12 ? 1 : 0;  // (thicker and lighter while it is selected)
        s.d.move(p);
        if (s.turn().cursorAt(p) == Cursor::Pointer) continue;  // (its node, in the front edge)
        ++tried;
        taken += s.turn().cursorAt(p) == Cursor::ResizeNS ? 1 : 0;
        // A click makes no second one and moves nothing, with a small shake of the hand as well.
        const Vec2 beside{p.x + 2.0f, p.y + 2.0f};
        s.d.down(beside);
        s.d.move({beside.x + 1.0f, beside.y});
        s.d.up({beside.x + 1.0f, beside.y});
        const std::vector<doc::PaintBand> bands = s.bandsOf("Pad");
        second += bands.size() != 1 ? 1 : 0;
        moved += std::fabs(bands[0].frequency.at(0.0) - hz) > 0.01 * hz ? 1 : 0;
        while (s.bandsOf("Pad").size() > 1) REQUIRE(s.ctx.store().undo());
        // A right click takes it away.
        s.d.click(p, mod::kNone, PointerButton::Right);
        if (s.bandsOf("Pad").empty()) REQUIRE(s.ctx.store().undo());
        else ++left;
        s.d.leave();
        s.settle(0.05);
      }
      MESSAGE("yaw " << pose.yaw << ", " << hz << " Hz: " << at.size() << " places, drawn " << drawn << ", tried " << tried << ", taken " << taken);
      CHECK(drawn >= static_cast<int>(at.size()) * 9 / 10);
      CHECK(taken == tried);
      CHECK(second == 0);
      CHECK(moved == 0);
      CHECK(left == 0);
    }
}

TEST_CASE("visualizer land: a line that was taken goes with the pointer from where it was, not from the ground under it") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.to("turned");
  s.hold(PlotMode::EqLine);
  (void)s.bell("Pad", 440.0, -9.0);
  s.d.leave();
  s.settle(0.2);
  int ways = 0;
  for (size_t i = 0; i < s.turn().grips().size(); i += 9) {
    const TurnView::Grip g = s.turn().grips()[i];
    s.d.move(g.px);
    if (s.turn().cursorAt(g.px) != Cursor::ResizeNS) continue;
    // Along the axis of the frequencies, over the plane it has there: an octave of the box, as it is seen.
    const Vec2 to = ledTo(s, g.px, g.at, s.turn().window().t0 + 0.5 * (static_cast<double>(g.at.T) + 1.0) * (s.turn().window().t1 - s.turn().window().t0), 880.0);
    s.d.down(g.px);
    for (int k = 1; k <= 12; ++k) s.d.move({g.px.x + (to.x - g.px.x) * static_cast<float>(k) / 12.0f, g.px.y + (to.y - g.px.y) * static_cast<float>(k) / 12.0f});
    s.d.up(to);
    const std::vector<doc::PaintBand> bands = s.bandsOf("Pad");
    REQUIRE(bands.size() == 1);
    CHECK(std::fabs(12.0 * std::log2(bands[0].frequency.at(0.0) / 880.0)) < 0.35);
    ++ways;
    REQUIRE(s.ctx.store().undo());
    s.d.leave();
    s.settle(0.1);
  }
  CHECK(ways > 4);
}

TEST_CASE("visualizer land: the wheel does not move the view under a line that is held") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.to("turned");
  s.hold(PlotMode::EqLine);
  const Vec2 p = s.middle();
  REQUIRE(s.turn().spotAt(p).has_value());
  s.d.down(p);
  for (int i = 1; i <= 20; ++i) s.d.move({p.x - 2.0f * static_cast<float>(i), p.y + 0.5f * static_cast<float>(i)});
  const Vec2 at{p.x - 40.0f, p.y + 10.0f};
  const auto hz = [&] { return s.bandsOf("Pad").back().frequency.at(0.0); };
  s.d.advance(0.01);  // (it follows once a frame)
  const double was = hz();
  const cam3d::Pose pose = s.turn().pose();
  for (const Mods m : {Mods{mod::kNone}, Mods{mod::kAlt}, Mods{mod::kCtrl}, Mods{mod::kCtrl | mod::kAlt}, Mods{mod::kShift}}) {
    CAPTURE(m);
    s.d.wheel(at, 2.0f, 0.0f, m);
    s.settle(0.1);
    s.d.move({at.x + 0.25f, at.y});
    s.d.move(at);
    CHECK(s.turn().pose() == pose);
    CHECK(std::fabs(12.0 * std::log2(hz() / was)) < 0.2);
  }
  s.d.up(at);
}

TEST_CASE("visualizer land: a straight drag is a straight stroke where the land would let it fall behind a ridge") {
  for (const char* scene : {"one track", "the song"}) {
    CAPTURE(std::string(scene));
    Turned s(1500, 700);
    if (scene[0] == 'o') s.two(), s.show(4, 12), s.ctx.setStartMarker(12 * kBar), s.alone("Pad");
    else s.song(), s.show(6, 14), s.ctx.setStartMarker(14 * kBar);
    s.to("turned");
    s.hold(PlotMode::EqBrush);
    s.brushOf(9.0, 20.0, 0.5);
    const IRect r = s.w->print().rect();
    const Land& land = s.turn().ground();
    const double bar = static_cast<double>(kBar), wide = 2.0 * 20.0 * 8.0 / s.w->print().plotRect().w;
    const auto barOf = [&](const Land::Place& p) { return (s.turn().window().t0 + 0.5 * (static_cast<double>(p.T) + 1.0) * (s.turn().window().t1 - s.turn().window().t0)) / bar; };
    int drags = 0;
    for (float y = static_cast<float>(r.y) + 200.0f; y < static_cast<float>(r.bottom()) - 120.0f && drags < 4; y += 23.0f)
      for (float x = static_cast<float>(r.x) + 350.0f; x < static_cast<float>(r.right()) - 450.0f && drags < 4; x += 47.0f) {
        const Vec2 a{x, y}, b{x + 120.0f, y - 60.0f};
        const auto from = land.under(a);
        if (!from || from->H < 0.0f) continue;
        // Over the land itself it would jump.
        std::optional<Land::Place> was = from;
        double jump = 0.0;
        for (int i = 1; i <= 60 && was; ++i) {
          const auto at = land.under({a.x + 2.0f * static_cast<float>(i), a.y - static_cast<float>(i)});
          if (at) jump = std::max(jump, std::fabs(barOf(*at) - barOf(*was)));
          was = at;
        }
        const Land::Place to = land.led(b, *from);
        if (!was || jump < 0.5 || std::fabs(to.T) > 0.97f || std::fabs(to.F) > 0.97f) continue;
        ++drags;
        CAPTURE(x); CAPTURE(y);
        const size_t steps = s.steps();
        s.d.move(a);
        s.d.down(a);
        for (int i = 1; i <= 12; ++i) s.d.move({a.x + 10.0f * static_cast<float>(i), a.y - 5.0f * static_cast<float>(i)});
        s.d.up(b);
        s.landed();
        CHECK(s.steps() == steps + 1);
        const std::vector<doc::PaintedStroke> k = scene[0] == 'o' ? s.strokesOf("Pad") : doc::paintedStrokes(*doc::paintEq(*s.ctx.doc(), s.ctx.doc()->master->id));
        REQUIRE(k.size() == 1);
        CHECK(static_cast<double>(k[0].from) / bar == doctest::Approx(std::min(barOf(*from), barOf(to)) - 0.5 * wide).epsilon(0.004));
        CHECK(static_cast<double>(k[0].to) / bar == doctest::Approx(std::max(barOf(*from), barOf(to)) + 0.5 * wide).epsilon(0.004));
        REQUIRE(s.ctx.store().undo());
        s.settle(0.1);
      }
    CHECK(drags == 4);
  }
}

TEST_CASE("visualizer land: a held pointer that is far from where it paints has a line to there") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.to("turned");
  s.hold(PlotMode::EqBrush);
  s.brushOf(1.0, 20.0, 0.5);  // (a deep cut lets the land sink away from under it, and the line is there at once)
  s.settle();  // (VS.25: with a tool in hand the land makes room for the plane)
  const IRect r = s.w->print().rect();
  const Land& land = s.turn().ground();
  // From a ridge, where the brush lies at the pointer, to over the open ground.
  const auto lies = [&](const Land::Place& at) {
    float ground = -turn::kHeight;
    for (int i = -4; i <= 4; ++i)
      for (int k = -4; k <= 4; ++k) ground = std::max(ground, land.cloth(std::clamp(at.F + 0.03f * static_cast<float>(i), -1.0f, 1.0f), std::clamp(at.T + 0.01f * static_cast<float>(k), -1.0f, 1.0f)));
    return s.turn().projector()(at.F, ground, at.T);
  };
  Vec2 a{}, b{};
  float most = 0.0f;
  for (float x = static_cast<float>(r.x) + 250.0f; x < static_cast<float>(r.right()) - 250.0f; x += 31.0f)
    for (float y = static_cast<float>(r.y) + 60.0f; y < static_cast<float>(r.bottom()) - 100.0f; y += 23.0f)
      if (const auto from = land.under({x, y}); from && from->H > 0.0f && std::fabs(lies(*from).y - y) < 5.0f)
        for (int way = 0; way < 8; ++way) {
          const Vec2 at{x + 150.0f * std::cos(0.7853982f * static_cast<float>(way)), y + 150.0f * std::sin(0.7853982f * static_cast<float>(way))};
          const Land::Place to = land.led(at, *from);
          if (std::fabs(to.F) > 0.95f || std::fabs(to.T) > 0.95f) continue;
          if (const float far = lies(to).y - at.y; far > most) most = far, a = {x, y}, b = at;
        }
  REQUIRE(most > 50.0f);
  const auto lit = [&](Vec2 at) {  // the brightest beside each of 24 px below it
    auto shot = s.d.render();
    REQUIRE(shot.ok());
    double sum = 0.0;
    for (int k = 8; k < 32; ++k) {
      int light = 0;
      for (int dx = -3; dx <= 3; ++dx) {
        const size_t px = (static_cast<size_t>(static_cast<int>(at.y) + k) * shot->width + static_cast<size_t>(static_cast<int>(at.x) + dx)) * 4;
        light = std::max(light, int{shot->rgba[px]} + int{shot->rgba[px + 1]} + int{shot->rgba[px + 2]});
      }
      sum += light;
    }
    return sum / 24.0;
  };
  s.d.move(a);
  s.settle(0.1);
  s.w->setMarks(MarkLook::Off);  // (a mark under the hand is bright by itself)
  s.settle(0.1);
  const double without = lit(b), before = lit(a);
  s.d.down(a);
  s.settle(0.1);
  CHECK(lit(a) < before + 40.0);  // where it is what it is on, there is none
  for (int i = 1; i <= 12; ++i) s.d.move({a.x + (b.x - a.x) * static_cast<float>(i) / 12.0f, a.y + (b.y - a.y) * static_cast<float>(i) / 12.0f});
  s.settle(0.1);
  CHECK(lit(b) > without + 60.0);
  s.save("plumb");
  s.d.press({key::kEscape, mod::kNone});  // let go of: no more
  s.settle(0.1);
  CHECK(lit(b) < without + 40.0);
  s.d.up(b);
}

TEST_CASE("visualizer land: the brush that Front put away comes back with 3D, not under a hand that turns, nor instead of a line") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  const Vec2 m = s.middle(), to{m.x - 90.0f, m.y + 50.0f};
  const size_t steps = s.steps();
  s.hold(PlotMode::EqBrush);
  s.to("front");
  REQUIRE(s.w->tools().mode() == PlotMode::Find);
  s.d.drag(m, to, 10);  // out of Front
  s.settle();
  REQUIRE(s.turn().mode() == TurnMode::Turned);
  CHECK(s.w->tools().mode() == PlotMode::Find);
  const cam3d::Pose was = s.turn().pose();
  s.d.drag(m, to, 10, mod::kNone, PointerButton::Right);  // … and on
  CHECK_FALSE(s.turn().pose() == was);
  CHECK(s.steps() == steps);
  // By the button: in hand again.
  s.hold(PlotMode::EqBrush);
  s.to("front"), s.to("turned");
  CHECK(s.w->tools().mode() == PlotMode::EqBrush);
  // A line taken in Front and put away again.
  s.to("front");
  s.hold(PlotMode::EqLine);
  s.hold(PlotMode::Find);
  s.to("turned");
  CHECK(s.w->tools().mode() == PlotMode::Find);
  // It was for the Pad: with everything there is it stays away.
  s.hold(PlotMode::EqBrush);
  s.to("front");
  s.d.press("Escape");
  REQUIRE(s.w->drawn().size() == 2);
  s.to("turned");
  CHECK(s.w->tools().mode() == PlotMode::Find);
}

TEST_CASE("visualizer land: Ctrl over a pointer that lies still chooses strokes until it is let go") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.to("turned");
  const Vec2 p = s.middle();
  s.d.move(p);
  s.d.click(p);
  s.landed();
  s.settle(0.1);
  s.d.keyDown(key::kLCtrl, mod::kCtrl);
  s.turn().wake();  // (a frame, as while it plays)
  s.settle(0.1);
  CHECK(s.brush().selecting());
  s.d.keyUp(key::kLCtrl, mod::kNone);
  s.turn().wake();
  s.settle(0.1);
  CHECK_FALSE(s.brush().selecting());
}

TEST_CASE("visualizer land: Esc once more with the button still down puts the tool away, and the buttons are free again") {
  for (const PlotMode tool : {PlotMode::EqBrush, PlotMode::EqLine}) {
    Turned s;
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    s.alone("Pad");
    s.hold(tool);
    s.to("turned");
    const Vec2 p = s.middle();
    const size_t steps = s.steps();
    s.d.down(p);
    s.d.move({p.x + 8.0f, p.y});
    s.d.press({key::kEscape, mod::kNone});
    s.d.press({key::kEscape, mod::kNone});
    s.d.up({p.x + 8.0f, p.y});
    s.landed();
    CHECK(s.steps() == steps);
    REQUIRE(s.w->tools().mode() == PlotMode::Find);
    const cam3d::Pose was = s.turn().pose();
    s.d.drag(p, {p.x - 80.0f, p.y + 20.0f}, 10, mod::kShift);  // (without a tool the left button draws the highlight, as in Flat)
    CHECK(s.w->readout().tool(HighlightReadout::On::Song).has());
    CHECK(s.turn().pose() == was);
    s.d.drag(p, {p.x - 80.0f, p.y + 20.0f}, 10, mod::kNone, PointerButton::Right);
    CHECK_FALSE(s.turn().pose() == was);
    CHECK(s.steps() == steps);
  }
}

TEST_CASE("visualizer land: with a tool in hand Shift and the right button move the picture (a touchpad has no middle one)") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.to("turned");
  const Vec2 p = s.middle();
  const cam3d::Pose was = s.turn().pose();
  s.d.drag(p, {p.x + 60.0f, p.y + 20.0f}, 6, mod::kShift, PointerButton::Right);
  CHECK(s.turn().pose().yaw == was.yaw); CHECK(s.turn().pose().pitch == was.pitch);
  CHECK(s.turn().pose().panX != was.panX);
}

TEST_CASE("visualizer land: left paints, right turns, a right click takes away; Esc, the wheel, Alt and drag") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(9.0, 30.0, 1.0);
  s.to("turned");
  // The tool stays in hand, and says what the buttons do.
  CHECK(s.w->tools().mode() == PlotMode::EqBrush);
  CHECK(s.w->print().tool() == &s.brush());
  CHECK(s.w->tools().find("eq-brush")->info().body.find("right one turns") != std::string::npos);
  const double tick = 9.0 * static_cast<double>(kBar), hz = 440.0;
  const Vec2 p = s.turn().onLand(tick, hz);
  const size_t steps = s.steps();
  const auto drag = [&](Vec2 a, Vec2 b, PointerButton button, Mods m = mod::kNone) {
    s.d.down(a, button, m);
    for (int i = 1; i <= 6; ++i) s.d.move({a.x + (b.x - a.x) * static_cast<float>(i) / 6.0f, a.y + (b.y - a.y) * static_cast<float>(i) / 6.0f}, m);
    s.d.up(b, button, m);
    s.settle(0.1);
  };
  // Right: it turns, also from on the land, and edits nothing.
  const cam3d::Pose was = s.turn().pose();
  drag(p, {p.x - 50.0f, p.y - 20.0f}, PointerButton::Right);
  CHECK_FALSE(s.turn().pose() == was);
  CHECK(s.steps() == steps);
  CHECK(s.w->tools().mode() == PlotMode::EqBrush);
  s.to("turned");
  CHECK(s.turn().pose() == s.home());
  // Middle: it moves.
  drag(p, {p.x + 40.0f, p.y + 10.0f}, PointerButton::Middle);
  CHECK(s.turn().pose().panX != 0.0f);
  CHECK(s.steps() == steps);
  s.to("turned");
  // Left on the land: it paints, and the view stands still. Beside the land there is nothing to paint on: it turns.
  s.d.click(p);
  s.landed();
  CHECK(s.steps() == steps + 1);
  CHECK(s.turn().pose() == s.home());
  s.settle(0.1);
  const IRect all = s.w->print().rect();
  const Vec2 beside{static_cast<float>(all.x) + 6.0f, static_cast<float>(all.y) + 6.0f};
  REQUIRE_FALSE(s.turn().spotAt(beside).has_value());
  drag(beside, {beside.x + 60.0f, beside.y + 30.0f}, PointerButton::Left);
  CHECK_FALSE(s.turn().pose() == s.home());
  CHECK(s.steps() == steps + 1);
  s.to("turned");
  // Esc in the middle of a stroke.
  const Vec2 q = s.turn().onLand(7.0 * static_cast<double>(kBar), 1200.0);
  REQUIRE(s.turn().spotAt(q).has_value());
  s.d.down(q);
  s.d.move({q.x + 8.0f, q.y});
  CHECK(s.brush().painting());
  s.d.press({key::kEscape, mod::kNone});
  CHECK_FALSE(s.brush().painting());
  s.d.move({q.x + 30.0f, q.y});
  s.d.up({q.x + 30.0f, q.y});
  s.landed();
  CHECK(s.steps() == steps + 1);
  CHECK(s.strokesOf("Pad").size() == 1);
  // The wheel zooms, whatever is in hand; Alt + drag is the brush's, as in Flat.
  const double size = s.w->tools().settings().size;
  s.d.move(q);
  s.d.wheel(q, 1.0f);
  CHECK(s.w->tools().settings().size == size);
  CHECK(s.turn().pose().zoom > 1.05f);
  s.to("turned");
  s.d.move(q);
  const double larger = s.w->tools().settings().size, soft = s.w->tools().settings().softness;
  drag(q, {q.x + 20.0f, q.y + 24.0f}, PointerButton::Left, mod::kAlt);
  CHECK(s.w->tools().settings().size == doctest::Approx(larger + 20.0).epsilon(0.001));
  CHECK(s.w->tools().settings().softness == doctest::Approx(soft - 0.2).epsilon(0.001));
  CHECK(s.turn().pose() == s.home());
  CHECK(s.steps() == steps + 1);
  // A right click on the stroke.
  s.d.click(s.turn().onLand(tick, hz), mod::kNone, PointerButton::Right);
  CHECK(s.strokesOf("Pad").empty());
  CHECK(s.turn().pose() == s.home());
  // Without a tool the right button turns all the same; so does the left one beside the land.
  s.hold(PlotMode::Find);
  s.to("turned");
  drag(p, {p.x - 50.0f, p.y}, PointerButton::Right);
  CHECK_FALSE(s.turn().pose() == s.home());
  s.to("turned");
  drag(beside, {beside.x + 60.0f, beside.y + 30.0f}, PointerButton::Left);
  CHECK_FALSE(s.turn().pose() == s.home());
}

TEST_CASE("visualizer land: the words at the pointer are of the place where the tool would act, the same as in the flat picture") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(9 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqLine);
  const double bar = static_cast<double>(kBar);
  s.to("turned");
  std::vector<std::pair<double, double>> places;
  const auto atEnd = [&](Vec2 p) {  // (there a press takes hold of a filter, also where land is seen behind it)
    return std::ranges::any_of(std::array{EqLines::End::Low, EqLines::End::High}, [&](EqLines::End e) { return std::hypot(p.x - s.turn().endPlace(e).x, p.y - s.turn().endPlace(e).y) < 20.0f; });
  };
  for (const double hz : {60.0, 130.0, 700.0, 1500.0})
    for (double b = 4.53; b < 9.0; b += 0.4)  // (not where a beat begins)
      if (inSight(s, b * bar, hz) && !atEnd(s.turn().onLand(b * bar, hz))) {
        places.push_back({b * bar, hz});
        break;
      }
  REQUIRE(places.size() >= 3);
  const auto words = [](std::span<const PointerLine> lines) {
    std::string out;
    for (const PointerLine& l : lines) out += l.text + "|";
    return out;
  };
  const auto where = [](std::span<const PointerLine> lines) {  // (after it: what a click would do)
    const auto i = std::find_if(lines.begin(), lines.end(), [](const PointerLine& l) { return l.text.find("Hz ") != std::string::npos; });
    return i != lines.end() ? i->text : std::string();
  };
  const auto hzIn = [&](std::span<const PointerLine> lines) {  // "1.50 kHz   F#6 +23 c   6.2"
    REQUIRE_FALSE(lines.empty());
    char* end = nullptr;
    const std::string at = where(lines);
    const double v = std::strtod(at.c_str(), &end);
    return std::string(end).starts_with(" kHz") ? 1000.0 * v : v;
  };
  for (const auto& [tick, hz] : places) {
    CAPTURE(tick / bar);
    CAPTURE(hz);
    s.to("flat");
    s.d.move(s.flatAt(tick, hz));
    const std::vector<PointerLine> flat(s.w->print().pointerLines().begin(), s.w->print().pointerLines().end());
    s.to("turned");
    s.d.move(s.turn().onLand(tick, hz));
    const std::span<const PointerLine> land = s.turn().pointerLines();
    CAPTURE(words(flat));
    CAPTURE(words(land));
    CHECK(hzIn(flat) == doctest::Approx(hz).epsilon(0.03));
    CHECK(hzIn(land) == doctest::Approx(hz).epsilon(0.04));
    CHECK(where(land).substr(where(land).rfind(' ')) == where(flat).substr(where(flat).rfind(' ')));  // the bar and beat
    CHECK(land.back() == flat.back());  // what a click would do
    // Nothing is said while the line is dragged, and again after.
    s.d.down(s.turn().onLand(tick, hz));
    CHECK(s.turn().pointerLines().empty());
    s.d.press({key::kEscape, mod::kNone});
    s.d.up(s.turn().onLand(tick, hz));
  }
  // Right at an end of the front edge's curve they name the filter that a press pulls in there (VS.35). The brush paints there, as far as
  // there is land: behind the left end, or behind the right one, by the side it is seen from. Behind the other one is nothing to paint on.
  for (const float yaw : {s.home().yaw, -s.home().yaw}) {
    s.turnTo({yaw, s.home().pitch});
    for (const auto& [end, name] : {std::pair{EqLines::End::Low, "High-pass"}, std::pair{EqLines::End::High, "Low-pass"}})
      for (const PlotMode tool : {PlotMode::EqLine, PlotMode::EqBrush}) {
        CAPTURE(yaw);
        CAPTURE(std::string(name));
        CAPTURE((tool == PlotMode::EqBrush));
        s.hold(tool);
        s.settle();
        const Vec2 at = s.turn().endPlace(end);
        s.d.move(at);
        s.settle(0.1);
        const bool land = s.turn().ground().under(at).has_value();
        CHECK(land == ((end == EqLines::End::Low) == (yaw > 0.0f)));
        CHECK((words(s.turn().pointerLines()).find(name) != std::string::npos) == (tool == PlotMode::EqLine || !land));
      }
  }
  s.to("turned");
  // Without a tool in hand the front edge is what it reads (VS.10).
  s.hold(PlotMode::Find);
  s.settle();  // (VS.25: the plane goes with the tool)
  const Vec2 edge = s.turn().place(3000.0, 20.0);
  s.d.move({edge.x + 1.0f, edge.y});
  CHECK(hzIn(s.turn().pointerLines()) == doctest::Approx(3000.0).epsilon(0.04));
}

TEST_CASE("visualizer land: from the front there is a line and no brush, and it says why") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(9 * kBar);
  s.alone("Pad");
  ToolStrip& strip = s.w->tools();
  strip.setMode(PlotMode::EqBrush);
  s.to("front");
  CHECK(strip.mode() == PlotMode::Find);
  auto *brush = dynamic_cast<Toggle*>(strip.find("eq-brush")), *line = dynamic_cast<Toggle*>(strip.find("eq-line"));
  REQUIRE(brush != nullptr); REQUIRE(line != nullptr);
  CHECK_FALSE(brush->enabled());
  CHECK(brush->info().body.find("no time to paint in") != std::string::npos);
  CHECK(line->enabled());
  s.to("turned");
  CHECK(strip.mode() == PlotMode::EqBrush);  // back in hand
  CHECK(brush->enabled());
  // Another one taken there: that one stays.
  s.to("front");
  strip.setMode(PlotMode::EqLine);
  s.to("turned");
  CHECK(strip.mode() == PlotMode::EqLine);
  double open = 0.0;
  for (double b = 8.7; b > 2.0 && open == 0.0; b -= 0.1)
    if (const double t = b * static_cast<double>(kBar); inSight(s, t, 700.0) && inSight(s, t, 1500.0)) open = t;  // (one to press, one to click)
  REQUIRE(open > 0.0);
  // A line in each of them: a press makes it, the drag moves it, one undo step; a right click takes it away.
  for (const char* view : {"turned", "front"}) {
    CAPTURE(std::string(view));
    s.to(view);
    const size_t steps = s.steps();
    const auto at = [&](double hz) { return view[0] == 'f' ? s.turn().place(hz, 20.0) : s.turn().onLand(open, hz); };
    s.d.down(at(700.0));
    REQUIRE(s.bandsOf("Pad").size() >= 1);
    CHECK(s.bandsOf("Pad").back().frequency.at(0.0) == doctest::Approx(700.0).epsilon(0.02));
    const Vec2 to = view[0] == 'f' ? at(1500.0) : ledTo(s, at(700.0), open, 1500.0);
    s.d.move({0.5f * (at(700.0).x + to.x), 0.5f * (at(700.0).y + to.y)});
    s.d.move(to);
    s.d.up(to);
    s.settle(0.1);
    CHECK(s.steps() == steps + 1);
    std::vector<doc::PaintBand> bands = s.bandsOf("Pad");
    CHECK(bands.back().frequency.at(0.0) == doctest::Approx(1500.0).epsilon(0.03));
    CHECK(bands.back().gain.at(0.0) < 0.0);
    const size_t there = bands.size();
    if (view[0] == 't') {  // (from the front its handle is there, with a menu of its own)
      s.d.click(at(1500.0), mod::kNone, PointerButton::Right);
      CHECK(s.bandsOf("Pad").size() == there - 1);
    }
  }
}

TEST_CASE("visualizer land: a band taken in the front edge leaves the brush's settings alone") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(9 * kBar);
  s.alone("Pad");
  const doc::DeviceId id = s.bell("Pad", 700.0, 6.0);
  s.hold(PlotMode::EqBrush);
  s.brushOf(9.0, 30.0, 1.0);
  s.to("turned");
  const auto node = s.turn().nodeOf(id);
  REQUIRE(node.has_value());
  s.d.drag(*node, {node->x, node->y + 30.0f});
  CHECK(s.w->lines().selected() == id);
  CHECK(s.w->tools().settings().strength == doctest::Approx(9.0));
  CHECK_FALSE(s.w->tools().settings().boost);
  CHECK(s.strokesOf("Pad").empty());
  CHECK(s.bandsOf("Pad")[0].gain.at(0.0) < 6.0);
}

TEST_CASE("visualizer land: a painted band is no line and has no node: nobody takes hold of it, nor of one that a stroke has gone into (VS.24)") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(9 * kBar);
  s.alone("Pad");
  const doc::DeviceId line = s.bell("Pad", 700.0, 6.0);
  s.hold(PlotMode::EqBrush);
  s.brushOf(9.0, 30.0, 1.0);
  s.d.click(s.flatAt(9.0 * static_cast<double>(kBar), 2500.0));
  s.landed();
  const std::vector<doc::PaintBand> bands = s.bandsOf("Pad");
  REQUIRE(bands.size() == 2);
  const doc::DeviceId painted = bands[0].strokes ? bands[0].id : bands[1].id;
  for (const char* view : {"turned", "front"}) {
    s.to(view);
    CHECK(s.turn().nodeOf(line).has_value());
    CHECK_FALSE(s.turn().nodeOf(painted).has_value());
  }
  s.to("flat");
  s.w->lines().select(painted);
  CHECK_FALSE(s.w->lines().selected().valid());
  doc::ops::PaintBandEdit e;
  e.band = painted, e.gainDb = 3.0;
  const size_t steps = s.steps();
  CHECK_FALSE(s.w->lines().edit(e, "Move EQ Line"));
  CHECK(s.steps() == steps);
  CHECK_FALSE(s.ctx.anyAutomationOverridden());
  // The line that is selected gets a lane: it is let go.
  s.hold(PlotMode::EqLine);
  s.d.click(s.flatAt(9.0 * static_cast<double>(kBar), 700.0));
  REQUIRE(s.w->lines().selected() == line);
  const doc::DeviceId gain = std::find_if(bands.begin(), bands.end(), [&](const doc::PaintBand& b) { return b.id == line; })->gain.block;
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = s.ctx.store().ids().lane();
  lane->param = doc::ParamRef::device(gain, std::string(doc::kValueParam));
  lane->paramName = std::string(doc::kValueParam);
  lane->points = {doc::Breakpoint{0, 0.4f, 0.0f, s.ctx.store().ids().breakpoint()}, doc::Breakpoint{kPpq, 0.6f, 0.0f, s.ctx.store().ids().breakpoint()}};
  REQUIRE(s.ctx.store().dispatch(doc::AddAutomationLane{s.trackOf("Pad"), lane}).ok());
  CHECK_FALSE(s.w->lines().selected().valid());
}

TEST_CASE("visualizer land: 600 things one does in Flat, 3D and Front: never is a stroke's automation off (VS.24)" * doctest::test_suite("slow")) {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(9 * kBar);
  s.alone("Pad");
  (void)s.bell("Pad", 700.0, 6.0);
  s.hold(PlotMode::EqBrush);
  uint32_t seed = 2414;
  const auto below = [&](uint32_t n) {
    seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
    return seed % n;
  };
  const auto spot = [&] {
    const bool turned = s.turn().mode() != TurnMode::Flat;
    const IRect r = turned ? s.turn().rect() : s.w->print().plotRect();
    if (turned && below(3) == 0) {  // on a node, as often as not nobody would by chance
      const std::vector<doc::PaintBand> all = s.bandsOf("Pad");
      if (!all.empty())
        if (const auto n = s.turn().nodeOf(all[below(static_cast<uint32_t>(all.size()))].id); n && n->x > 0.0f) return *n;
    }
    return Vec2{static_cast<float>(r.x + 4 + static_cast<int32_t>(below(static_cast<uint32_t>(r.w - 8)))), static_cast<float>(r.y + 4 + static_cast<int32_t>(below(static_cast<uint32_t>(r.h - 8))))};
  };
  constexpr Mods kHeld[] = {mod::kNone, mod::kNone, mod::kNone, mod::kShift, mod::kCtrl, mod::kAlt};
  std::vector<std::string> done;
  size_t most = 0;
  double at = 9.0;
  for (int step = 0; step < 600; ++step) {
    const uint32_t what = below(20);
    s.brush().turnMs = below(2) == 0 ? 0.0 : 1e9;  // (found over several frames, or at the release)
    const Mods m = kHeld[below(6)];
    if (what < 9) {
      const PointerButton b = below(5) != 0 ? PointerButton::Left : below(2) != 0 ? PointerButton::Right : PointerButton::Middle;
      Vec2 p = spot();
      s.d.move(p, m), s.d.down(p, b, m);
      for (uint32_t i = 0, n = below(8); i < n; ++i) p.x += static_cast<float>(below(121)) - 60.0f, p.y += static_cast<float>(below(81)) - 40.0f, s.d.move(p, m);
      if (below(12) == 0) s.d.press("Escape");
      s.d.up(p, b, m);
    } else if (what < 11) {
      const Vec2 p = spot();
      const float way = below(2) != 0 ? 1.0f : -1.0f;
      for (uint32_t i = 0, n = 1 + below(5); i < n; ++i) s.d.wheel(p, way, 0.0f, m);
    } else if (what == 11) {
      s.d.doubleClick(spot(), m);
    } else if (what < 14) {
      s.press(std::array{"flat", "turned", "front"}[below(3)]);
      s.d.advance(below(2) != 0 ? 0.7 : 0.05);
    } else if (what == 14) {
      s.press(std::array{"eq-brush", "eq-line"}[below(2)]);
    } else if (what < 18) {
      const Widget* c = s.w->tools().find(std::array{"cut", "boost", "static", "dynamic", "strength", "size", "width", "threshold"}[below(8)]);
      if (c == nullptr || !c->visible() || c->rect().empty()) continue;
      const Vec2 p = centre(c->rect());
      if (below(2) != 0) s.d.drag(p, {p.x + static_cast<float>(below(81)) - 40.0f, p.y + static_cast<float>(below(41)) - 20.0f});
      else s.d.click(p);
    } else if (what == 18) {
      if (below(3) == 0) (void)s.ctx.store().undo();
      else if (below(2) == 0) (void)s.ctx.store().redo();
      else s.d.press(below(2) != 0 ? "Delete" : "Escape");
    } else {
      at = 5.0 + 0.1 * below(70);
      s.ctx.setStartMarker(static_cast<Ticks>(at * static_cast<double>(kBar)));
    }
    s.d.advance(0.016);
    if (dynamic_cast<Menu*>(s.layer->top()) != nullptr) s.d.press("Escape");
    if (findVisualizer(*s.layer) == nullptr) s.show(4, 12), s.alone("Pad");  // (in Front with no tool in hand Esc closes the window: opened again)
    if (step % 7 == 0) REQUIRE(s.d.render().ok());
    if (s.w->tools().mode() == PlotMode::Find && s.turn().mode() != TurnMode::Front) s.press("eq-brush");
    CAPTURE(step);
    CAPTURE(what);
    REQUIRE_FALSE(s.ctx.anyAutomationOverridden());  // (nobody made automation but the brush)
    most = std::max(most, s.strokesOf("Pad").size());
    if (!s.ctx.store().history().entries().empty() && s.ctx.store().history().cursor() > 0) done.push_back(s.ctx.store().history().entries()[s.ctx.store().history().cursor() - 1].label);
  }
  // It was no walk past the EQ: strokes, their changes, lines and nodes.
  const auto was = [&](const char* label) { return std::count(done.begin(), done.end(), label); };
  CHECK(most >= 5);
  for (const char* label : {"Paint EQ Cut", "Paint EQ Boost", "Move EQ Stroke", "EQ Line", "Move Band"}) {
    CAPTURE(std::string(label));
    CHECK(was(label) > 0);
  }
}

// ---- the marks ------------------------------------------------------------------------------------------------------------------

namespace {
// A column of the picture without its mark and with it. `layer`: what Flat has over it (nothing: all of it is 0).
using Column = std::array<uint32_t, kRows>;
Column marked(EqMarks& m, uint32_t texel, double tick, Column* layer = nullptr) {
  Column out, strokes{};
  out.fill(texel);
  const auto n = static_cast<int64_t>(std::floor(tick / kC));
  bool laid = false;
  (void)m.over(static_cast<double>(n) * kC, static_cast<double>(n + 1) * kC, out.data(), strokes.data(), laid);
  if (!laid) CHECK(strokes == Column{});
  if (layer != nullptr) *layer = strokes;
  return out;
}
// Premultiplied, `over` over `under`.
uint32_t laid(uint32_t over, uint32_t under) {
  uint32_t out = 0;
  const int left = 255 - static_cast<int>(over >> 24);
  for (int k = 0; k < 4; ++k) out |= static_cast<uint32_t>(std::min(255, static_cast<int>(over >> (8 * k) & 255u) + (static_cast<int>(under >> (8 * k) & 255u) * left + 127) / 255)) << (8 * k);
  return out;
}
int channel(uint32_t texel, int k) { return static_cast<int>(texel >> (8 * k) & 255u); }
int differ(uint32_t a, uint32_t b) {
  int out = 0;
  for (int k = 0; k < 3; ++k) out = std::max(out, std::abs(channel(a, k) - channel(b, k)));
  return out;
}
uint32_t rowAt(double hz) { return static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz))); }
constexpr uint32_t kSilent = 0u, kQuiet = 0xFF303030u, kLoud = 0xFFF0F0F0u;
}  // namespace

// VS.16: a stroke that grows is drawn again only where it was painted since. Its marks are shares of the most it gives, and that goes up with
// every pass: then all of it is.
TEST_CASE("VS.16 marks: a stroke that goes over its place again and again looks at every moment as if it was drawn at once") {
  constexpr double kFrom = 3.0 * kPpq, kEach = 0.125 * kPpq;
  constexpr size_t kColumns = 64;
  for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline, MarkLook::Off}) {
    CAPTURE(static_cast<int>(look));
    const auto stroke = std::make_shared<GrowingStroke>(doc::EqBrush{0.5 * kPpq, 0.8, 1.0, -1.0});
    const EqMarks::What what{look, true, {}};
    EqMarks grows;
    std::vector<Column> seen(kColumns), over(kColumns);
    const auto column = [&](EqMarks& m, size_t i, Column& on, Column& above) { on = marked(m, rgba(90, 120, 60), kFrom + static_cast<double>(i) * kEach, &above); };
    for (size_t i = 0; i < kColumns; ++i) column(grows, i, seen[i], over[i]);
    size_t drawn = 0, whole = 0;
    const auto to = [&](double beat, double hz) {
      stroke->mask.moveTo(beat * kPpq, hz);
      if (const doc::BrushMask::Range r = stroke->mask.takeChanged(); r.to > r.from) whole += stroke->step(r).from == stroke->mask.from() && r.from > stroke->mask.from() ? 1 : 0;
      const TickSpan again = grows.set({{std::make_shared<const BrushGain>(stroke), 0, {}}}, what);
      for (size_t i = 0; i < kColumns; ++i)
        if (const double t = kFrom + static_cast<double>(i) * kEach; again.overlaps(t - kEach, t + 2.0 * kEach)) column(grows, i, seen[i], over[i]), ++drawn;
    };
    size_t steps = 0;
    for (int pass = 0; pass < 6; ++pass) {
      for (int k = 0; k <= 24; ++k, ++steps) to(pass % 2 == 0 ? 4.0 + 0.2 * k : 8.8 - 0.2 * k, 700.0 * std::exp2(0.05 * k));
      EqMarks fresh;
      (void)fresh.set({{std::make_shared<const BrushGain>(stroke), 0, {}}}, what);
      size_t differ = 0;
      for (size_t i = 0; i < kColumns; ++i) {
        Column on, above;
        column(fresh, i, on, above);
        differ += on != seen[i] || above != over[i] ? 1 : 0;
      }
      CAPTURE(pass);
      CHECK(differ == 0);
      CHECK(std::fabs(stroke->measure) >= 0.999 * std::fabs(stroke->mask.most()));
      CHECK(std::fabs(stroke->measure) <= 1.1 * std::max(1.0, std::fabs(stroke->mask.most())));
    }
    CHECK(stroke->mask.most() < -5.5);
    CHECK(whole <= 24);  // a few times for each pass, not with every move …
    CHECK(drawn < steps * kColumns / 3);  // … and most of the time a piece of it
  }
}

TEST_CASE("eq marks: a line's: its band and nothing else, its outline at half its gain, less of it over what is loud") {
  for (const double db : {-12.0, 12.0}) {
    CAPTURE(db);
    Turned s;
    s.two();
    (void)s.bell("Pad", 1000.0, db, 1.4);
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
    EqMarks m;
    CHECK_FALSE(m.any());
    Column plain;
    plain.fill(kQuiet);
    CHECK(marked(m, kQuiet, 0.0) == plain);
    const auto shape = std::make_shared<const EqShape>(eq, 48000.0);
    // Off, or another EQ's lines: nothing.
    CHECK(m.set({{shape, 0}}, {MarkLook::Off, false, eq.id}).empty());
    CHECK(m.set({{shape, 0}}, {MarkLook::Outline, true, {}}).empty());
    CHECK_FALSE(m.any());
    const TickSpan all = m.set({{shape, 0}}, {MarkLook::Outline, true, eq.id});
    CHECK(all.overlaps(1e9, 1e9 + 1.0));
    REQUIRE(m.size() == 1);
    CHECK(m.at(0.0, rowAt(1000.0)) > 0.97f);
    CHECK(m.at(0.0, rowAt(60.0)) < 0.02f);
    const Column c = marked(m, kQuiet, 5.0 * static_cast<double>(kBar));
    // Blue for a cut, amber for a boost.
    const uint32_t mid = c[rowAt(1000.0)];
    CHECK((channel(mid, 0) - channel(kQuiet, 0) > channel(mid, 2) - channel(kQuiet, 2)) == (db > 0.0));
    CHECK(differ(mid, kQuiet) > 8);
    CHECK(c[rowAt(60.0)] == kQuiet);
    CHECK(c[rowAt(15000.0)] == kQuiet);
    // Its outline: a line where half of its dB are left, on both sides, all along.
    std::vector<float> lines;
    m.outlines(100.0, 5000.0, [&](const EqMarks::Outline& o) {
      REQUIRE(o.points.size() == 2);
      CHECK(o.points[0].tick == 100.0);
      CHECK(o.points[1].tick == 5000.0);
      CHECK(o.points[0].row == o.points[1].row);
      CHECK_FALSE(o.dynamic);
      CHECK((redOf(o.colour) > blueOf(o.colour)) == (db > 0.0));
      lines.push_back(o.points[0].row);
    });
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] < static_cast<float>(rowAt(1000.0)));
    CHECK(lines[1] > static_cast<float>(rowAt(1000.0)));
    for (const float at : lines) {
      const auto r = static_cast<uint32_t>(at - 0.5f);
      const float a = m.at(0.0, r), b = m.at(0.0, r + 1), share = at - 0.5f - static_cast<float>(r);
      CHECK(a + (b - a) * share == doctest::Approx(0.5).epsilon(0.002));
    }
    // (What it does to a sound: "every track keeps its colour".) Where there is none, the mark is there alone.
    const uint32_t alone = marked(m, kSilent, 0.0)[rowAt(1000.0)];
    CHECK(channel(alone, 3) > 20);
    CHECK(channel(alone, 3) < 120);
    for (int k = 0; k < 3; ++k) CHECK(channel(alone, k) <= channel(alone, 3) + 1);  // premultiplied
    CHECK(marked(m, kSilent, 0.0)[rowAt(60.0)] == kSilent);
  }
}

TEST_CASE("eq marks: a cloud: as much colour as there is of the band's dB, no edge and no step in it; what lies over each other adds up") {
  Turned s;
  s.two();
  const doc::DeviceId id = s.bell("Pad", 1000.0, -12.0, 1.4);
  const auto eqOf = [&](double db) {
    doc::ops::PaintBandEdit e;
    e.band = id, e.gainDb = db;
    const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.trackOf("Pad"), std::span(&e, 1), "EQ Line");
    REQUIRE(r.ok());
    REQUIRE(s.ctx.store().dispatch(r->command).ok());
    return *doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
  };
  // (As strokes, whose gain moves: a line, which is there all the time, has half of it.)
  const auto columnOf = [&](const std::vector<double>& dbs, uint32_t texel, bool line = false) {
    EqMarks m;
    std::vector<EqMarks::Layer> layers;
    doc::DeviceId eq;
    for (const double db : dbs) {
      doc::PaintEq e = eqOf(db);
      eq = e.id;
      if (!line)
        for (doc::PaintBand& b : e.bands) {
          auto lane = std::make_shared<doc::AutomationLane>();
          for (const int64_t t : {int64_t{0}, 64 * kBar}) lane->points.push_back({.tick = t, .value = static_cast<float>(b.gain.position)});
          b.gain.lane = std::move(lane);
        }
      layers.push_back({std::make_shared<const EqShape>(e, 48000.0), 0});
    }
    (void)m.set(std::move(layers), {MarkLook::Cloud, true, eq});
    REQUIRE(m.size() == dbs.size());
    int lines = 0;
    m.outlines(0.0, 1e6, [&](const EqMarks::Outline&) { ++lines; });
    CHECK(lines == 0);
    return marked(m, texel, 4.0 * static_cast<double>(kBar));
  };
  const uint32_t mid = rowAt(1000.0);
  EqMarks shares;  // (how much of its dB is left at a row)
  {
    const doc::PaintEq e = eqOf(-12.0);
    (void)shares.set({{std::make_shared<const EqShape>(e, 48000.0), 0}}, {MarkLook::Outline, true, e.id});
  }
  const Column twelve = columnOf({-12.0}, kSilent);
  const float most = static_cast<float>(channel(twelve[mid], 3)) / shares.at(0.0, mid);
  for (uint32_t r = 0; r < kRows; ++r) {
    CAPTURE(r);
    CHECK(std::fabs(static_cast<float>(channel(twelve[r], 3)) - most * shares.at(0.0, r)) <= 1.0f);
    if (r > 0) CHECK(std::abs(channel(twelve[r], 3) - channel(twelve[r - 1], 3)) <= 0.08f * most + 1.0f);  // (over a silent place it is all there is)
  }
  // Half a dB can just be seen over a sound, 12 dB cannot be missed, and 24 dB leave the sound's own light and dark.
  const auto change = [&](double db, uint32_t texel) { return differ(columnOf({db}, texel)[mid], texel); };
  constexpr uint32_t kOrange = 0xFF3070E0u, kDark = 0xFF0C1C38u;  // (a sound, and the same one a quarter as bright)
  const int half = change(-0.5, kOrange), six = change(-6.0, kOrange), twelveOver = change(-12.0, kOrange);
  MESSAGE("of 255: 0.5 dB " << half << ", 6 dB " << six << ", 12 dB " << twelveOver);
  CHECK(half >= 8);
  CHECK(six > 3 * half);
  CHECK(twelveOver > 60);
  const auto brightness = [](uint32_t t) { return std::max({channel(t, 0), channel(t, 1), channel(t, 2)}); };
  for (const double db : {-24.0, 24.0}) CHECK(brightness(columnOf({db}, kOrange)[mid]) > brightness(columnOf({db}, kDark)[mid]) + (brightness(kOrange) - brightness(kDark)) / 3);
  // The first dBs are well apart: a pass of the brush is one or less. (Over a sound, and over nothing.)
  for (const uint32_t under : {kOrange, kSilent}) {
    CAPTURE(under);
    int last = 0;
    for (const double db : {-0.5, -1.0, -2.0, -3.0}) {
      const int now = change(db, under);
      MESSAGE(db << " dB: " << now << " of 255");
      CHECK(now >= last + 7);
      last = now;
    }
  }
  // Over a faint sound it is less, but always more with every dB. (There the gaps beside it show the mark.)
  for (int last = 0; const double db : {-0.5, -1.0, -2.0, -3.0, -6.0}) CHECK(change(db, kQuiet) > std::exchange(last, change(db, kQuiet)));
  // A line has half of what a stroke has.
  const auto alphaOf = [&](const Column& c) { return channel(c[mid], 3); };
  CHECK(std::abs(2 * alphaOf(columnOf({-12.0}, kSilent, true)) - alphaOf(columnOf({-12.0}, kSilent))) <= 2);
  // Twice 3 dB are 6; a cut and a boost that cancel each other are nothing.
  const Column once = columnOf({-6.0}, kQuiet), twice = columnOf({-3.0, -3.0}, kQuiet), none = columnOf({-6.0, 6.0}, kQuiet);
  for (uint32_t r = 0; r < kRows; ++r) {
    CAPTURE(r);
    CHECK(differ(once[r], twice[r]) <= 2);
    CHECK(differ(none[r], kQuiet) <= 1);
  }
}

namespace {
// The colours of the song's eight tracks, and whose a colour is: the track whose own is nearest to it at any brightness.
struct Whose {
  std::vector<std::string> names;
  std::vector<Rgbf> own;
  std::vector<std::vector<Oklch>> at;  // its own, 0.2 … 1.1 as bright
  explicit Whose(const vtest::Stage& s) {
    std::vector<SourceColours::Source> all;
    for (const VisualizerSource& x : s.port.list)
      if (!x.parent.valid()) all.push_back({x.track, x.rgb}), names.push_back(x.name);
    for (const Oklch& c : SourceColours().assign(all)) {
      const Rgbf o = rgbOf(rampAt(c, 0.5f));
      own.push_back(o), at.emplace_back();
      for (float v = 0.2f; v < 1.11f; v += 0.05f) at.back().push_back(of(o, v));
    }
  }
  static Rgba shaded(Rgbf c, float v) { return packed({std::min(1.0f, c.r * v), std::min(1.0f, c.g * v), std::min(1.0f, c.b * v)}); }
  static Oklch of(Rgba c) { return oklchOf(uint32_t{redOf(c)} << 16 | uint32_t{greenOf(c)} << 8 | blueOf(c)); }
  static Oklch of(Rgbf c, float v) { return of(shaded(c, v)); }
  struct Found {
    size_t first = 0;
    float away = 1e9f, next = 1e9f;  // from its colour; from the next track's
  };
  Found nearest(const Oklch& c) const {
    Found out;
    for (size_t i = 0; i < at.size(); ++i) {
      float d = 1e9f;
      for (const Oklch& o : at[i]) d = std::min(d, distance(o, c));
      if (d < out.away) out = {i, d, out.away};
      else out.next = std::min(out.next, d);
    }
    return out;
  }
  static float turned(const Oklch& a, const Oklch& b) { return std::fabs(std::remainder(a.h - b.h, 360.0f)); }
};
}  // namespace

namespace {
// On the master, over bars 6 to 14: lines of -6 dB at 110 Hz and 6 dB at 9 kHz, strokes of -6 dB (or so many) at 440 Hz and 6 dB at 2.2 kHz.
struct SixDb : Turned {
  static constexpr double kHz[] = {110.0, 9000.0, 440.0, 2200.0};
  static constexpr const char* kName[] = {"line, cut", "line, boost", "stroke, cut", "stroke, boost"};
  explicit SixDb(uint32_t wide = 1100, uint32_t high = 560, double strokes = 6.0, bool dynamic = false) : Turned(wide, high) {
    song();
    show(6, 14);
    ctx.setStartMarker(14 * kBar);
    (void)bellOf(ctx.doc()->master->id, kHz[0], -6.0, 1.4);
    (void)bellOf(ctx.doc()->master->id, kHz[1], 6.0, 1.4);
    hold(PlotMode::EqBrush);
    PaintSettings p = w->tools().settings();
    p.dynamic = dynamic;
    w->tools().setSettings(p);
    const double bar = static_cast<double>(kBar);
    for (const size_t k : {2u, 3u}) {
      brushOf(strokes, 44.0, 0.7, k == 3);
      d.down(flatAt(6.2 * bar, kHz[k]));
      for (int i = 1; i <= 40; ++i) d.move(flatAt((6.2 + 7.6 * i / 40.0) * bar, kHz[k]));
      d.up(flatAt(13.8 * bar, kHz[k]));
      landed();
    }
    hold(PlotMode::Find);
    settle(0.3);
    d.leave();
  }
};
}  // namespace

TEST_CASE("eq marks: every track keeps its colour under them: 6 dB move no hue by 25 degrees, and none is nearer to another track's") {
  SixDb s;
  const Whose who(s);
  REQUIRE(who.own.size() == 8);
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.ctx.doc()->master->id);
  for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline}) {
    EqMarks m;
    (void)m.set({{std::make_shared<const EqShape>(eq, 48000.0), 0}}, {look, false, eq.id});
    REQUIRE(m.size() == 4);
    for (size_t k = 0; k < 4; ++k) {
      float most = 0.0f;
      for (size_t i = 0; i < who.own.size(); ++i)
        for (const float bright : {1.0f, 0.7f, 0.5f, 0.3f}) {
          CAPTURE(who.names[i]);
          CAPTURE(bright);
          CAPTURE(std::string(SixDb::kName[k]));
          const bool hue = Whose::of(who.own[i], 1.0f).C > 0.08f;  // (the grey and the beige track have none that could turn)
          const Rgba was = Whose::shaded(who.own[i], bright), is = marked(m, was, 10.0 * static_cast<double>(kBar))[rowAt(SixDb::kHz[k])];
          CHECK(differ(is, was) >= (bright == 1.0f ? k < 2 ? 5 : 10 : 1));  // (and it is seen)
          const float turned = hue ? Whose::turned(Whose::of(is), Whose::of(was)) : 0.0f;
          most = std::max(most, turned);
          CHECK(turned < 25.0f);
          const size_t nearest = who.nearest(Whose::of(is)).first;
          CAPTURE(who.names[nearest]);
          CHECK(nearest == i);
        }
      MESSAGE(std::string(look == MarkLook::Cloud ? "cloud, " : "outline, ") << SixDb::kName[k] << ": at most " << most << " degrees");
    }
  }
}

namespace {
// How far apart two colours are to the eye: CIEDE2000. 1 is just seen side by side, 3 at a glance.
double seen(Rgba a, Rgba b) {
  struct Lab { double L, a, b; };
  const auto lab = [](Rgba c) {
    const auto lin = [](uint32_t v) { const double x = v / 255.0; return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4); };
    const double r = lin(redOf(c)), g = lin(greenOf(c)), u = lin(blueOf(c));
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    const double x = f((0.4124 * r + 0.3576 * g + 0.1805 * u) / 0.95047), y = f(0.2126 * r + 0.7152 * g + 0.0722 * u), z = f((0.0193 * r + 0.1192 * g + 0.9505 * u) / 1.08883);
    return Lab{116.0 * y - 16.0, 500.0 * (x - y), 200.0 * (y - z)};
  };
  constexpr double kRad = 3.14159265358979 / 180.0;
  const Lab p = lab(a), q = lab(b);
  const auto seventh = [](double c) { return std::sqrt(std::pow(c, 7.0) / (std::pow(c, 7.0) + std::pow(25.0, 7.0))); };
  const double grow = 1.0 + 0.5 * (1.0 - seventh(0.5 * (std::hypot(p.a, p.b) + std::hypot(q.a, q.b))));
  const double c1 = std::hypot(grow * p.a, p.b), c2 = std::hypot(grow * q.a, q.b);
  const auto hue = [&](const Lab& x, double c) { const double h = c == 0.0 ? 0.0 : std::atan2(x.b, grow * x.a) / kRad; return h < 0.0 ? h + 360.0 : h; };
  const double h1 = hue(p, c1), h2 = hue(q, c2), turn = c1 * c2 == 0.0 ? 0.0 : std::remainder(h2 - h1, 360.0);
  const double dL = q.L - p.L, dC = c2 - c1, dH = 2.0 * std::sqrt(c1 * c2) * std::sin(0.5 * turn * kRad);
  const double L = 0.5 * (p.L + q.L), C = 0.5 * (c1 + c2), h = c1 * c2 == 0.0 ? h1 + h2 : h1 + 0.5 * turn;
  const double T = 1.0 - 0.17 * std::cos((h - 30.0) * kRad) + 0.24 * std::cos(2.0 * h * kRad) + 0.32 * std::cos((3.0 * h + 6.0) * kRad) - 0.20 * std::cos((4.0 * h - 63.0) * kRad);
  const double sL = 1.0 + 0.015 * (L - 50.0) * (L - 50.0) / std::sqrt(20.0 + (L - 50.0) * (L - 50.0)), sC = 1.0 + 0.045 * C, sH = 1.0 + 0.015 * C * T;
  const double around = std::remainder(h - 275.0, 360.0) / 25.0, rT = -std::sin(60.0 * std::exp(-around * around) * kRad) * 2.0 * seventh(C);
  const double l = dL / sL, c = dC / sC, x = dH / sH;
  return std::sqrt(std::max(0.0, l * l + c * c + x * x + rT * c * x));
}
}  // namespace

TEST_CASE("eq marks: in Flat a stroke of half a dB is seen over every track's colour, loud and quiet; an EQ line is no more than in the picture") {
  CHECK(seen(rgba(255, 0, 0), rgba(255, 0, 0)) == 0.0);
  CHECK(seen(rgba(0, 0, 0), rgba(255, 255, 255)) == doctest::Approx(100.0).epsilon(0.001));
  CHECK(seen(rgba(255, 0, 0), rgba(0, 0, 255)) == doctest::Approx(52.88).epsilon(0.002));
  const double at = 10.0 * static_cast<double>(kBar);
  // (how much of the ink there is: a sixth, a quarter, 0.46, never more than 0.55)
  for (const auto& [db, amount] : {std::pair{0.5, 0.17}, std::pair{1.0, 0.27}, std::pair{3.0, 0.46}, std::pair{6.0, 0.53}, std::pair{18.0, 0.55}}) {
    CAPTURE(db);
    SixDb s(1100, 560, db);
    const Whose who(s);
    REQUIRE(who.own.size() == 8);
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.ctx.doc()->master->id);
    for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline}) {
      EqMarks m, bare;
      const auto shape = std::make_shared<const EqShape>(eq, 48000.0);
      (void)m.set({{shape, 0}}, {look, false, eq.id});
      (void)bare.set({{shape, 0}}, {look, false, {}});  // (without the lines)
      REQUIRE(m.size() == 4);
      REQUIRE(bare.size() == 2);
      Column layer, alone;
      for (const size_t k : {2u, 3u}) {
        double least = 1e9, onLand = 1e9;
        for (size_t i = 0; i < who.own.size(); ++i)
          for (const float bright : {1.0f, 0.7f, 0.5f, 0.3f}) {
            CAPTURE(who.names[i]);
            CAPTURE(bright);
            CAPTURE(std::string(SixDb::kName[k]));
            const Rgba was = Whose::shaded(who.own[i], bright);
            const uint32_t row = rowAt(SixDb::kHz[k]), is = marked(m, was, at, &layer)[row];
            const double d = seen(was, laid(layer[row], is));
            CHECK(d >= 3.0);
            least = std::min(least, d), onLand = std::min(onLand, seen(was, is));
          }
        MESSAGE(std::string(look == MarkLook::Cloud ? "cloud, " : "outline, ") << std::string(SixDb::kName[k]) << ", " << db << " dB: at least " << least << " in Flat, " << onLand << " without the layer");
        // Whatever colour a track has: also that of the ink itself, blue and gold.
        double worst = 1e9;
        int worstHue = 0;
        for (int hue = 0; hue < 360; hue += 15)
          for (const float L : {0.66f, 0.76f, 0.86f})
            for (const float C : {0.10f, 0.15f})
              for (const float bright : {1.0f, 0.7f, 0.5f, 0.3f}) {
                const Rgba was = Whose::shaded(rgbOf({L, C, static_cast<float>(hue)}), bright);
                const uint32_t row = rowAt(SixDb::kHz[k]), is = marked(m, was, at, &layer)[row];
                if (const double d = seen(was, laid(layer[row], is)); d < worst) worst = d, worstHue = hue;
              }
        MESSAGE("over any colour at least " << worst << ", at hue " << worstHue);
        CHECK(worst >= 2.0);
      }
      (void)marked(m, kQuiet, at, &layer), (void)marked(bare, kQuiet, at, &alone);
      for (const size_t k : {2u, 3u}) {
        const uint32_t ink = layer[rowAt(SixDb::kHz[k])];
        if (look == MarkLook::Cloud) CHECK((ink >> 24) / 255.0 == doctest::Approx(amount).epsilon(0.06));
        CHECK((channel(ink, 2) > channel(ink, 0)) == (k == 2));  // (blue; amber)
      }
      for (uint32_t r = 0; r < kRows; ++r) CHECK((layer[r] >> 24) == (alone[r] >> 24));  // (a line puts nothing into it)
      (void)marked(m, kQuiet, 15.0 * static_cast<double>(kBar), &layer);  // (after them there are lines alone)
      CHECK(layer == Column{});
    }
  }
}

TEST_CASE("eq marks: in Flat a dynamic stroke is seen where it was painted before it ever acted, in stripes") {
  SixDb s(1100, 560, 3.0, true);
  const Whose who(s);
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.ctx.doc()->master->id);
  EqMarks m;
  (void)m.set({{std::make_shared<const EqShape>(eq, 48000.0), 0}}, {MarkLook::Cloud, false, {}});
  REQUIRE(m.size() == 2);
  for (const size_t k : {2u, 3u}) {
    const uint32_t row = rowAt(SixDb::kHz[k]);
    double least = 1e9;
    int thin = 255, full = 0;
    for (size_t i = 0; i < who.own.size(); ++i)
      for (const float bright : {1.0f, 0.7f, 0.5f, 0.3f}) {
        CAPTURE(who.names[i]);
        CAPTURE(bright);
        const Rgba was = Whose::shaded(who.own[i], bright);
        double sum = 0.0;
        for (int n = 0; n < 14; ++n) {  // (over one of the stripes, along the song)
          Column layer;
          const uint32_t is = marked(m, was, 10.0 * static_cast<double>(kBar) + n * kC, &layer)[row];
          sum += seen(was, laid(layer[row], is)) / 14.0;
          thin = std::min(thin, static_cast<int>(layer[row] >> 24)), full = std::max(full, static_cast<int>(layer[row] >> 24));
        }
        CHECK(sum >= 3.0);
        least = std::min(least, sum);
      }
    MESSAGE(std::string(SixDb::kName[k]) << ", dynamic, 3 dB, never acted: at least " << least << "; its ink " << thin << " to " << full << " of 255");
    CHECK(full > 1.8 * thin);
    CHECK(thin > 40);
  }
}

TEST_CASE("visualizer marks: a stroke of half a dB in the flat picture is seen over loud sound, whoever's it is") {
  SixDb s(1500, 700, 0.5);
  const Whose who(s);
  const PrintPane& pane = s.w->print();
  const IRect plot = pane.plotRect();
  s.w->setMarks(MarkLook::Off);
  s.settle(0.3);
  s.d.leave();
  const Image off = s.picture();
  CHECK(pane.picture().strokeColumns() == 0);
  s.w->setMarks(MarkLook::Cloud);
  s.settle(0.3);
  s.d.leave();
  const Image on = s.picture();
  CHECK(pane.picture().strokeColumns() > 0);
  int tracks = 0;
  for (const size_t k : {2u, 3u}) {
    std::vector<std::vector<double>> far(who.own.size());
    for (double hz = SixDb::kHz[k] / 1.12; hz < SixDb::kHz[k] * 1.12; hz *= 1.01) {
      const auto y = static_cast<uint32_t>(pane.yOfRow(dsp::sourceRowOf(static_cast<float>(hz))));
      for (auto x = static_cast<uint32_t>(s.flatAt(6.6 * static_cast<double>(kBar), hz).x); x < static_cast<uint32_t>(s.flatAt(13.4 * static_cast<double>(kBar), hz).x); ++x) {
        const uint8_t *a = off.pixel(x, y), *b = on.pixel(x, y);
        if (std::max({a[0], a[1], a[2]}) < 128) continue;
        const Rgba was = rgba(a[0], a[1], a[2]);
        const auto [i, away, next] = who.nearest(Whose::of(was));
        if (away < 0.05f && away < 0.33f * next) far[i].push_back(seen(was, rgba(b[0], b[1], b[2])));
      }
    }
    for (size_t i = 0; i < far.size(); ++i) {
      std::vector<double>& v = far[i];
      if (v.size() < 60) continue;
      ++tracks;
      std::sort(v.begin(), v.end());
      CAPTURE(who.names[i]);
      MESSAGE(SixDb::kName[k] << ", half a dB over " << who.names[i] << ": " << v.size() << " loud places, half of them changed by " << v[v.size() / 2] << ", nine in ten by " << v[v.size() / 10]);
      CHECK(v[v.size() / 2] >= 3.0);
    }
  }
  CHECK(tracks >= 4);
  // Gone, the layer is empty again, and the picture what it was.
  while (!doc::paintEq(*s.ctx.doc(), s.ctx.doc()->master->id)->bands.empty() && s.ctx.store().undo()) {}
  s.settle(0.3);
  CHECK(pane.picture().strokeColumns() == 0);
  CHECK(plot.w > 0);
}

TEST_CASE("visualizer marks: strokes go over from what they are in Flat to what they are on the land in the first degrees, without a jump") {
  SixDb s(1100, 560);
  s.w->setMarks(MarkLook::Cloud);
  s.to("turned");  // (the first time the heights are made)
  s.to("flat");
  s.d.leave();
  s.settle(0.1);
  const Image flat = s.picture();
  // Out of Flat by a hair, then degree by degree: the picture round the middle of a stroke.
  const Vec2 mid[2] = {s.flatAt(10.0 * static_cast<double>(kBar), SixDb::kHz[2]), s.flatAt(10.0 * static_cast<double>(kBar), SixDb::kHz[3])};
  const auto mean = [&](const Image& i, Vec2 at) {
    std::array<double, 3> sum{};
    for (int y = -7; y <= 7; ++y)
      for (int x = -150; x <= 150; ++x)
        for (size_t c = 0; c < 3; ++c) sum[c] += i.pixel(static_cast<uint32_t>(static_cast<int>(at.x) + x), static_cast<uint32_t>(static_cast<int>(at.y) + y))[c] / (15.0 * 301.0);
    return rgba(static_cast<uint8_t>(sum[0]), static_cast<uint8_t>(sum[1]), static_cast<uint8_t>(sum[2]));
  };
  Rgba last[2] = {mean(flat, mid[0]), mean(flat, mid[1])};
  double most = 0.0, all[2] = {};
  int looks = 0;
  s.d.setFrameRate(480.0);
  const uint64_t made = s.w->print().picture().stats().columns, sent = s.w->print().picture().stats().uploads;
  s.press("turned");
  for (int i = 0; i < 400 && s.turn().pose().pitch > 78.0f; ++i) {
    const float before = s.turn().pose().pitch;
    s.d.advance(1.0 / 480.0);
    const Image img = s.picture();
    if (s.turn().pose().pitch == before) continue;
    ++looks;
    for (size_t k = 0; k < 2; ++k) {
      const Rgba is = mean(img, mid[k]);
      const double step = seen(last[k], is);
      CAPTURE(s.turn().pose().pitch);
      CHECK(step < 3.0);
      most = std::max(most, step), all[k] = std::max(all[k], seen(mean(flat, mid[k]), is)), last[k] = is;
    }
  }
  MESSAGE(looks << " looks in the first ten degrees: the largest step " << most << ", all the way " << all[0] << " and " << all[1]);
  CHECK(looks >= 20);
  CHECK(all[0] > 1.5);  // (it did go over)
  CHECK(all[1] > 1.5);
  CHECK(s.w->print().picture().stats().columns == made);  // (no picture is made again for it)
  CHECK(s.w->print().picture().stats().uploads == sent);
}

TEST_CASE("visualizer marks: every track keeps its colour in the picture, on the land and in Flat under a line") {
  SixDb s(1500, 700);
  const Whose who(s);
  const IRect plot = s.w->print().plotRect();
  for (const char* view : {"flat", "turned"}) {
    s.to(view);
    s.w->setMarks(MarkLook::Off);
    // The grey and the beige track have the colour that two others blend to where they meet: theirs is only what they have there when they are
    // shown alone.
    std::vector<Image> only(who.own.size());
    for (size_t i = 0; i < only.size(); ++i) {
      if (Whose::of(who.own[i], 1.0f).C > 0.08f) continue;
      s.alone(who.names[i].c_str());
      s.d.leave();
      s.settle(2.0);
      only[i] = s.picture();
      s.alone(who.names[i].c_str());
    }
    s.d.leave();
    s.settle(2.0);
    const Image off = s.picture();
    for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline}) {
      s.w->setMarks(look);
      s.settle(0.3);
      s.d.leave();
      const Image on = s.picture();
      std::vector<std::vector<float>> moved(who.own.size());
      std::vector<int> kept(who.own.size(), 0);
      for (int32_t y = plot.y; y < plot.bottom(); ++y)
        for (int32_t x = plot.x; x < plot.right(); ++x) {
          const uint8_t *a = off.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), *b = on.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
          if (view[0] == 'f' && std::min(std::fabs(static_cast<float>(y) - s.flatAt(0.0, SixDb::kHz[0]).y), std::fabs(static_cast<float>(y) - s.flatAt(0.0, SixDb::kHz[1]).y)) > 45.0f) continue;  // (a stroke is blue or amber there)
          if (std::max({a[0], a[1], a[2]}) < 77 || std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}) < 5) continue;
          const Oklch was = Whose::of(rgba(a[0], a[1], a[2])), is = Whose::of(rgba(b[0], b[1], b[2]));
          const auto [i, away, next] = who.nearest(was);
          if (away > 0.05f || away > 0.33f * next) continue;  // (a blend of two, a rule, a curve: it did not say whose it is before either)
          if (const Image& o = only[i]; !o.rgba.empty()) {
            const uint8_t* const c = o.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
            if (2 * std::max({c[0], c[1], c[2]}) < std::max({a[0], a[1], a[2]}) || who.nearest(Whose::of(rgba(c[0], c[1], c[2]))).first != i) continue;
          }
          moved[i].push_back(Whose::turned(was, is));
          kept[i] += who.nearest(is).first == i ? 1 : 0;
        }
      for (size_t i = 0; i < moved.size(); ++i) {
        CAPTURE(who.names[i]);
        CAPTURE(std::string(view));
        std::vector<float>& v = moved[i];
        if (v.size() < 200) {
          MESSAGE(std::string(view) << (look == MarkLook::Cloud ? ", cloud, " : ", outline, ") << who.names[i] << ": only " << v.size() << " places");
          continue;
        }
        std::sort(v.begin(), v.end());
        // (Outline: one place in five may be of the lines themselves, which are blue and amber. What is between them keeps its colour.)
        const size_t most = look == MarkLook::Cloud ? 95 : 80;
        const float half = v[v.size() / 2], nearly = v[v.size() * most / 100], own = static_cast<float>(kept[i]) / static_cast<float>(v.size());
        MESSAGE(std::string(view) << (look == MarkLook::Cloud ? ", cloud, " : ", outline, ") << who.names[i] << ": " << v.size() << " places, half within " << half << ", " << most << " % within " << nearly << " degrees, still its own " << own);
        if (Whose::of(who.own[i], 1.0f).C > 0.08f) CHECK(nearly < 25.0f);  // (the grey and the beige track have no hue that could turn)
        CHECK(own > (look == MarkLook::Cloud ? 0.95f : 0.8f));
      }
    }
  }
}

TEST_CASE("eq marks: contours: the lightest stroke and the lightest line have one too") {
  for (const double db : {-0.5, 0.5, -1.0, -2.0}) {
    CAPTURE(db);
    Turned s;
    s.two();
    s.show(0, 16);
    s.alone("Pad");
    s.hold(PlotMode::EqBrush);
    s.brushOf(std::fabs(db), 30.0, 0.5, db > 0.0);
    const double bar = static_cast<double>(kBar);
    s.d.click(s.flatAt(8.0 * bar, 500.0));
    s.landed();
    (void)s.bell("Pad", 4000.0, db, 1.0);
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
    EqMarks m;
    (void)m.set({{std::make_shared<const EqShape>(eq, 48000.0), 0}}, {MarkLook::Contours, false, eq.id});
    REQUIRE(m.size() == 2);
    CHECK(std::fabs(m.at(8.0 * bar, static_cast<uint32_t>(dsp::sourceRowOf(500.0f)))) > 0.0f);
    const auto between = [&](double tick, float hz0, float hz1) {
      const auto low = static_cast<float>(dsp::sourceRowOf(hz0)), high = static_cast<float>(dsp::sourceRowOf(hz1));
      int n = 0;
      m.outlines(tick, tick + 1.0, [&](const EqMarks::Outline& o) { n += o.points.front().row > low && o.points.front().row < high ? 1 : 0; });
      return n;
    };
    CHECK(between(8.0 * bar, 250.0f, 1000.0f) >= 2);  // below and above its middle
    CHECK(between(2.0 * bar, 250.0f, 1000.0f) == 0);
    CHECK(between(2.0 * bar, 2000.0f, 8000.0f) >= 2);
  }
}

// Hills and hollows in each other's way: the pieces of a line find each other, whatever else runs beside them.
TEST_CASE("eq marks: contours: every line comes back to where it began or ends at the edge of what was looked at") {
  uint32_t seed = 7;
  const auto next = [&](double a, double b) { return a + (b - a) * static_cast<double>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0; };
  size_t closed = 0, open = 0;
  for (int round = 0; round < 6; ++round) {
    struct Hill {
      double at, row, wide, high, db;
    };
    std::vector<Hill> hills;
    for (int i = 0; i < 4 + 6 * round; ++i) hills.push_back({next(0.0, 20000.0), next(-20.0, 1040.0), next(300.0, 2500.0), next(12.0, 90.0), next(-14.0, 14.0)});
    std::vector<double> ticks;
    for (double t = 0.0; t < 20000.0; t += next(20.0, 300.0)) ticks.push_back(t);
    std::vector<Contour> lines;
    traceHeights(ticks, [&](double t, float* out) {
      for (uint32_t r = 0; r < kRows; ++r) {
        double db = 0.0;
        for (const Hill& h : hills) db += h.db * std::exp(-std::pow((t - h.at) / h.wide, 2.0) - std::pow((r + 0.5 - h.row) / h.high, 2.0));
        out[r] = static_cast<float>(db);
      }
    }, [](float most, std::vector<float>& out) { for (float l = 0.9f; l < most; l += 1.0f) out.push_back(l); }, lines);
    REQUIRE_FALSE(lines.empty());
    const auto edge = [&](const OutlinePoint& p) { return p.tick == ticks.front() || p.tick == ticks.back() || p.row == 0.5f || p.row == static_cast<float>(kRows) - 0.5f; };
    size_t loose = 0;
    for (const Contour& c : lines) {
      const bool whole = c.path.front().tick == c.path.back().tick && c.path.front().row == c.path.back().row;
      ++(whole ? closed : open);
      if (!whole && !(edge(c.path.front()) && edge(c.path.back()))) ++loose;
    }
    CHECK(loose == 0);
  }
  CHECK(closed > 20);
  CHECK(open > 20);
}

TEST_CASE("eq marks: contours: lines of equal gain, closed round a hill; what is the same all along runs straight up to it") {
  // Two round hills of 5 and 2.6 dB on flat ground, and a hole beside them.
  std::vector<double> ticks;
  for (int i = 0; i <= 200; ++i) ticks.push_back(100.0 * i);
  const auto height = [](double t, double row) {
    const auto hill = [&](double t0, double r0, double most) { return most * std::exp(-std::pow((t - t0) / 1500.0, 2.0) - std::pow((row - r0) / 20.0, 2.0)); };
    return hill(5000.0, 100.0, 5.0) + hill(14000.0, 100.0, 2.6) + hill(10000.0, 280.0, -3.0);
  };
  std::vector<Contour> lines;
  traceHeights(ticks, [&](double t, float* out) {
    for (uint32_t r = 0; r < kRows; ++r) out[r] = static_cast<float>(height(t, r + 0.5));
  }, [](float most, std::vector<float>& at) {
    for (float l = 0.9f; l < most; l += 1.0f) at.push_back(l);
  }, lines);
  int up = 0, down = 0;
  for (const Contour& c : lines) {
    (c.level > 0.0f ? up : down) += 1;
    REQUIRE(c.path.size() >= 3);  // (the topmost one of a hill may be next to nothing)
    CHECK(c.path.front().tick == c.path.back().tick);
    CHECK(c.path.front().row == c.path.back().row);
    for (const OutlinePoint& q : c.path) CHECK(height(q.tick, static_cast<double>(q.row)) == doctest::Approx(c.level).epsilon(0.05));
  }
  CHECK(up == 5 + 2);
  CHECK(down == 3);
  // A line of 4 dB with a stroke over it: each has its own, the line fewer of them, and straight through.
  Turned s;
  s.two();
  s.show(0, 16);
  s.alone("Pad");
  (void)s.bell("Pad", 500.0, -4.0, 1.0);
  s.hold(PlotMode::EqBrush);
  s.brushOf(6.0, 30.0, 0.5);
  const double bar = static_cast<double>(kBar);
  s.d.click(s.flatAt(8.0 * bar, 500.0));
  s.landed();
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
  EqMarks m;
  (void)m.set({{std::make_shared<const EqShape>(eq, 48000.0), 0}}, {MarkLook::Contours, false, eq.id});
  REQUIRE(m.size() == 2);
  const float middle = static_cast<float>(dsp::sourceRowOf(500.0f));
  const auto crossed = [&](double tick) {  // how many lines a pointer would cross on the way out from the middle
    int n = 0;
    m.outlines(tick, tick + 1.0, [&](const EqMarks::Outline& o) {
      CHECK(blueOf(o.colour) > redOf(o.colour));
      n += o.points.front().row > middle ? 1 : 0;
    });
    return n;
  };
  CHECK(crossed(2.0 * bar) == 2);    // 1 and 3
  CHECK(crossed(14.0 * bar) == 2);
  CHECK(crossed(8.0 * bar) == 2 + 6);
  // The same again is not traced again; and the picture under the lines is as it was.
  Column plain;
  plain.fill(kQuiet);
  CHECK(marked(m, kQuiet, 8.0 * bar) == plain);
}

TEST_CASE("eq marks: a stroke's: from its first tick to its last; only what is another one is made again") {
  Turned s;
  s.two();
  s.show(0, 16);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 30.0, 0.5);
  const double bar = static_cast<double>(kBar);
  s.d.click(s.flatAt(4.0 * bar, 500.0));
  s.d.click(s.flatAt(9.0 * bar, 3000.0));
  s.landed();
  const auto shapeOf = [&] { return std::make_shared<const EqShape>(*doc::paintEq(*s.ctx.doc(), s.trackOf("Pad")), 48000.0); };
  const auto two = shapeOf();
  const std::vector<doc::PaintedStroke> k = s.strokesOf("Pad");
  REQUIRE(k.size() == 2);
  EqMarks m;
  const TickSpan both = m.set({{two, 0}}, {MarkLook::Outline, false, {}});
  CHECK(both.from == static_cast<double>(k[0].from));
  CHECK(both.to == static_cast<double>(k[1].to));
  CHECK(m.size() == 2);
  CHECK(m.at(4.0 * bar, rowAt(500.0)) > 0.9f);
  CHECK(m.at(9.0 * bar, rowAt(500.0)) < 0.05f);
  Column plain;
  plain.fill(kQuiet);
  CHECK(marked(m, kQuiet, static_cast<double>(k[0].from) - 3.0 * kC) == plain);
  CHECK(marked(m, kQuiet, static_cast<double>(k[0].to) + 3.0 * kC) == plain);
  CHECK(differ(marked(m, kQuiet, 4.0 * bar)[rowAt(500.0)], kQuiet) > 8);
  // Its outline goes all the way round it, where half is left, and ends in a point where it grows out of nothing.
  int rounds = 0;
  m.outlines(0.0, 1e9, [&](const EqMarks::Outline& o) {
    ++rounds;
    REQUIRE(o.points.size() > 6);
    CHECK(o.points.front().tick == o.points.back().tick);
    CHECK(o.points.front().row == o.points.back().row);
    const doc::PaintedStroke& of = k[static_cast<size_t>(rounds - 1)];
    float low = 1e9f, high = 0.0f;
    for (const OutlinePoint& q : o.points) {
      CHECK(q.tick > static_cast<double>(of.from));
      CHECK(q.tick < static_cast<double>(of.to));
      low = std::min(low, q.row), high = std::max(high, q.row);
      const auto r = static_cast<uint32_t>(std::max(0.0f, q.row - 0.5f));
      CHECK(std::max(m.at(q.tick, r), m.at(q.tick, r + 1)) > 0.4f);
      CHECK(std::min(m.at(q.tick, r), m.at(q.tick, r + 1)) < 0.6f);
    }
    CHECK(low < static_cast<float>(rowAt(rounds == 1 ? 500.0 : 3000.0)) - 8.0f);
    CHECK(high > static_cast<float>(rowAt(rounds == 1 ? 500.0 : 3000.0)) + 8.0f);
    CHECK(static_cast<float>(rowAt(rounds == 1 ? 500.0 : 3000.0)) == doctest::Approx(o.points.front().row).epsilon(0.02));
  });
  CHECK(rounds == 2);
  // Cut off at the ends of what is looked at.
  m.outlines(4.0 * bar, 5.0 * bar, [&](const EqMarks::Outline& o) {
    for (const OutlinePoint& q : o.points) CHECK(q.tick >= 4.0 * bar);
    CHECK(o.points.front().tick == 4.0 * bar);
    CHECK(o.points.back().tick == 4.0 * bar);
  });
  // Shorter than a column of a long range: it is there all the same.
  {
    Column c;
    c.fill(kQuiet);
    const double wide = 64.0 * kC, node = std::floor(4.0 * bar / wide);
    Column layer{};
    bool strokes = false;
    (void)m.over(node * wide, (node + 1.0) * wide, c.data(), layer.data(), strokes);
    CHECK(strokes);
    CHECK(differ(c[rowAt(500.0)], kQuiet) > 5);
  }
  // The same again, and the same EQ read anew: nothing to be done. One stroke gone: its ticks alone.
  CHECK(m.set({{two, 0}}, {MarkLook::Outline, false, {}}).empty());
  CHECK(m.set({{shapeOf(), 0}}, {MarkLook::Outline, false, {}}).empty());
  s.d.click(s.flatAt(9.0 * bar, 3000.0), mod::kNone, PointerButton::Right);
  REQUIRE(s.strokesOf("Pad").size() == 1);
  const TickSpan gone = m.set({{shapeOf(), 0}}, {MarkLook::Outline, false, {}});
  CHECK(gone.from == static_cast<double>(k[1].from));
  CHECK(gone.to == static_cast<double>(k[1].to));
  CHECK(m.size() == 1);
}

TEST_CASE("eq marks: a dynamic one is hollow, its outline broken, and filled as far as it worked") {
  struct Work final : BandMotion {
    doc::DeviceId band;
    float db = 0.0f;
    uint64_t n = 1;
    size_t at(uint32_t source, double, std::span<BandMove> out) const override {
      if (source != 5 || db == 0.0f) return 0;
      out[0] = {band, db};
      return 1;
    }
    uint64_t stamp() const noexcept override { return n; }
  } work;
  Turned s;
  s.two();
  work.band = s.bell("Pad", 1000.0, -12.0, 1.4);
  const auto marksOf = [&](EqMarks& m) {
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
    (void)m.set({{std::make_shared<const EqShape>(eq, 48000.0), 5}}, {MarkLook::Outline, false, eq.id});
    REQUIRE(m.size() == 1);
  };
  EqMarks still, moves;
  still.setMotion(&work), moves.setMotion(&work);
  marksOf(still);
  CHECK_FALSE(still.answers());
  s.dynamic(s.trackOf("Pad"), work.band, -12.0);
  marksOf(moves);
  CHECK(moves.answers());
  const uint32_t mid = rowAt(1000.0);
  const auto tint = [&](EqMarks& m) { return differ(marked(m, kQuiet, 0.0)[mid], kQuiet); };
  const int full = tint(still), none = tint(moves);
  const uint32_t idle = moves.did(0.0, kC);
  CHECK(none * 3 < full);
  CHECK(none > 0);
  work.db = -6.0f;
  CHECK(moves.did(0.0, kC) != idle);
  // Half of its dB: filled from its middle outwards, not all the way. All of it: to its outline.
  uint32_t nearEdge = mid;  // where 60 % of its dB are left
  while (still.at(0.0, nearEdge) > 0.6f) ++nearEdge;
  const auto tintAt = [&](EqMarks& m, uint32_t row) { return differ(marked(m, kQuiet, 0.0)[row], kQuiet); };
  CHECK(tint(moves) > full);  // (more than a still one: the picture need not show it otherwise)
  CHECK(tintAt(moves, nearEdge) * 3 < tintAt(still, nearEdge));
  work.db = -12.0f;
  CHECK(tint(moves) > full);
  CHECK(tintAt(moves, nearEdge) > tintAt(still, nearEdge));
  int broken = 0;
  moves.outlines(0.0, kC, [&](const EqMarks::Outline& o) { broken += o.dynamic ? 1 : 0; });
  CHECK(broken == 2);
}

TEST_CASE("visualizer marks: a dynamic line is full where its band worked, in every view, on a track and on the master") {
  for (const bool master : {false, true}) {
    CAPTURE(master);
    Turned s;
    const Tapped tap(s);
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(12 * kBar);
    if (!master) s.alone("Pad");
    const doc::TrackId on = master ? s.ctx.doc()->master->id : s.trackOf("Pad");
    CHECK(s.w->target().track == on);
    // At a pitch and at three moments before which nothing stands in 3D: of the bars that are played below, and of one that is not.
    const double bar = static_cast<double>(kBar);
    s.to("turned");
    std::array<double, 3> at{};
    double hz = 16000.0;
    for (; hz > 30.0; hz /= 1.03) {
      size_t found = 0;
      for (const double from : {7.0, 9.0, 5.0}) {  // (far back it fades: the last one is looked at in the flat picture)
        double b = from + 0.2;
        while (b < from + 1.5 && !inSight(s, b * bar, hz)) b += 0.1;
        if (b < from + 1.5) at[found++] = b * bar;
      }
      if (found == at.size()) break;
    }
    REQUIRE(hz > 30.0);
    s.to("flat");
    const doc::DeviceId line = s.bellOf(on, hz, 12.0, 1.4);  // (a cut is as blue as the Pad)
    s.dynamic(on, line, 12.0);
    EqMarks& m = const_cast<PrintPicture&>(s.w->print().picture()).marking();
    REQUIRE(m.size() == 1);
    CHECK(m.answers());
    // Two bars at work, then two at rest.
    tap.play(s, line, 7.0, 9.0, 1.0f);
    tap.play(s, line, 9.0, 11.0, 0.002f);  // (as good as nothing; a tap that is silent for 2 s is not read on)
    s.settle(0.3);
    for (const char* view : {"flat", "turned"}) {
      CAPTURE(std::string(view));
      s.to(view);
      s.d.leave();
      s.settle(0.3);
      const Image with = s.picture();
      s.press("marks");
      s.d.leave();
      s.settle(0.3);
      const Image without = s.picture();
      s.press("marks");
      const auto light = [&](double tick) { return lighter(without, with, around(view[0] == 'f' ? s.flatAt(tick, hz) : s.turn().onLand(tick, hz), 3)); };
      // (Flat: over a stripe of its cloud and what is between two, 14 columns.)
      const auto even = [&](double tick) {
        const int n = view[0] == 'f' ? 14 : 1;
        double sum = 0.0;
        for (int i = 0; i < n; ++i) sum += light(tick + i * s.w->print().picture().columnTicks());
        return sum / n;
      };
      const double worked = even(at[0]), rested = even(at[1]), unknown = even(at[2]);
      MESSAGE(std::string(master ? "master, " : "track, ") << std::string(view) << " at " << hz << " Hz: worked " << worked << ", rested " << rested << ", never played " << unknown);
      CHECK(rested > 1.0);
      if (view[0] == 'f') {
        CHECK(worked > 2.0 * rested);
        CHECK(std::fabs(unknown - rested) < 0.1 * worked);
        continue;
      }
      // On the land what it did is there without a mark too: there the band's own coat says it (VS.10), and the stronger of the two stays.
      s.w->setMarks(MarkLook::Outline);  // (which has a coat; a cloud's veil is beside it)
      s.settle(0.1);
      const auto coat = [&](double tick) {
        std::vector<float> h(kRows);
        TurnView::Coat c;
        (void)s.turn().slice(static_cast<int64_t>(std::floor(tick / (s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns())))), h.data(), c);
        return c.strong[rowAt(hz) / (kRows / TurnView::kMaskCells)];
      };
      CHECK(coat(at[1]) > 0.02f);  // (a hint of a colour: the tracks keep theirs)
      CHECK(coat(at[0]) > 2.0f * coat(at[1]));
      s.w->setMarks(MarkLook::Cloud);
      s.settle(0.1);
      const auto veil = [&](double tick) {
        std::vector<float> h(kRows);
        TurnView::Coat c;
        (void)s.turn().slice(static_cast<int64_t>(std::floor(tick / (s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns())))), h.data(), c);
        return c.field[rowAt(hz) / (kRows / TurnView::kMaskCells)];
      };
      CHECK(veil(at[1]) > 0.05f);  // (a boost: above 0)
      CHECK(veil(at[0]) > 0.05f);
    }
    // Moved elsewhere, it has done nothing there yet; what it did where it was stays in the print.
    s.to("flat");
    const double there = hz > 1000.0 ? hz / 4.0 : hz * 4.0;
    const auto fillAt = [&](double tick, double at) {
      s.d.leave();
      s.settle(0.3);
      const Image with = s.picture();
      s.press("marks");
      s.d.leave();
      s.settle(0.3);
      const Image without = s.picture();
      s.press("marks");
      double sum = 0.0;  // (over a stripe and what is between two)
      for (int i = 0; i < 14; ++i) sum += lighter(without, with, around(s.flatAt(tick + i * s.w->print().picture().columnTicks(), at), 3));
      return sum / 14.0;
    };
    const double worked = fillAt(at[0], hz);
    {
      doc::ops::PaintBandEdit move;
      move.band = line, move.hz = there;
      const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), on, std::span(&move, 1), "Move EQ Line");
      REQUIRE(r.ok());
      REQUIRE(s.ctx.store().dispatch(r->command).ok());
    }
    const double fresh = fillAt(at[0], there), idle = fillAt(at[2], there);
    MESSAGE("moved to " << there << " Hz: where it had worked " << worked << ", now " << fresh << ", never played " << idle);
    CHECK(fresh < 0.5 * worked);
    // (The sound under the two moments is not the same: whether anything of what it did came along, the mark itself says.)
    s.to("turned");
    s.settle(0.3);
    const auto fieldAt = [&](double tick) {
      std::vector<float> h(kRows);
      TurnView::Coat c;
      (void)s.turn().slice(static_cast<int64_t>(std::floor(tick / (s.w->print().picture().columnTicks() * static_cast<double>(s.turn().sliceColumns())))), h.data(), c);
      return c.field[rowAt(there) / (kRows / TurnView::kMaskCells)];
    };
    CHECK(fieldAt(at[0]) > 0.0f);
    CHECK(fieldAt(at[0]) == doctest::Approx(fieldAt(at[2])).epsilon(0.02));
    s.to("flat");
    s.settle(0.3);
    REQUIRE(s.ctx.store().undo());
    // It works on while the song stands still: only the columns that got something new are made again.
    s.settle(0.3);
    const uint64_t before = s.w->print().picture().stats().columns;
    tap.play(s, line, 11.0, 11.5, 1.0f);
    s.settle(0.3);
    const double wide = s.w->print().picture().columnTicks();
    const auto made = static_cast<double>(s.w->print().picture().stats().columns - before);
    CHECK(made >= 0.4 * bar / wide);
    CHECK(made < 2.0 * bar / wide);
    s.d.leave();
    const uint64_t rest = s.w->print().picture().stats().columns;
    s.settle(1.0);
    CHECK(s.w->print().picture().stats().columns == rest);  // (nothing changes: nothing is made)
  }
}

TEST_CASE("visualizer marks: the same in the flat picture and on the land; off, not a pixel is another one") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  auto* marks = dynamic_cast<Toggle*>(s.w->find("marks"));
  REQUIRE(marks != nullptr);
  CHECK(marks->on());
  s.turn().setPlaneOn(false);  // (VS.25: under the plane the land has none of them: test_visualizer_plane.cpp)
  const IRect plot = s.w->print().plotRect(), all = s.w->print().rect();
  s.press("marks");
  s.settle(0.2);
  CHECK(s.ctx.viewPrefs().visualizerMarks == MarkLook::Off);
  s.d.leave();
  // Nothing is painted: on or off is the same picture.
  const Image bare = s.picture();
  s.press("marks");
  s.settle(0.2);
  s.d.leave();
  CHECK(apart(bare, s.picture(), plot).first == 0);
  // A cut, a boost, and a line; each at a place where there is little to hear, so that the mark is what is seen.
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 26.0, 0.5);
  const double bar = static_cast<double>(kBar);
  s.d.click(s.flatAt(6.0 * bar, 60.0));
  s.brushOf(12.0, 26.0, 0.5, true);
  s.d.click(s.flatAt(9.0 * bar, 60.0));
  s.landed();
  (void)s.bell("Pad", 24.0, -12.0, 3.0);
  s.hold(PlotMode::Find);
  s.settle(0.3);
  s.d.leave();
  struct Place {
    double tick, hz;
    int way;  // −1 bluer, 1 more amber, 0 as it was
  };
  const Place places[] = {{6.0 * bar, 60.0, -1}, {9.0 * bar, 60.0, 1}, {7.5 * bar, 24.0, -1}, {7.5 * bar, 60.0, 0}, {11.0 * bar, 110.0, 0}};
  for (const char* view : {"flat", "turned"}) {
    CAPTURE(std::string(view));
    s.to(view);
    s.d.leave();
    s.settle(0.2);
    const Image on = s.picture();
    s.press("marks");
    s.settle(0.3);
    s.d.leave();
    const Image off = s.picture();
    for (const Place& p : places) {
      CAPTURE(p.tick / bar); CAPTURE(p.hz);
      const Vec2 at = view[0] == 'f' ? s.flatAt(p.tick, p.hz) : s.turn().onLand(p.tick, p.hz);
      const double w = warmer(off, on, around(at, 3));
      if (p.way == 0) CHECK(std::fabs(w) < 3.0);  // (a bell has no end)
      else CHECK(w * p.way > 6.0);
    }
    s.press("marks");
    s.settle(0.3);
    s.d.leave();
    CHECK(apart(on, s.picture(), all).first <= 1);
  }
  // The land is as high with marks as without.
  s.to("turned");
  const Vec2 high = s.turn().onLand(6.0 * bar, 440.0);
  s.press("marks");
  s.settle(0.3);
  CHECK(s.turn().onLand(6.0 * bar, 440.0).y == high.y);
  // Remembered.
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  CHECK_FALSE(dynamic_cast<Toggle*>(s.open().find("marks"))->on());
}

TEST_CASE("visualizer marks: a cut's outline has a dark edge on the land: it is as blue as a blue track's ridges") {
  Turned s(1500, 700);
  s.two();
  s.show(4, 12);
  s.w->setMarks(MarkLook::Outline);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");  // (blue)
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 40.0, 0.5);
  s.d.click(s.flatAt(10.0 * kBar, 500.0));
  s.landed();
  s.hold(PlotMode::Find);
  s.turn().setPlaneOn(false);  // (VS.25: under the plane the land has its shade instead of an outline)
  s.to("turned");
  s.d.leave();
  s.settle(0.3);
  auto on = s.d.render();
  REQUIRE(on.ok());
  s.press("marks");
  s.d.leave();
  s.settle(0.3);
  auto off = s.d.render();
  REQUIRE(off.ok());
  const IRect r = s.w->print().rect();
  int darker = 0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x) {
      const size_t at = (static_cast<size_t>(y) * on->width + static_cast<size_t>(x)) * 4;
      darker += int{off->rgba[at + 2]} - int{on->rgba[at + 2]} > 12 ? 1 : 0;
    }
  MESSAGE("darker: " << darker);
  CHECK(darker > 60);
}

TEST_CASE("visualizer marks: the menu beside the button: a look is one click, it is remembered, and the button brings it back") {
  Turned s;
  s.two();
  s.show(4, 12);
  CHECK(s.ctx.viewPrefs().visualizerMarks == MarkLook::Cloud);
  const auto menu = [&]() -> Menu& {
    s.press("marks-look");
    auto* m = dynamic_cast<Menu*>(s.layer->top());
    REQUIRE(m != nullptr);
    return *m;
  };
  const auto pick = [&](const char* label) {
    Menu& m = menu();
    for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
      if (m.items()[static_cast<size_t>(i)].label == label) {
        s.d.click(centre(m.itemRect(i)));
        s.settle(0.1);
        return;
      }
    FAIL("no " << label);
  };
  const auto ticked = [&] {
    Menu& m = menu();
    std::string out;
    for (const MenuItem& i : m.items())
      if (i.checked) out += i.label;
    s.d.press({key::kEscape, mod::kNone});
    s.settle(0.1);
    return out;
  };
  auto* button = dynamic_cast<Toggle*>(s.w->find("marks"));
  const auto look = [&] { return s.w->print().picture().marks().look; };
  CHECK(ticked() == "Cloud");
  pick("Contours");
  CHECK(look() == MarkLook::Contours);
  CHECK(s.ctx.viewPrefs().visualizerMarks == MarkLook::Contours);
  CHECK(ticked() == "Contours");
  // Turned, it is the cloud: steep land would tear the lines. Flat again: as chosen.
  s.to("turned");
  CHECK(look() == MarkLook::Cloud);
  CHECK(ticked() == "Contours");
  s.to("flat");
  CHECK(look() == MarkLook::Contours);
  pick("Off");
  CHECK_FALSE(button->on());
  CHECK(look() == MarkLook::Off);
  CHECK(ticked() == "Off");
  CHECK(s.ctx.viewPrefs().visualizerMarks == MarkLook::Off);
  s.press("marks");  // on again: as they were
  CHECK(look() == MarkLook::Contours);
  s.press("marks");
  pick("Outline");  // (off: a look switches them on)
  CHECK(button->on());
  CHECK(look() == MarkLook::Outline);
  // The next window has it, also one that is opened while they are off: the button brings back the look they had.
  for (const bool on : {true, false}) {
    CAPTURE(on);
    if (!on) s.press("marks");
    toggleVisualizer(*s.from, s.ctx);
    s.d.advance(0.1);
    s.w = &s.open();
    s.d.advance(0.1);
    CHECK(look() == (on ? MarkLook::Outline : MarkLook::Off));
    if (!on) s.press("marks");
    CHECK(look() == MarkLook::Outline);
  }
}

TEST_CASE("visualizer marks: a cloud has an edge only while it is pointed at or selected; the brush and Delete take hold of it by it, in Flat and on the land") {
  for (const MarkLook look : {MarkLook::Cloud, MarkLook::Contours})
    for (const char* view : {"flat", "turned"}) {
      CAPTURE(static_cast<int>(look)); CAPTURE(std::string(view));
      Turned s;
      s.two();
      s.show(4, 12);
      s.ctx.setStartMarker(12 * kBar);
      s.alone("Pad");
      s.w->setMarks(look);
      s.hold(PlotMode::EqBrush);
      s.brushOf(12.0, 34.0, 0.6);
      const double bar = static_cast<double>(kBar);
      s.d.drag(s.flatAt(9.0 * bar, 700.0), s.flatAt(10.0 * bar, 700.0), 8);
      s.landed();
      s.brush().setSelecting(true);
      s.to(view);
      // On the land some of the cloud of a cut that is in sight: the middle of it lies in the valley, behind peaks.
      std::optional<Vec2> on;
      if (view[0] == 'f') on = s.flatAt(9.5 * bar, 700.0);
      for (double hz = 620.0; !on && hz < 800.0; hz *= 1.02)
        for (double tick = 9.1 * bar; !on && tick < 9.9 * bar; tick += 0.05 * bar)
          if (inSight(s, tick, hz)) on = s.turn().onLand(tick, hz);
      REQUIRE(on.has_value());
      const auto held = [&] {
        std::vector<bool> out;
        s.brush().held([&](const PlotTool::Held& h) { out.push_back(h.chosen); });
        return out;
      };
      // White where there was none: the edge.
      const auto white = [&](const Image& a, const Image& b) {
        const IRect r = s.w->print().rect();
        int n = 0;
        for (int32_t y = r.y; y < r.bottom(); ++y)
          for (int32_t x = r.x; x < r.right(); ++x) {
            const size_t i = (static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4;
            const auto least = [&](const Image& p) { return std::min({int{p.rgba[i]}, int{p.rgba[i + 1]}, int{p.rgba[i + 2]}}); };
            n += least(b) - least(a) > 60 ? 1 : 0;
          }
        return n;
      };
      s.d.leave();
      s.settle(0.3);
      const Image rest = s.picture();
      CHECK(held().empty());
      s.d.move(*on);
      s.settle(0.2);
      CHECK(held() == std::vector<bool>{false});
      s.d.press({key::kDelete, mod::kNone});  // (nothing is selected yet: nothing goes)
      REQUIRE(s.strokesOf("Pad").size() == 1);
      s.d.click(*on);
      CHECK(held() == std::vector<bool>{true});
      s.d.leave();
      s.settle(0.3);
      CHECK(held() == std::vector<bool>{true});
      const int edge = white(rest, s.picture());
      MESSAGE(std::string(view) << ", look " << static_cast<int>(look) << ": its edge " << edge << " px");
      CHECK(edge > 40);
      s.d.press({key::kDelete, mod::kNone});
      s.settle(0.2);
      CHECK(s.strokesOf("Pad").empty());
      CHECK(held().empty());
    }
}

TEST_CASE("visualizer marks: whose they are: strokes of all that is shown, of one alone while its name is pointed at; lines of the EQ named") {
  Turned s;
  s.two();
  s.show(4, 12);
  const double bar = static_cast<double>(kBar);
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 26.0, 0.5);
  s.alone("Pad");
  s.d.click(s.flatAt(6.0 * bar, 5000.0));
  s.alone("Pad");  // (again: all of them)
  s.alone("Bass");
  s.hold(PlotMode::EqBrush);  // (put away when all of them were shown)
  s.d.click(s.flatAt(9.0 * bar, 5000.0));
  s.landed();
  (void)s.bell("Bass", 12000.0, -12.0, 3.0);
  s.settle(0.2);
  EqMarks& m = const_cast<PrintPicture&>(s.w->print().picture()).marking();
  CHECK(m.size() == 2);                                  // Bass: its stroke, its line
  s.alone("Bass");
  s.settle(0.2);
  CHECK(s.w->tools().eq().text().track != "Bass");
  CHECK(m.size() == 2);                                  // both strokes; the line is not the named EQ's
  CHECK(m.at(6.0 * bar, rowAt(5000.0)) > 0.9f);
  CHECK(m.at(9.0 * bar, rowAt(5000.0)) > 0.9f);
  CHECK(m.at(9.0 * bar, rowAt(12000.0)) < 0.2f);
  for (size_t i = 0; i < s.w->legend().items().size(); ++i)
    if (s.w->legend().items()[i].name == "Pad") s.d.move(centre(s.w->legend().itemRect(i)));
  s.settle(0.2);
  CHECK(m.size() == 1);
  CHECK(m.at(6.0 * bar, rowAt(5000.0)) > 0.9f);
}

TEST_CASE("visualizer marks: a stroke has its mark while it grows, on the land also with them off; only its columns are made again") {
  Turned s;
  s.two();
  s.show(4, 12);
  s.ctx.setStartMarker(12 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 26.0, 0.5);
  s.settle(0.3);
  EqMarks& m = const_cast<PrintPicture&>(s.w->print().picture()).marking();
  const double bar = static_cast<double>(kBar);
  for (const bool on : {true, false}) {
    CAPTURE(on);
    for (const char* view : {"flat", "turned"}) {
      CAPTURE(std::string(view));
      s.to(view);
      const Vec2 at = view[0] == 'f' ? s.flatAt(7.0 * bar, 6000.0) : s.turn().onLand(7.0 * bar, 6000.0);
      s.d.move(at);
      s.settle(0.2);
      const uint64_t before = s.w->print().picture().stats().columns;
      s.d.down(at);
      s.settle(0.1);
      CHECK(m.size() == (on || view[0] == 't' ? 1u : 0u));  // (flat and off: the brush tints it itself, as ever)
      CHECK(s.w->print().tool()->marks == (on ? MarkLook::Cloud : MarkLook::Off));
      const double wide = 2.0 * 26.0 * 8.0 * bar / s.w->print().plotRect().w / s.w->print().picture().columnTicks();
      CHECK(static_cast<double>(s.w->print().picture().stats().columns - before) < 1.1 * wide + 4.0);
      s.d.press({key::kEscape, mod::kNone});
      s.d.up(at);
      s.settle(0.1);
      CHECK(m.size() == 0);
    }
    s.press("marks");
    s.settle(0.3);
  }
}

namespace {
// What is on all that is shown (an EQ of the master or of a group) is taken away again, over bars nothing was ever played in: their
// columns have a mark, no sound, and no mix any more.
struct TakenAway {
  bool stroke = false, group = false, turned = false, summed = false, undo = false;
};
void takeAway(const TakenAway& c) {
  vtest::Stage s(1100, 600);
  const doc::TrackId drums = s.track("Drums", 0xEF7B7B, doc::TrackKind::Group);
  s.track("Kick", 0xEF7B7B, doc::TrackKind::Audio, drums), s.track("Snare", 0x18ADC4, doc::TrackKind::Audio, drums), s.track("Pad", 0x8499F0, doc::TrackKind::Audio);
  const auto flat = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
  for (VisualizerSource& v : s.port.list) v.paint = flat;
  const doc::TrackId on = c.group ? drums : s.ctx.doc()->master->id;
  VisualizerChain chain;
  chain.track = on, chain.before = 100, chain.after = 101, chain.gain = 102, chain.added = 103, chain.paint = flat;
  chain.members = c.group ? std::vector<uint32_t>{1, 2} : std::vector<uint32_t>{0, 3};
  s.port.chains[on.value] = chain;
  for (const uint32_t source : {0u, 1u, 2u, 3u, 100u}) vtest::print(s.port.store, source, 1, "Pad", 0.0, 8.0);
  s.ctx.setStartMarker(8 * vtest::kBar);
  VisualizerWindow& w = s.open({0.0f, 0.0f, 1000.0f, 420.0f});
  s.bars(w, 0.0, 8.0);
  s.d.advance(0.2);
  const auto press = [&](const char* name) {
    const Widget* b = w.find(name);
    if (b == nullptr) b = w.tools().find(name);
    REQUIRE_MESSAGE(b != nullptr, name);
    s.d.click(vtest::centre(b->rect()));
  };
  REQUIRE(dynamic_cast<const Toggle&>(*w.find("marks")).on());  // (as everybody has it at first)
  if (c.group) s.d.doubleClick(vtest::centre(w.legend().itemRect(0)));
  if (c.summed) press("summed");
  REQUIRE(w.drawn().size() == 2);
  press(c.stroke ? "eq-brush" : "eq-line");
  w.brush().turnMs = 1e9;
  const double beat = static_cast<double>(kPpq);
  const Vec2 from{w.print().xOfTick(16.0 * beat), w.print().yOfRow(dsp::sourceRowOf(500.0f))}, to{w.print().xOfTick(20.0 * beat), from.y};
  if (c.stroke) s.d.drag(from, to, 6);
  else s.d.click(from);
  s.d.advance(0.3);
  REQUIRE(doc::paintEqs(*s.ctx.doc(), on).size() == 1);
  if (c.stroke && !c.undo) {  // (a stroke is chosen first)
    s.d.down({0.5f * (from.x + to.x), from.y}, PointerButton::Left, mod::kCtrl);
    s.d.up({0.5f * (from.x + to.x), from.y}, PointerButton::Left, mod::kCtrl);
  }
  if (c.turned) {
    REQUIRE(s.d.enableGpu().ok());
    press("turned");
    for (int k = 0; k < 4; ++k) {  // (it is there when it was drawn)
      s.d.advance(0.3);
      REQUIRE(s.d.render().ok());
    }
    s.d.advance(0.02);
    // The keys are the picture's again: beside the land, or the line itself, which is chosen anew.
    const IRect all = w.print().rect();
    const Vec2 beside{static_cast<float>(all.x) + 6.0f, static_cast<float>(all.y) + 6.0f}, line = w.turn().onLand(16.0 * beat, 500.0);
    REQUIRE_FALSE(w.turn().spotAt(beside).has_value());
    REQUIRE(w.turn().spotAt(line).has_value());
    s.d.click(c.stroke ? beside : line);
  }
  REQUIRE((w.turn().mode() == TurnMode::Turned) == c.turned);
  s.port.changed();
  s.d.advance(0.3);
  if (c.undo) REQUIRE(s.ctx.undoEdit());
  else s.d.press("Delete");
  const auto left = doc::paintEqs(*s.ctx.doc(), on);
  REQUIRE((left.empty() || left[0].bands.empty()));
  s.port.changed();
  s.d.advance(0.3);
  if (c.turned) REQUIRE(s.d.render().ok());
  s.d.advance(0.3);
  const PrintPicture& p = w.print().picture();
  for (int64_t k = 0; !c.turned && k < 8 * 4 * 48; k += 48) CHECK(p.upToDate(k >> (2 * p.level())));
}
}  // namespace

TEST_CASE("visualizer marks: an EQ of the master or a group is taken away over bars that were never played") {
  for (int k = 0; k < 16; ++k) {
    CAPTURE(k);
    takeAway({(k & 1) != 0, (k & 2) != 0, false, (k & 4) != 0, (k & 8) != 0});
  }
}

TEST_CASE("visualizer marks: … and in 3D" * doctest::test_suite("slow")) {  // (0.6 s each)
  for (int k = 0; k < 16; ++k) {
    CAPTURE(k);
    takeAway({(k & 1) != 0, (k & 2) != 0, true, (k & 4) != 0, (k & 8) != 0});
  }
}

TEST_CASE("visualizer land: the track goes, or its render is done, while a line is dragged: the line is let go and goes back") {
  for (int k = 0; k < 8; ++k) {
    const char* view = (k & 1) != 0 ? "front" : "turned";
    const bool frozen = (k & 2) != 0, node = (k & 4) != 0;  // node: taken by the one it has at the front edge
    CAPTURE(std::string(view));
    CAPTURE(frozen);
    CAPTURE(node);
    Turned s;
    s.two();
    s.show(4, 12);
    s.ctx.setStartMarker(9 * kBar);
    s.alone("Pad");
    s.hold(PlotMode::EqLine);
    s.to(view);
    const doc::TrackId pad = s.w->target().track;
    REQUIRE(pad.valid());
    Vec2 p = s.turn().onLand(7.0 * static_cast<double>(kBar), 500.0);
    s.d.click(p);
    s.settle(0.1);
    REQUIRE(s.bandsOf("Pad").size() == 1);
    const auto lines = [&] {
      std::vector<std::pair<double, double>> out;
      for (const doc::PaintBand& b : s.bandsOf("Pad")) out.push_back({b.frequency.at(0.0), b.gain.at(0.0)});
      return out;
    };
    const std::vector<std::pair<double, double>> before = lines();
    const doc::Snapshot was = s.ctx.doc();
    const size_t steps = s.ctx.store().history().cursor();
    const auto at = s.turn().nodeOf(s.bandsOf("Pad")[0].id);
    REQUIRE(at.has_value());
    if (node) p = *at;
    s.d.down(p);
    const Vec2 to = s.turn().onLand((node ? 9.0 : 7.0) * static_cast<double>(kBar), 1000.0);
    s.d.move({0.5f * (p.x + to.x), 0.5f * (p.y + to.y)});
    s.d.move(to);
    REQUIRE(s.w->lines().holding());
    REQUIRE(s.ctx.store().inGesture());
    REQUIRE(lines() != before);
    if (frozen) REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{pad, true}).ok());
    else REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{pad}).ok());
    CHECK_FALSE(s.w->lines().holding());
    CHECK_FALSE(s.ctx.store().inGesture());
    s.d.up(to);
    s.settle(0.1);
    // It came in the drag's own gesture and went back with it: the track is there, not frozen, with its line, and nothing of either is in the history.
    // So nothing refuses the tool: it stays in hand.
    const auto asBefore = [&] {
      CHECK_FALSE(s.ctx.store().inGesture());
      const auto track = doc::findTrackPtr(*s.ctx.doc(), pad);
      REQUIRE(track != nullptr);
      CHECK_FALSE(track->frozen);
      CHECK(lines() == before);
      CHECK(s.ctx.doc() == was);
      CHECK(s.ctx.store().history().cursor() == steps);
      CHECK(s.w->target().track == pad);
      CHECK(s.w->tools().mode() == PlotMode::EqLine);
      CHECK(s.w->print().tool() == &s.w->lines());
    };
    asBefore();
    // The same drag, let go this time, is one step, and one undo takes all of it back.
    s.d.down(p);
    s.d.move({0.5f * (p.x + to.x), 0.5f * (p.y + to.y)});
    s.d.move(to);
    CHECK(s.w->lines().holding());
    s.d.up(to);
    s.settle(0.1);
    CHECK_FALSE(s.ctx.store().inGesture());
    CHECK(lines().size() == 1);
    CHECK(lines() != before);
    CHECK(s.ctx.store().history().cursor() == steps + 1);
    REQUIRE(s.ctx.undoEdit());
    s.settle(0.1);
    asBefore();
    // With nothing held the track stays frozen, or away, and then the tool goes.
    if (frozen) REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{pad, true}).ok());
    else REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{pad}).ok());
    s.settle(0.1);
    CHECK(s.w->print().tool() == nullptr);
  }
}

TEST_CASE("visualizer land: behind a Track Delay a stroke that is painted in 3D, and its mark, are on the hit they were painted over, in 3D and in Flat (VS.15)") {
  const double bar = static_cast<double>(kBar), beat = 0.25 * bar, hit = 8.0 * bar + 2.5 * beat, hz = 700.0;  // the hit's middle
  for (const bool dynamic : {false, true})
    for (const char* painted : {"turned", "flat"}) {
      CAPTURE(dynamic);
      CAPTURE(std::string(painted));
      std::vector<Image> plain;               // what is seen without a delay: with one it is the very same
      for (const double late : {0.0, 0.5, -0.5}) {  // seconds: a beat
        CAPTURE(late);
        Turned s;
        const Tapped tap(s);
        (void)s.track("Hit", 0x8499F0u, doc::TrackKind::Audio);
        VisualizerSource& source = s.port.list.back();
        source.paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
        source.late = late;
        ViewPrefs looks = s.ctx.viewPrefs();
        looks.visualizerMarks = MarkLook::Outline;  // (its ends can be measured)
        looks.visualizerMarkLines = true;           // (VS.37: its line is there without a pointer on it)
        s.ctx.setViewPrefs(looks);
        // One beat of a loud tone where it is heard, and next to nothing before and after it.
        for (int k = 0; k < 64; ++k) {
          dsp::SourceColumn c;
          c.silent = false;
          c.power.fill(1e-9f);
          const double from = k * beat;
          if (std::fabs(from + 0.5 * beat - hit) < 1.0)
            for (uint32_t r = rowAt(hz) - 4; r <= rowAt(hz) + 4; ++r) c.power[r] = 1e-2f;
          s.port.store.write(source.source, from, from + beat, 1, c);
        }
        s.port.store.flush(source.source);
        s.show(4, 12);
        s.ctx.setStartMarker(12 * kBar);
        s.hold(PlotMode::EqBrush);
        s.brushOf(12.0, 12.0, 0.4, true);
        if (dynamic) s.d.click(centre(s.w->tools().find("dynamic")->rect()));
        REQUIRE(s.w->tools().settings().dynamic == dynamic);
        EqMarks& m = const_cast<PrintPicture&>(s.w->print().picture()).marking();
        const doc::TrackId on = s.trackOf("Hit");
        s.alone("Hit");
        REQUIRE(s.w->target().track == on);

        s.turn().setPlaneOn(false);  // (VS.25: under the plane the land has no marks; it has its turn below)
        s.to(painted);
        const double from = hit - 0.3 * beat, to = hit + 0.3 * beat;
        const bool land = painted[0] == 't';
        if (land) REQUIRE(inSight(s, from, hz));
        const Vec2 down = land ? s.turn().onLand(from, hz) : s.flatAt(from, hz), up = land ? ledTo(s, down, to, hz) : s.flatAt(to, hz);
        s.d.move(down), s.d.down(down), s.d.move(up);
        s.settle(0.1);
        const auto marked = [&](double tick) { return m.at(tick, rowAt(hz)); };
        CHECK((marked(hit) > 0.9f) == !dynamic);  // (while it grows; what a dynamic one does is not shown before it is played)
        for (const double beside : {hit - beat, hit + beat}) CHECK(marked(beside) < 0.02f);
        s.d.up(up);
        s.landed();

        // In the document it is on that sound: the delay before the place where it is heard.
        const std::vector<doc::PaintedStroke> strokes = s.strokesOf("Hit");
        REQUIRE(strokes.size() == 1);
        CHECK(0.5 * static_cast<double>(strokes[0].from + strokes[0].to) == doctest::Approx(hit - 2.0 * late * beat).epsilon(0.002));
        if (dynamic) {  // played: it did all it can, at that sound and nowhere else
          REQUIRE(strokes[0].parts.size() >= 1);
          tap.play(s, strokes[0].parts[0].band, 7.0, 10.0, 1.0f);
        }
        for (const size_t v : {size_t{0}, size_t{1}}) {
          const char* const view = v == 0 ? "turned" : "flat";
          CAPTURE(std::string(view));
          s.to(view);
          s.d.leave();
          s.settle(0.2);
          CHECK(marked(hit) > 0.9f);
          for (const double beside : {hit - beat, hit + beat}) CHECK(marked(beside) < 0.02f);
          // Its outline and its line, as both views are handed them.
          const auto middleOf = [](double a, double b) { return 0.5 * (a + b); };
          double first = 1e18, last = -1e18;
          m.outlines(4.0 * bar, 12.0 * bar, [&](const EqMarks::Outline& o) {
            CHECK(o.dynamic == dynamic);
            for (const OutlinePoint& p : o.points) first = std::min(first, p.tick), last = std::max(last, p.tick);
          });
          CHECK(middleOf(first, last) == doctest::Approx(hit).epsilon(0.002));
          const PlotMap map = s.w->print().plotMap();
          float left = 1e9f, right = -1e9f;
          s.brush().lines(map, [&](const PlotTool::Line& l) {
            for (const Vec2& p : l.points) left = std::min(left, p.x), right = std::max(right, p.x);
          });
          CHECK(std::fabs(0.5f * (left + right) - s.flatAt(hit, hz).x) < 3.0f);
          // And in the picture: there it is more amber, a beat beside it no pixel is another one.
          const Image with = s.picture();
          if (late == 0.0) plain.push_back(with);
          else CHECK(apart(with, plain.at(v), s.w->print().rect()).first <= 1);
          s.press("marks");
          s.d.leave();
          s.settle(0.3);
          const Image without = s.picture();
          s.press("marks");
          const auto amber = [&](double tick) { return warmer(without, with, around(view[0] == 'f' ? s.flatAt(tick, hz) : s.turn().onLand(tick, hz), 3)); };
          if (view[0] == 'f' || !dynamic) CHECK(amber(hit) > 2.0);  // (on the land what a band did is there without a mark too: its own coat)
          if (view[0] == 'f')  // (on the land the hit stands before what was there earlier)
            for (const double beside : {hit - beat, hit + beat}) CHECK(std::fabs(amber(beside)) < 0.5);
          if (view[0] == 'f') continue;
          // VS.25: the plane has its hill over that hit too.
          s.turn().setPlaneOn(true);
          s.settle(1.0);
          const EqPlane::Frame& frame = s.turn().eqPlane().frame();
          double all = 0.0, middle = 0.0;
          for (int64_t n = frame.parts.front().first; n <= frame.parts.back().last; ++n) {
            const std::span<const float> db = s.turn().eqPlane().at(n);
            REQUIRE(db.size() == EqPlane::kCells);
            const double does = static_cast<double>(db[rowAt(hz) * EqPlane::kCells / kRows]), at = (static_cast<double>(n) + 0.5) * frame.each;
            if (std::fabs(at - hit) > 0.9 * beat) CHECK(std::fabs(does) < 0.05);
            all += does, middle += does * at;
          }
          CHECK(s.turn().eqPlane().most() > 6.0f);
          REQUIRE(all > 0.0);
          CHECK(middle / all == doctest::Approx(hit).epsilon(0.002));
          s.turn().setPlaneOn(false);
          s.settle(1.0);
        }
        if (!dynamic) continue;
        // What fills it, and pushes the front edge: what the band did, where it was heard.
        std::array<BandMove, 8> moves;
        const double lane = hit - 2.0 * late * beat;
        const uint32_t number = s.port.list.back().source;
        REQUIRE(s.w->bands().heard(number, lane, moves) >= 1);
        CHECK(moves[0].db > 6.0f);
        CHECK(s.w->bands().heard(number, lane - beat, moves) == 0);
        CHECK(s.w->bands().heard(number, lane + beat, moves) == 0);
      }
    }
}

// ---- for a person to look at -----------------------------------------------------------------------------------------------------

TEST_CASE("visualizer land pictures" * doctest::test_suite("slow")) {
  const double bar = static_cast<double>(kBar);
  const auto both = [](Turned& s, const std::string& name) {
    for (const char* on : {"on", "off"}) {
      s.d.leave();
      s.settle(0.3);
      s.save("land_" + name + "_" + on);
      s.press("marks");
    }
  };
  const auto paint = [&](Turned& s) {
    s.hold(PlotMode::EqBrush);
    const auto sweep = [&](double a, double b, double hz, double octaves, double turns) {
      s.d.down(s.flatAt(a * bar, hz));
      for (int i = 1; i <= 40; ++i) s.d.move(s.flatAt((a + (b - a) * i / 40.0) * bar, hz * std::exp2(octaves * std::sin(i / 40.0 * turns * 6.2831853))));
      s.d.up(s.flatAt(b * bar, hz * std::exp2(octaves * std::sin(turns * 6.2831853))));
      s.landed();
    };
    s.brushOf(12.0, 30.0, 0.7);
    sweep(3.2, 5.6, 420.0, 0.7, 0.75);
    s.brushOf(9.0, 24.0, 0.4, true);
    sweep(6.4, 7.9, 1500.0, 0.5, 0.5);
    s.brushOf(6.0, 20.0, 1.0);
    s.d.click(s.flatAt(8.7 * bar, 5200.0));
    s.landed();
    (void)s.bell(s.w->legend().items().size() == 1 ? "Pad" : "Pad", 130.0, -7.0, 1.6);
  };
  {
    Turned s(1500, 700);
    s.two();
    s.show(2, 10);
    s.ctx.setStartMarker(10 * kBar);
    s.alone("Pad");
    paint(s);
    s.hold(PlotMode::Find);
    s.settle();
    both(s, "one_flat");
    s.to("turned");
    both(s, "one_3d");
    s.to("front");
    both(s, "one_front");
    // Closer in: fewer bars, half the octaves.
    s.to("flat");
    s.bars(*s.w, 3, 5);
    s.settle(0.3);
    both(s, "one_close");
    s.bars(*s.w, 2, 10);
    // At work in 3D: the brush on the land, a stroke half done.
    s.to("turned");
    s.hold(PlotMode::EqBrush);
    s.brushOf(14.0, 34.0, 0.8);
    const auto at = [&](double b, double hz) { return s.turn().onLand(b * bar, hz); };
    s.d.move(at(8.6, 900.0));
    s.settle(0.2);
    s.save("land_brush_hover");
    const Vec2 from = at(8.6, 900.0);
    s.d.down(from);
    for (int i = 1; i <= 40; ++i) s.d.move({from.x - 6.0f * static_cast<float>(i), from.y - 1.2f * static_cast<float>(i) + 14.0f * std::sin(static_cast<float>(i) * 0.25f)});
    s.settle(0.2);
    s.save("land_brush_painting");
    s.d.up({from.x - 240.0f, from.y - 48.0f});
    s.landed();
    s.hold(PlotMode::EqLine);
    s.d.move(at(6.0, 130.0));
    s.settle(0.2);
    s.save("land_line_3d");
  }
  {
    Turned s(1500, 700);
    s.song();
    const doc::TrackId extra = s.track("Pad 2", 0x8499F0, doc::TrackKind::Audio);
    (void)extra;
    vtest::print(s.port.store, s.port.list.back().source, 1, "Pad", 0.0, 64.0);
    s.show(6, 14);
    s.ctx.setStartMarker(14 * kBar);
    s.hold(PlotMode::EqBrush);  // the master's
    s.brushOf(12.0, 32.0, 0.7);
    s.d.drag(s.flatAt(7.0 * bar, 300.0), s.flatAt(9.5 * bar, 900.0), 12);
    s.brushOf(9.0, 26.0, 0.5, true);
    s.d.drag(s.flatAt(10.5 * bar, 3000.0), s.flatAt(12.5 * bar, 2200.0), 12);
    s.landed();
    s.hold(PlotMode::Find);
    s.settle();
    both(s, "eight_flat");
    s.to("turned");
    both(s, "eight_3d");
  }
}

// The song's window at seven widths, a tool in hand: one picture, for the layout.
TEST_CASE("visualizer land pictures: widths" * doctest::test_suite("slow")) {
  constexpr float kWidths[] = {1400.0f, 1100.0f, 900.0f, 780.0f, 640.0f, 560.0f, 380.0f};
  for (const char* tool : {"eq-line", "eq-brush"}) {
    Turned s(1400, 420);
    s.song();
    s.show(6, 14);
    VisualizerChain c;  // (so that Summed can be on, and with it all the buttons there are; its sound is the drums' alone)
    c.track = s.ctx.doc()->master->id, c.before = 100, c.gain = 101, c.added = 102, c.after = 103, c.beforeRevision = 1;
    for (const VisualizerSource& v : s.port.list)
      if (!v.parent.valid()) c.members.push_back(v.source);
    vtest::print(s.port.store, c.before, 1, "Drums", 0.0, 20.0 * 4.0);
    s.port.chains[c.track.value] = c;
    s.w->setSound(VisualizerWindow::Sound::Summed, true);
    REQUIRE(s.w->find("cancelled")->visible());
    s.hold(tool[3] == 'l' ? PlotMode::EqLine : PlotMode::EqBrush);
    s.d.click(centre(s.w->tools().find("dynamic")->rect()));
    for (const float wide : kWidths) {
      s.w->setGeometry({0.0f, 0.0f, wide, 300.0f});
      s.settle(0.2);
      s.d.leave();
      s.settle(0.2);
      s.save(std::string("widths_") + tool + "_" + std::to_string(static_cast<int>(wide)));
    }
  }
}

// The master's dynamic line after it played: what Flat does not show of the past otherwise.
TEST_CASE("visualizer land pictures: dynamic" * doctest::test_suite("slow")) {
  Turned s(1500, 700);
  const Tapped tap(s);
  s.song();
  s.show(6, 14);
  s.ctx.setStartMarker(14 * kBar);
  const doc::TrackId master = s.ctx.doc()->master->id;
  const doc::DeviceId line = s.bellOf(master, 500.0, -12.0, 1.0);
  s.dynamic(master, line, -12.0);
  constexpr float kShares[] = {0.002f, 0.2f, 0.9f, 1.0f, 0.5f, 0.1f};
  for (int i = 0; i < 28; ++i) tap.play(s, line, 6.0 + 0.25 * i, 6.25 + 0.25 * i, kShares[static_cast<size_t>(i * 5 % 6)]);
  s.d.leave();
  s.settle(0.3);
  for (const char* view : {"flat", "turned"}) {
    s.to(view);
    s.d.leave();
    s.settle(0.3);
    s.save(std::string("marks_dynamic_") + view);
  }
}

// ---- costs -------------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer marks costs (perf)" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  const double bar = static_cast<double>(kBar);
  for (const int sources : {1, 16}) {
    Turned s(2560, 1440);
    s.many(sources);
    s.show(0, 16);
    s.ctx.setStartMarker(8 * kBar);
    s.hold(PlotMode::EqBrush);
    for (int i = 0; i < 20; ++i) {  // twenty strokes, half of them cuts
      s.brushOf(9.0, 30.0, 0.6, i % 2 == 0);
      s.d.drag(s.flatAt((0.3 + 0.75 * i) * bar, 200.0 * std::exp2(i % 5)), s.flatAt((0.9 + 0.75 * i) * bar, 300.0 * std::exp2(i % 5)), 6);
    }
    s.landed();
    s.hold(PlotMode::Find);
    s.d.leave();
    constexpr const char* kLooks[] = {"as clouds", "with outlines", "as contours", "not marked"};
    for (const char* view : {"flat", "turned"})
      for (int look = 0; look < 4; ++look) {
        s.to(view);
        s.w->setMarks(static_cast<MarkLook>(look));
        s.d.leave();
        s.settle(0.4);
        s.ctx.play();
        std::vector<double> wall;
        for (int f = 0; f < 432; ++f) {
          s.transport.setPlayheadTick(static_cast<Ticks>((8.0 + f / 144.0 / 2.0) * bar));
          const auto t0 = Clock::now();
          s.d.advance(1.0 / 144.0);
          wall.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
          if (f % 8 == 7) REQUIRE(s.d.render().ok());
        }
        s.ctx.togglePlay();
        std::sort(wall.begin(), wall.end());
        MESSAGE(sources << " sources, " << std::string(view) << ", playing, 20 strokes " << std::string(kLooks[look]) << ": UI thread per frame p50 " << wall[216] << " ms, p95 " << wall[410] << " ms");
      }
    s.to("flat");
    const auto t0 = Clock::now();
    s.w->setMarks(MarkLook::Cloud);
    for (int i = 0; i < 40; ++i) s.d.advance(1.0 / 144.0);
    MESSAGE(sources << " sources: switched, all columns again within " << std::chrono::duration<double, std::milli>(Clock::now() - t0).count() << " ms (40 frames)");
  }
}

TEST_CASE("visualizer land costs (perf)" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  const auto pct = [](std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
  };
  const double bar = static_cast<double>(kBar);
  Turned s(2560, 1440);
  s.two();
  s.show(0, 15);
  s.ctx.setStartMarker(15 * kBar);
  s.alone("Pad");
  s.hold(PlotMode::EqBrush);
  s.brushOf(12.0, 40.0, 1.0);
  const auto run = [&](const std::string& what, int frames, auto&& each) {
    std::vector<double> wall;
    for (int f = 0; f < frames; ++f) {
      const auto t0 = Clock::now();
      each(f);
      s.d.advance(1.0 / 144.0);
      wall.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
      if (f % 8 == 7) REQUIRE(s.d.render().ok());
    }
    MESSAGE(what << ": UI thread per frame p50 " << pct(wall, 0.5) << " ms, p95 " << pct(wall, 0.95) << " ms");
  };
  for (const bool on : {true, false}) {
    for (const char* view : {"flat", "turned"}) {
      s.to(view);
      const auto at = [&](double b, double hz) { return view[0] == 'f' ? s.flatAt(b * bar, hz) : s.turn().onLand(b * bar, hz); };
      std::vector<Vec2> way;
      for (int i = 0; i < 288; ++i) way.push_back(at(5.0 + 0.02 * i, 500.0 * std::exp2(std::sin(i * 0.05))));
      const std::string name = std::string(view) + (on ? ", marks" : "");
      run(name + ", the brush over it", 288, [&](int f) { s.d.move(way[static_cast<size_t>(f)]); });
      run(name + ", painting", 288, [&](int f) {
        if (f == 0) s.d.down(way[0]);
        s.d.move(way[static_cast<size_t>(f)]);
      });
      s.d.press({key::kEscape, mod::kNone});
      s.d.up(way.back());
    }
    s.press("marks");
    s.settle();
  }
  // Marks in a wide picture: all of its columns at once.
  s.to("flat");
  for (int i = 0; i < 8; ++i) s.d.drag(s.flatAt((1.0 + 1.6 * i) * bar, 300.0 * (1 + i % 3)), s.flatAt((2.2 + 1.6 * i) * bar, 900.0), 6);
  s.landed();
  (void)s.bell("Pad", 8000.0, -9.0);
  const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), s.trackOf("Pad"));
  for (const MarkLook look : {MarkLook::Cloud, MarkLook::Outline, MarkLook::Contours}) {
    EqMarks m;
    (void)m.set({{std::make_shared<const EqShape>(eq, 48000.0), 0}}, {look, true, eq.id});
    std::vector<uint32_t> texels(kRows, 0xFF303030u), layer(kRows);
    bool strokes = false;
    const auto t0 = Clock::now();
    int columns = 0;
    for (int64_t n = 0; static_cast<double>(n) * kC < 15.0 * bar; ++n, ++columns) (void)m.over(static_cast<double>(n) * kC, static_cast<double>(n + 1) * kC, texels.data(), layer.data(), strokes);
    const auto t1 = Clock::now();
    m.outlines(0.0, 15.0 * bar, [](const EqMarks::Outline&) {});
    const auto t2 = Clock::now();
    m.outlines(0.0, 15.0 * bar, [](const EqMarks::Outline&) {});
    const auto us = [](auto a, auto b) { return std::chrono::duration<double, std::micro>(b - a).count(); };
    MESSAGE("eq marks " << std::string(kMarkLookIds[static_cast<size_t>(look)]) << ": " << m.size() << " marks, " << us(t0, t1) / columns << " us a column (" << columns << " of them); its lines " << us(t1, t2) << " us, again " << us(t2, Clock::now()) << " us");
  }
  const Vec2 mid = s.middle();
  s.to("turned");
  const auto t1 = Clock::now();
  constexpr int kLooks = 2000;
  int met = 0;
  for (int i = 0; i < kLooks; ++i) met += s.turn().spotAt({mid.x + static_cast<float>(i % 400) - 200.0f, mid.y}).has_value() ? 1 : 0;
  MESSAGE("land: " << std::chrono::duration<double, std::micro>(Clock::now() - t1).count() / kLooks << " us a look (" << met << " met it)");
}
