// DR.2: the Drum Sequencer's pattern kernel (pq/engine/drum_pattern.h), one drumBar call = one bar (it runs once per
// bar on the audio thread, at the bar's first block):
//   drum/bar 16 steps backbeat        the typical bar: 16 straight steps in 4/4, Backbeat, every knob at its default,
//                                     2 s bars, a bar without a fill
//   drum/bar 16 steps backbeat fill   the same, the phrase's last bar (Fill 1 beat)
//   drum/bar 64 steps density 2 fill  the worst case the plan names: 64 straight steps, Density 2, Ghosts 2, Open 2,
//                                     Subdivide 1, Fill 2 beats, Tension (the most ghosts), the phrase's last bar
//   drum/bar 64 steps 7/8 fill        the same in 7/8 (3+2+2): the steps do not divide into the beats, so every
//                                     field is read twice (on-beat and on-step bumps blended)
//   drum/grid 64 steps                of the worst case: the fields + step features alone
//   drum/roles 64 steps density 2     of the worst case: the mapping (nine role rows) alone
#include <cstdint>
#include <memory>
#include <string>

#include "pq/engine/drum_pattern.h"
#include "pq_bench.h"

namespace {

namespace e = pq::engine;

void benchBar(pq::bench::Runner& runner, const std::string& name, int32_t steps, bool worst, bool fillBar, int32_t beats,
              bool pages = false) {
  runner.add("drum/" + name, [steps, worst, fillBar, beats, pages](pq::bench::Context& ctx) {
    const e::DrumFigure fig = e::drumStraightFigure(steps);
    e::DrumFrame frame;
    frame.beats = beats;
    frame.groups = e::autoDrumGroups(beats);
    e::DrumParams p;
    if (worst) {
      p.feel = e::DrumFeel::Tension;
      p.density = 2.0f;
      p.ghosts = 2.0f;
      p.open = 2.0f;
      p.subdivide = 1.0f;
      p.fill = 2.0f;
    }
    if (pages)  // DS.2: every page off neutral (every drum's post-pass runs: a filled row thinned, bars, chance)
      for (int32_t r = 0; r < e::kDrumRoleCount; ++r) {
        p.mix[static_cast<size_t>(r)] = 0.7f;
        p.chance[static_cast<size_t>(r)] = 0.8f;
        p.bars[static_cast<size_t>(r)] = 0xFFFEu;
      }
    const e::DrumKitShape kit = e::drumFullKit(3);
    auto bar = std::make_unique<e::DrumBar>();
    const int32_t barInPhrase = fillBar ? p.phrase - 1 : 1;
    ctx.measure(
        [&] {
          e::DrumCarry carry;
          e::drumBar(fig, frame, p, kit, barInPhrase, carry, *bar);
          pq::bench::doNotOptimize(bar->count);
        },
        1, "ns/bar");
  });
}

}  // namespace

void addDrumBenches(pq::bench::Runner& runner) {
  benchBar(runner, "bar 16 steps backbeat", 16, false, false, 4);
  benchBar(runner, "bar 16 steps backbeat fill", 16, false, true, 4);
  benchBar(runner, "bar 64 steps density 2 fill", 64, true, true, 4);
  benchBar(runner, "bar 64 steps 7/8 fill", 64, true, true, 7);
  benchBar(runner, "bar 16 steps backbeat pages", 16, false, false, 4, true);  // DS.2
  benchBar(runner, "bar 64 steps density 2 fill pages", 64, true, true, 4, true);
  runner.add("drum/grid 64 steps", [](pq::bench::Context& ctx) {
    const e::DrumFigure fig = e::drumStraightFigure(64);
    const e::DrumFrame frame;
    e::DrumGrid grid;
    ctx.measure(
        [&] {
          e::drumGrid(fig, frame, grid);
          pq::bench::doNotOptimize(grid.n);
        },
        1, "ns/bar");
  });
  runner.add("drum/roles 64 steps density 2", [](pq::bench::Context& ctx) {
    const e::DrumFigure fig = e::drumStraightFigure(64);
    const e::DrumFrame frame;
    e::DrumGrid grid;
    e::drumGrid(fig, frame, grid);
    e::DrumRoles roles;
    ctx.measure(
        [&] {
          e::drumRoles(grid, e::DrumFeel::Tension, 2.0, 4.0, 2.0, 12345u, roles);
          pq::bench::doNotOptimize(roles.anchor[0]);
        },
        1, "ns/bar");
  });
}
