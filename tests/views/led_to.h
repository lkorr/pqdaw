#pragma once

// VS.22: where a pointer has to go on the Visualizer's land for a place of the song, for the tests that lead a tool there.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

#include "../../src/views/src/visualizer/turn_view.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::views::vtest {

// `from`: what the press at `press` met. A held pointer goes over the plane it started on, which is level, or leans towards the viewer when
// it is seen flat (Land::led). Found by going there.
inline ui::Vec2 ledTo(const visualizer::TurnView& turn, ui::Vec2 press, const visualizer::Land::Place& from, double tick, double hz) {
  const visualizer::Land& land = turn.ground();
  const visualizer::TurnView::Window& w = turn.window();
  const float F = turn.across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))), T = static_cast<float>(2.0 * (tick - w.t0) / (w.t1 - w.t0) - 1.0);
  const auto off = [&](ui::Vec2 p) {
    const auto at = land.led(p, from);
    return ui::Vec2{at.F - F, at.T - T};
  };
  ui::Vec2 p = press;
  for (int i = 0; i < 40; ++i) {
    const ui::Vec2 e = off(p), x = off({p.x + 1.0f, p.y}), y = off({p.x, p.y + 1.0f});
    if (std::hypot(e.x, e.y) < 1e-4f) return p;
    const float a = x.x - e.x, b = y.x - e.x, c = x.y - e.y, d = y.y - e.y, det = a * d - b * c;
    REQUIRE(det != 0.0f);
    const ui::Vec2 step{-(d * e.x - b * e.y) / det, -(a * e.y - c * e.x) / det};
    const float k = std::min(1.0f, 60.0f / std::max(1.0f, std::hypot(step.x, step.y)));  // (not beyond an edge at once)
    p = {p.x + k * step.x, p.y + k * step.y};
  }
  FAIL("no way there");
  return p;
}

}  // namespace pq::views::vtest
