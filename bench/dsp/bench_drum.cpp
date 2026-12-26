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
//   drum/bar 16 steps fills 16 seeds  DF.3: the phrase's last bar with the longest fill (Fill at its maximum: 4 beats;
//                                     before DF.3 the knob stopped at 2), 16 seeds × the feels in turn (every family
//                                     and path), per bar. Minus "drum/bar 16 steps backbeat" ≈ the fill's own cost
// DF.1: the Drum Sequencer STAGE (pq/engine/drum_seq.h "Live changes"), one 256-frame block at 48 kHz per call, the
// engine time moving 1024 samples (21 ms: past kDrumSeqLiveMs) per call, the song playing on, a held gate, 2 s bars:
//   drum/stage block <steps> idle     a block with no change (the live check: 13 mapped slots compared)
//   drum/stage block <steps> live     the same with Density moving every call: each block rebuilds the running bar
//                                     (and the bar built ahead for the last 180 ms of a bar). live − idle = the
//                                     rebuild's cost
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/engine/drum_pattern.h"
#include "pq/engine/drum_seq.h"
#include "pq/engine/note_stage.h"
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

void benchFills(pq::bench::Runner& runner) {
  runner.add("drum/bar 16 steps fills 16 seeds", [](pq::bench::Context& ctx) {
    const e::DrumFigure fig = e::drumStraightFigure(16);
    const e::DrumFrame frame;
    const e::DrumKitShape kit = e::drumFullKit(3);
    auto bar = std::make_unique<e::DrumBar>();
    ctx.measure(
        [&] {
          for (int32_t seed = 0; seed < 16; ++seed) {
            e::DrumParams p;
            p.feel = static_cast<e::DrumFeel>(seed % e::kDrumFeelCount);
            p.fill = e::drumSeqParamInfo(e::DrumSeqParamId::Fill).max;
            p.seed = seed;
            e::DrumCarry carry;
            e::drumBar(fig, frame, p, kit, p.phrase - 1, carry, *bar);
            pq::bench::doNotOptimize(bar->count);
          }
        },
        16, "ns/bar");
  });
}

void benchStage(pq::bench::Runner& runner, int32_t steps, bool live) {
  runner.add("drum/stage block " + std::to_string(steps) + (live ? " live" : " idle"), [steps, live](pq::bench::Context& ctx) {
    auto im = std::make_shared<e::DrumSeqImage>();
    for (int32_t r = 0; r < e::kDrumRoleCount; ++r) im->kit.key[static_cast<size_t>(r)] = static_cast<int16_t>(36 + r);
    im->kit.toms = 3;
    im->kit.tomKey = {60, 59, 58};
    if (steps != 16) {  // a section of `steps` equal steps over each bar (4 beats)
      e::DrumSeqSection sec;
      sec.start = 0;
      sec.end = int64_t{1} << 40;
      sec.period = pq::kTicksPerWhole;
      sec.n = steps;
      sec.beats = 4;
      sec.sub = steps / 4;
      for (int32_t k = 0; k < steps; ++k) sec.src[static_cast<size_t>(k)] = k * pq::kTicksPerWhole / steps;
      im->sections.push_back(sec);
    }
    e::DrumSeqParams p;
    p.pattern.fill = 2.0f;
    using M = e::DrumSeqStage::Mapping;
    std::vector<M> map = {{e::DrumSeqParamId::Density, 0, 2.0f, 0.0f}};
    for (int32_t r = 0; r < e::kDrumRoleCount; ++r) map.push_back({e::drumLevelParam(static_cast<e::DrumRole>(r)), 1, 2.0f, 0.0f});
    e::DrumSeqStage st(p, map, im);
    st.setIndex(0);
    const pq::TempoPoint tp[] = {{0, 120.0}};
    const pq::TempoMap tempo = pq::TempoMap::create(tp).value();
    pq::TimeSigMap sigs;
    std::vector<float> params = {0.5f, 0.5f};
    e::EventBuffer in(16), out(4096);
    int64_t t = 0, song = 0;  // engine time 1024 per call (the rate limit passes), the song contiguous
    bool gate = true;
    uint32_t flip = 0;
    ctx.measure(
        [&] {
          in.clear();
          if (gate) {
            in.push(e::noteOn(0, 1, 261.6f, e::kDrumGateFullVelocity));
            gate = false;
          }
          if (live) params[0] = (++flip & 1) != 0 ? 0.55f : 0.5f;
          const e::ClockSegment seg{0, 256, true, song};
          e::NoteStageBlock b;
          b.time = t;
          b.frames = 256;
          b.clock.tempo = &tempo;
          b.clock.signatures = &sigs;
          b.clock.sampleRate = 48000.0;
          b.clock.segments = &seg;
          b.clock.numSegments = 1;
          b.params = params;
          out.clear();
          (void)st.process(b, in.list(), out);
          t += 1024;
          song += 256;
          pq::bench::doNotOptimize(out.size());
        },
        1, "ns/block");
  });
}

}  // namespace

void addDrumBenches(pq::bench::Runner& runner) {
  if (std::getenv("PQ_BENCH_SHELVED") == nullptr) return;  // OPT K: the Drum Sequencer is shelved (pq/views/shelved.h)
  for (const int32_t steps : {16, 64})
    for (const bool live : {false, true}) benchStage(runner, steps, live);
  benchBar(runner, "bar 16 steps backbeat", 16, false, false, 4);
  benchBar(runner, "bar 16 steps backbeat fill", 16, false, true, 4);
  benchBar(runner, "bar 64 steps density 2 fill", 64, true, true, 4);
  benchBar(runner, "bar 64 steps 7/8 fill", 64, true, true, 7);
  benchFills(runner);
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
