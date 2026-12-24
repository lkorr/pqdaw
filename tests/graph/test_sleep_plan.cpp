// T1.x-silence (SPEC §7.7): the scheduler's sleep plan (pq/graph/schedule.h "Sleep plan"): which regions of the global
// stages may sleep, grouped into segments with their sources, states, waking params and fills.
#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "pq/graph/infer.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"
#include "pq/graph/schedule.h"

using namespace pq::graph;

namespace {

struct Compiled {
  std::string text;
  ParseResult parsed;
  PatchLibrary lib;
  TypedPatch typed;
  Schedule sched;
};

void compile(Compiled& c, std::string_view src, bool sleep = true, bool voiceContext = false) {
  c.text = std::string(src);
  c.parsed = parseDetailed(c.text, "test.pqp");
  REQUIRE(c.parsed.ok());
  c.lib.add(c.parsed.file);
  InferOptions io;
  io.library = &c.lib;
  io.voiceContext = voiceContext;
  InferResult inf = inferDetailed(c.parsed.file.patches[0], io);
  REQUIRE(inf.ok());
  OptimiseOptions oo;
  oo.sampleRate = 48000.0;
  auto opt = optimise(std::move(inf.typed), oo);
  REQUIRE(opt.ok());
  c.typed = std::move(opt.value());
  ScheduleOptions so;
  so.sleep = sleep;
  ScheduleResult r = scheduleDetailed(c.typed, so);
  REQUIRE(r.ok());
  c.sched = std::move(r.schedule);
}

uint32_t sleepingRegions(const Schedule& s) {
  uint32_t n = 0;
  for (const RegionSleep& r : s.sleep.regions) n += r.segment != kNone ? 1u : 0u;
  return n;
}

std::vector<SleepStateKind> kinds(const Schedule& s, const SleepSegment& g) {
  std::vector<SleepStateKind> k;
  for (uint32_t i = g.firstState; i < g.firstState + g.numStates; ++i) k.push_back(s.sleep.states[i].kind);
  std::sort(k.begin(), k.end());
  return k;
}

}  // namespace

TEST_CASE("sleep plan: a feedback delay sleeps as one segment fed by its input (T1.x-silence)") {
  Compiled c;
  compile(c, R"(
patch Echo {
  in    x : audio
  param fb = 0.5 [0..0.95]
  out   y : audio
  d = delay(x + d * fb, 10ms, 100ms)
  y = x + d * 0.3
}
)");
  const Schedule& s = c.sched;
  REQUIRE(s.sleep.segments.size() == 1);
  const SleepSegment& g = s.sleep.segments[0];
  CHECK(g.feedback);
  CHECK(g.numSources == 1);  // the root input
  CHECK(s.sleep.sources[g.firstSource].kind == Operand::Kind::External);
  REQUIRE(g.numStates == 1);
  CHECK(s.sleep.states[g.firstState].kind == SleepStateKind::Delay);
  CHECK(s.sleep.states[g.firstState].tail == 4800 + 3);
  CHECK(g.tailFrames == 4803);
  CHECK(g.numParams == 0);  // a coefficient (fb) does not wake it
  CHECK(s.sleep.dormantCapable);
  // Every Block / Loop region sleeps; the one read by the output fills its buffer.
  uint32_t fills = 0;
  for (uint32_t r = 0; r < s.regions.size(); ++r) {
    // TX.smooth: the param ramps' region (fb's ramp) stays awake: one compare per ramp and block.
    const bool ramps = s.regions[r].numOps > 0 && s.ops[s.regions[r].firstOp].kernel == pq::dsp::Atom::ParamRamp;
    if (s.regions[r].kind == RegionKind::Control || ramps) {
      CHECK(s.sleep.regions[r].segment == kNone);
      continue;
    }
    CHECK(s.sleep.regions[r].segment == 0);
    fills += s.sleep.regions[r].numFills;
  }
  CHECK(fills == 1);
}

TEST_CASE("sleep plan: generators and offsets keep a region awake (T1.x-silence)") {
  {
    Compiled c;  // an LFO beside the signal: its phase moves on its own
    compile(c, R"(
patch Trem {
  in    x : audio
  out   y : audio
  y = x * (0.5 + 0.5 * sine(phasor(5Hz)))
}
)");
    // FD.6 (schedule.h "Order", free-running items): the LFO has a region of its own; the multiply that reads the input is
    // the other region, and that one sleeps. CP.7: the LFO sleeps while the multiply does (the host moves its phase on), in
    // a segment of its own: what else it moved would not have to be silent for the multiply to sleep.
    const Schedule& s = c.sched;
    uint32_t lfo = kNone, rest = kNone;
    for (uint32_t r = 0; r < s.regions.size(); ++r) {
      if (s.regions[r].kind != RegionKind::Block) continue;
      bool phasor = false;
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i)
        phasor = phasor || (s.ops[i].kind == OpKind::Kernel && s.ops[i].kernel == pq::dsp::Atom::Phasor);
      (phasor ? lfo : rest) = r;
    }
    REQUIRE(lfo != kNone);
    REQUIRE(rest != kNone);
    CHECK(lfo < rest);
    REQUIRE(s.sleep.segments.size() == 2);
    REQUIRE(s.sleep.regions[lfo].segment != kNone);
    REQUIRE(s.sleep.regions[rest].segment != kNone);
    CHECK(s.sleep.regions[lfo].segment != s.sleep.regions[rest].segment);
    const SleepSegment& own = s.sleep.segments[s.sleep.regions[lfo].segment];
    CHECK(own.numSources == 0);
    CHECK(own.readBy == 1u << s.sleep.regions[rest].segment);
    CHECK_FALSE(own.voices);
    CHECK(kinds(s, own) == std::vector<SleepStateKind>{SleepStateKind::Phase});
    CHECK(s.sleep.segments[s.sleep.regions[rest].segment].numSources == 1);
    CHECK(s.sleep.segments[s.sleep.regions[rest].segment].readBy == 0);
    CHECK(c.sched.sleep.dormantCapable);
  }
  {
    Compiled c;  // FD.6: a patch of generators only has no signal to wait for: one region, as before, awake
    compile(c, R"(
patch Lfo {
  out   y : audio
  y = 0.5 * sine(phasor(5Hz))
}
)");
    uint32_t blocks = 0;
    for (const Region& r : c.sched.regions) blocks += r.kind == RegionKind::Block;
    CHECK(blocks == 1);
    CHECK(sleepingRegions(c.sched) == 0);
  }
  {
    Compiled c;  // an output that is not 0 at silence
    compile(c, R"(
patch Offset {
  in    x : audio
  out   y : audio
  y = z1(x) + 1
}
)");
    CHECK(sleepingRegions(c.sched) == 0);
  }
  {
    Compiled c;  // sleep switched off: no plan
    compile(c, "patch P {\n  in x : audio\n  out y : audio\n  y = z1(x) * 0.5\n}\n", false);
    CHECK(c.sched.sleep.segments.empty());
    CHECK(c.sched.sleep.regions.empty());
  }
}

TEST_CASE("sleep plan: smoothed gains and de-zippered coefficients wake on their params (T1.x-silence)") {
  {
    Compiled c;
    compile(c, R"(
patch Fader {
  in    x : audio
  param vol = 0.5 [0..1]
  out   y : audio
  y = gain(x, vol, 2ms)
}
)");
    REQUIRE(c.sched.sleep.segments.size() == 1);
    const SleepSegment& g = c.sched.sleep.segments[0];
    CHECK(kinds(c.sched, g) == std::vector<SleepStateKind>{SleepStateKind::Smoother});
    CHECK(g.numParams == 1);
  }
  {
    Compiled c;  // Utility's smoothing form: the distance to a param-rate target decays, x − z1(x) is 0 once settled
    compile(c, R"(
patch Smooth {
  in    x : audio
  param a = 0.5 [0..1]
  out   y : audio
  k  = 0.97
  dd = z1(dn)
  dn = dd * k + (z1(a) - a) * k
  y  = x * (a + dn)
}
)");
    REQUIRE(c.sched.sleep.segments.size() == 1);
    const SleepSegment& g = c.sched.sleep.segments[0];
    const std::vector<SleepStateKind> k = kinds(c.sched, g);
    CHECK(std::count(k.begin(), k.end(), SleepStateKind::Memory) == 1);   // dd
    CHECK(std::count(k.begin(), k.end(), SleepStateKind::Settled) == 1);  // z1(a)
    CHECK(g.numParams == 1);
    CHECK(c.sched.sleep.dormantCapable);
  }
}

TEST_CASE("sleep plan: a smoothed gain whose target is a knob's curve sleeps and wakes on the knob") {
  Compiled c;
  compile(c, R"(
patch Out {
  in    x : audio
  param vol = 0.7 [0..1]
  out   y : audio
  y = gain(x, curve(vol, 1, 1), 2ms)
}
)");
  const Schedule& s = c.sched;
  REQUIRE(s.sleep.segments.size() == 1);
  const SleepSegment& g = s.sleep.segments[0];
  CHECK(kinds(s, g) == std::vector<SleepStateKind>{SleepStateKind::Smoother});
  REQUIRE(g.numParams == 1);
  CHECK(s.sleep.params[g.firstParam] == 0);
  CHECK(s.sleep.dormantCapable);
}

TEST_CASE("sleep plan: the voice tail is the voice stage's longest delay line (T1.x-silence)") {
  Compiled c;
  compile(c, R"(
patch Pluck {
  out y : audio voice mono
  e = delay(voice.gate ? 1.0 : 0.0, 20ms, 50ms)
  y = e * 0.5 + z1(e) * 0.1
}
)", true, true);
  CHECK(c.sched.sleep.voiceTailFrames == 2400 + 3);
  Compiled off;
  compile(off, R"(
patch Pluck {
  out y : audio voice mono
  e = delay(voice.gate ? 1.0 : 0.0, 20ms, 50ms)
  y = e * 0.5
}
)", false, true);
  CHECK(off.sched.sleep.voiceTailFrames == 2403);  // kept with sleep off: voice end does not depend on the switch
}

TEST_CASE("sleep plan: values the solver reads count as read outside every segment (T1.x-silence)") {
  // 1.5 + x·0.2 is not 0 at silence and only the solver reads it (the equation's side): its region must run.
  Compiled c;
  compile(c, R"(
patch Solved {
  in x : audio
  out a : audio
  solve(iterations: 4) {
    unknown g = 0
    g * 0.5 + g * g * 0.1 == 1.5 + x * 0.2
  }
  a = g
}
)");
  CHECK(sleepingRegions(c.sched) == 0);
  CHECK_FALSE(c.sched.sleep.dormantCapable);  // the unknown's guess is global state
}


TEST_CASE("sleep plan (AU.dsp, RB-DY H4): a limiter's dB detector is Z by its range; its windows and follower decay") {
  // fast_gain_to_db of silence is −inf: max(0, −inf − ceiling) = 0 for any finite ceiling (ranged or not: the host
  // keeps every param finite), so the hold window, the release follower and the smoothing window see silence.
  for (const char* ceiling : {"param ceiling = -1 [-24..0]", "param ceiling = -1"}) {
    CAPTURE(std::string(ceiling));
    Compiled c;
    compile(c, std::string(R"(
patch Lim {
  in    x : audio
  )") + ceiling + R"(
  out   y : audio
  r  = max(0, fast_gain_to_db(abs(x)) - ceiling)
  gr = window(max(follow(window(r, 3ms), 0, 100ms), follow(window(r, 3ms), 0, 400ms) - 3), 3ms, 2)
  y  = z1(x) * fast_db_to_gain(-gr)
}
)");
    REQUIRE(c.sched.sleep.segments.size() == 1);
    const std::vector<SleepStateKind> k = kinds(c.sched, c.sched.sleep.segments[0]);
    CHECK(std::count(k.begin(), k.end(), SleepStateKind::Decay) == 5);  // three windows, two followers
    CHECK(std::count(k.begin(), k.end(), SleepStateKind::Memory) == 1);
    CHECK(c.sched.sleep.dormantCapable);
  }
  // A knob with a cable on it (GU.1): nothing bounds what its curve and the cable add up to but the clip behind them. Between
  // bounds with 0 inside, silence stays silence; between others it does not.
  for (const bool around0 : {true, false}) {
    CAPTURE(around0);
    Compiled c;
    compile(c, std::string(R"(
patch Lim {
  in    x : audio
  param knob = 0.7 [0..1]
  param cable = 0
  out   y : audio
  c  = db_to_gain(clip(curve(knob, 1, 1) + cable, -24, 0))
  y  = clip(z1(x), )") + (around0 ? "-c" : "c") + R"(, c)
}
)");
    CHECK(c.sched.sleep.dormantCapable == around0);
    CHECK((sleepingRegions(c.sched) != 0) == around0);
  }
  {
    Compiled c;  // a ceiling that moves on its own (an LFO): r is neither Z nor constant, the follower never rests
    compile(c, R"(
patch Lim {
  in    x : audio
  out   y : audio
  r = max(0, fast_gain_to_db(abs(x)) - sine(phasor(1Hz)) * 6)
  y = z1(x) * fast_db_to_gain(-follow(r, 0, 100ms))
}
)");
    CHECK(sleepingRegions(c.sched) == 0);
  }
}

TEST_CASE("sleep plan (AU.dsp, RB-DY H4): a follower on a constant converges, a smoother of constants settles; both wake on "
          "the params they are made of") {
  Compiled c;  // an expander at silence: its reduction is a constant (70 dB here), not 0
  compile(c, R"(
patch Exp {
  in    x : audio
  param t = -40 [-60..0]
  param mix = 1 [0..1]
  out   y : audio
  lvl = fast_gain_to_db(max(abs(x), 0.000001))
  gr  = min(follow(max(0, (t - lvl) * 2), 1ms, 100ms), 70)
  y   = x * gain(fast_db_to_gain(-gr) - 1, mix, 2ms)
}
)");
  REQUIRE(c.sched.sleep.segments.size() == 1);
  const SleepSegment& g = c.sched.sleep.segments[0];
  const std::vector<SleepStateKind> k = kinds(c.sched, g);
  CHECK(std::count(k.begin(), k.end(), SleepStateKind::Converged) == 1);
  CHECK(std::count(k.begin(), k.end(), SleepStateKind::Smoother) == 1);
  CHECK(g.numParams == 2);  // t (the follower's input), mix (the smoother's target)
  CHECK(c.sched.sleep.dormantCapable);
}

namespace {
// The sleep segment of the region holding the (one) op of kernel `k`, kNone: it always runs.
uint32_t segmentOf(const Schedule& s, pq::dsp::Atom k) {
  for (uint32_t r = 0; r < s.regions.size(); ++r)
    for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i)
      if (s.ops[i].kind == OpKind::Kernel && s.ops[i].kernel == k) return r < s.sleep.regions.size() ? s.sleep.regions[r].segment : kNone;
  FAIL("no such op");
  return kNone;
}
}  // namespace

namespace {
// AQ.8: every tap of kernel `k`: its segment stays awake while the tap is looked at although its input is silent.
bool awakeWhileWatched(const Schedule& s, pq::dsp::Atom k) {
  bool any = false;
  for (uint32_t r = 0; r < s.regions.size(); ++r)
    for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i) {
      if (s.ops[i].kind != OpKind::Kernel || s.ops[i].kernel != k) continue;
      any = true;
      const uint32_t g = r < s.sleep.regions.size() ? s.sleep.regions[r].segment : kNone;
      const uint64_t watch = i < s.watchOf.size() ? s.watchOf[i] : 0;
      if (g != kNone && (watch == 0 || (s.sleep.segments[g].liveWatch & watch) != watch)) return false;
    }
  return any;
}
}  // namespace

TEST_CASE("sleep plan (MX.10): an analysis tap sleeps only while what it records is silent — a tap after a per-sample "
          "loop that an LFO drives stays awake (AQ.8: while somebody looks); a tap of the silent input sleeps with it") {
  {
    Compiled c;  // (a Math module with y[-1]: its face's tap reads the loop's output and the LFO it is fed)
    compile(c, R"(
patch Loop {
  in    x : audio
  out   y : audio
  a = 0.5 * sine(phasor(5Hz))
  q = a * 0.2 + z1(q) * 0.8
  t = signal_tap(a, q, q, q, 1)
  u = trace_tap(2, a, q, a)
  y = x
}
)");
    CHECK(awakeWhileWatched(c.sched, pq::dsp::Atom::SignalTap));
    CHECK(awakeWhileWatched(c.sched, pq::dsp::Atom::TraceTap));
  }
  {
    Compiled c;  // a tap of the input (and of a delay of it): silent with it, so it sleeps with its segment
    compile(c, R"(
patch Quiet {
  in    x : audio
  out   y : audio
  d = z1(x) * 0.5
  t = signal_tap(x, x, d, d, 1)
  y = d
}
)");
    const uint32_t g = segmentOf(c.sched, pq::dsp::Atom::SignalTap);
    REQUIRE(g != kNone);
    CHECK(c.sched.sleep.segments[g].numSources == 1);  // the root input
  }
}

TEST_CASE("sleep plan (AQ.8): a segment waits for what must be silent, not for what only sets a coefficient, scales it or "
          "feeds a display") {
  // Behind the voices' sum: an LFO and an envelope on a cutoff, an LFO times the sum — with and without a knob's ring that
  // shows how far they move it. The sum is all the segment waits for; the ring adds what it shows while it is looked at.
  const char* const filters[] = {"svf(x, 1000 + 400 * lfo + 500 * env, 0.7, 1, mode: 0, stages: 2)", "z1(lfo * x)",
                                 "svf((1 + 0.5 * lfo) * x, 900, 0.7, 1, mode: 0, stages: 1)"};
  for (const char* y : filters)
    for (const bool ring : {false, true}) {
      CAPTURE(std::string(y));
      CAPTURE(ring);
      Compiled c;
      compile(c, std::string(R"(
patch P {
  out y : audio
  x = voice_sum(sine(phasor(voice.hz)) * voice.velocity)
  lfo = sine(phasor(1Hz))
  env = follow(abs(x), 5ms, 200ms)
)") + (ring ? "  t = trace_tap(1, 400 * lfo + 500 * env)\n" : "") + "  y = " + y + "\n}\n", true, true);
      const Schedule& s = c.sched;
      REQUIRE(!s.sleep.segments.empty());
      REQUIRE(s.sleep.sourceWatch.size() == s.sleep.sources.size());
      uint32_t always = 0, shown = 0, phases = 0;
      uint64_t live = 0;
      for (const SleepSegment& g : s.sleep.segments) {
        if (kinds(s, g) == std::vector<SleepStateKind>{SleepStateKind::Phase}) {  // CP.7: the LFO's own: it waits for its readers
          ++phases;
          CHECK(g.numSources == 0);
          CHECK(g.readBy != 0);
          live |= g.liveWatch;
          continue;
        }
        for (uint32_t k = g.firstSource; k < g.firstSource + g.numSources; ++k) {
          CHECK(s.sleep.sources[k].kind == Operand::Kind::Buffer);
          always += s.sleep.sourceWatch[k] == 0 ? 1u : 0u;
          shown += s.sleep.sourceWatch[k] != 0 ? 1u : 0u;
        }
        live |= g.liveWatch;
      }
      CHECK(phases == 1);
      CHECK(always == s.sleep.segments.size() - phases);  // each: the sum alone
      // The ring shows the LFO however silent the sum is: while it is looked at the LFO keeps the segment awake (a source
      // when it is an earlier stage's, as here; a live value of the segment's own stage: liveWatch).
      CAPTURE(live);
      CAPTURE(shown);
      CHECK((live != 0 || shown != 0) == ring);
    }
}

// DQ.1a (pq/graph/schedule.h "Voice cones"): a keyed kit's pads are voice cones — per pad its condition (a bool of the
// voice stage's Control region: key == pad key), the states H relies on (the trigger's rise, the envelope's z1) and
// whole regions of its own (the scheduler orders each cone's items together); the sum and the voice output run. Off with
// ScheduleOptions::voiceCones = false, and with sleep off.
TEST_CASE("sleep plan (AQ.23): an oversampled feedback loop sleeps with its converters and what follows; an LFO that moves it "
          "runs on alone") {
  {
    Compiled c;
    compile(c, R"(
patch Loop {
  in    x : audio
  param fb = 0.5 [0..0.95]
  out   y : audio
  oversample(8) {
    d = delay(x + d * fb, 10ms, 100ms)
  }
  y = z1(d)
}
)");
    const Schedule& s = c.sched;
    REQUIRE(s.sleep.segments.size() == 1);
    const SleepSegment& g = s.sleep.segments[0];
    CHECK(g.feedback);
    CHECK(g.numSources == 1);  // the root input
    CHECK(g.tailFrames == 8 * 4800 + 3);  // of the line's own rate
    uint32_t delays = 0, decays = 0, memories = 0;
    for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k) {
      const SleepStateKind kind = s.sleep.states[k].kind;
      delays += kind == SleepStateKind::Delay, decays += kind == SleepStateKind::Decay, memories += kind == SleepStateKind::Memory;
    }
    CHECK(delays == 1);
    CHECK(decays == 2);  // up and down
    CHECK(memories == 1);
    CHECK(s.sleep.dormantCapable);
    bool inner = false;
    for (uint32_t r = 0; r < s.regions.size(); ++r) {
      const bool ramps = s.regions[r].numOps > 0 && s.ops[s.regions[r].firstOp].kernel == pq::dsp::Atom::ParamRamp;
      if (s.regions[r].kind == RegionKind::Control || ramps) continue;
      CHECK(s.sleep.regions[r].segment == 0);
      inner = inner || s.regions[r].factor == 8;
    }
    CHECK(inner);
  }
  {
    Compiled c;
    compile(c, R"(
patch Swept {
  in    x : audio
  out   y : audio
  lfo = sine(phasor(3Hz))
  oversample(4) {
    d = delay(x + d * 0.5, 7ms + 2ms * lfo, 20ms)
  }
  y = d
}
)");
    const Schedule& s = c.sched;
    REQUIRE(s.sleep.segments.size() == 1);
    CHECK_FALSE(s.sleep.dormantCapable);  // the LFO
    uint32_t loops = 0, live = 0;
    for (uint32_t r = 0; r < s.regions.size(); ++r) {
      if (s.regions[r].kind == RegionKind::Loop) {
        ++loops;
        CHECK(s.regions[r].factor == 4);
        CHECK(s.sleep.regions[r].segment == 0);
      }
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps; ++i)
        if (s.ops[i].kind == OpKind::Kernel && s.ops[i].kernel == pq::dsp::Atom::Phasor) {
          ++live;
          CHECK(s.sleep.regions[r].segment == kNone);
        }
    }
    CHECK(loops == 1);
    CHECK(live == 1);
  }
}

TEST_CASE("sleep plan (CP.7): what a constant 0 is scaled to is silence: nothing behind it stays awake, and no param of it wakes it") {
  Compiled c;  // a track nothing plays into: a VCA, then something with memory
  compile(c, R"(
patch Unfed {
  param v = 0.7 [0..2]
  param on = 1 [0..1]
  param fc = 1000 [20..20000]
  out   y : audio
  x = 0 * v
  s = select(on > 0.5, x, x * 0.5)
  y = svf(s, fc, 1) + z1(x)
}
)");
  const Schedule& s = c.sched;
  REQUIRE(s.sleep.segments.size() == 1);
  CHECK(s.sleep.dormantCapable);
  const SleepSegment& g = s.sleep.segments[0];
  CHECK(g.numSources == 0);
  CHECK(kinds(s, g) == std::vector<SleepStateKind>{SleepStateKind::Memory, SleepStateKind::Decay});

  Compiled r;  // added to a signal: through the ramp the block reads it by, which rests on 0
  compile(r, R"(
patch Mix {
  in    x : audio
  param v = 0.7 [0..2]
  param fc = 1000 [20..20000]
  out   y : audio
  y = svf(x + 0 * v, fc, 1)
}
)");
  REQUIRE(r.sched.sleep.segments.size() == 1);
  CHECK(r.sched.sleep.dormantCapable);
  CHECK(r.sched.sleep.segments[0].numSources == 1);  // x alone

  Compiled k;  // not 0: a constant offset keeps what remembers it awake, as ever
  compile(k, R"(
patch Offset {
  param v = 0.7 [0..2]
  param fc = 1000 [20..20000]
  out   y : audio
  y = svf(0.1 * v, fc, 1)
}
)");
  CHECK(k.sched.sleep.segments.empty());
  CHECK_FALSE(k.sched.sleep.dormantCapable);
}

TEST_CASE("sleep plan (CP.7): an LFO sleeps unless something reads it that may run while its input is silent") {
  auto phase = [](const Schedule& s) -> const SleepSegment* {  // the segment that holds the phasor
    for (const SleepSegment& g : s.sleep.segments)
      for (uint32_t k = g.firstState; k < g.firstState + g.numStates; ++k)
        if (s.sleep.states[k].kind == SleepStateKind::Phase) return &g;
    return nullptr;
  };
  {
    Compiled c;  // voices read it: it runs while one does; its rate's knob is a param of it (its step is a new one)
    compile(c, R"(
patch Vibrato {
  param rate = 5 [0.1..20]
  out   y : audio
  lfo = shared(sine(phasor(rate)))
  y = voice_sum(sine(phasor(voice.hz * (1 + 0.01 * lfo))) * voice.velocity)
}
)", true, true);
    const SleepSegment* g = phase(c.sched);
    REQUIRE(g != nullptr);
    CHECK(g->voices);
    CHECK(g->readBy == 0);
    CHECK(g->numParams == 1);
    CHECK(c.sched.sleep.dormantCapable);
  }
  {
    Compiled c;  // two effects share it, behind the voices: each still sleeps alone, it while both do
    compile(c, R"(
patch Two {
  in    b : audio
  out   y : audio
  out   z : audio
  lfo = sine(phasor(1Hz))
  x = voice_sum(sine(phasor(voice.hz)) * voice.velocity)
  y = svf(x, 1000 + 400 * lfo, 0.7, 1)
  z = svf(b, 1000 + 400 * lfo, 0.7, 1)
}
)", true, true);
    const SleepSegment* g = phase(c.sched);
    REQUIRE(g != nullptr);
    CHECK_FALSE(g->voices);
    uint32_t filters = 0, bits = 0;
    for (uint32_t k = 0; k < c.sched.sleep.segments.size(); ++k)
      if (&c.sched.sleep.segments[k] != g) {
        ++filters, bits |= 1u << k;
        CHECK(c.sched.sleep.segments[k].numSources == 1);
      }
    CHECK(filters == 2);
    CHECK(g->readBy == bits);
  }
  {
    // Three rates computed from a knob, beside a face's trace_tap: with one among them the control ops share buffers (without:
    // schedule.h "5. Buffers", each such value has its own), and each phase is still known. Auto Filter's face beside a Chorus.
    Compiled c;
    compile(c, R"(
patch Three {
  in    x : audio
  param rate = 5 [0.1..20]
  out   y : audio
  a = sine_hz(2 + tanh(0.3 * rate))
  b = sine_hz(1 + tanh(0.7 * rate + 1))
  d = sine_hz(3 * tanh(0.9 * rate - 2) + 4)
  t = trace_tap(1, 0.5 * rate)
  y = x * a * b * d
}
)");
    std::vector<uint32_t> writes(c.sched.buffers.size(), 0);
    for (const Op& op : c.sched.ops)
      for (const Operand& o : c.sched.outputsOf(op))
        if (o.kind == Operand::Kind::Buffer) ++writes[o.index];
    uint32_t phases = 0, reused = 0;
    for (const SleepState& st : c.sched.sleep.states) {
      if (st.kind != SleepStateKind::Phase) continue;
      ++phases;
      const Operand& hz = c.sched.operands[c.sched.ops[st.op].firstOperand];
      REQUIRE(hz.kind == Operand::Kind::Buffer);
      reused += writes[hz.index] > 1 ? 1u : 0u;
    }
    CHECK(phases == 3);
    REQUIRE(reused > 0);  // (else this case shows nothing: find another text)
    CHECK(c.sched.sleep.dormantCapable);
  }
  // What it is not: a phase that its input resets or whose rate moves is no longer known without running it, and one that is
  // heard, or that something with memory of its own follows, runs.
  for (const char* y : {"x * sine(phasor(5Hz, x > 0.5))", "x * sine(phasor(5 + follow(abs(x), 5ms, 20ms)))", "x + 0.1 * sine(phasor(5Hz))",
                        "x * z1(sine(phasor(5Hz)))"}) {
    CAPTURE(std::string(y));
    Compiled c;
    compile(c, std::string("patch Not {\n  in  x : audio\n  out y : audio\n  y = ") + y + "\n}\n");
    CHECK(phase(c.sched) == nullptr);
    CHECK_FALSE(c.sched.sleep.dormantCapable);
  }
}

TEST_CASE("DQ.1a voice cones: each pad of a keyed kit is a cone of whole regions with its states; off when asked") {
  const char* src = R"(patch Kit {
  out out : audio global mono
  k = voice.key
  e0 = max(gate_to_real(rise(and(voice.gate, k == 36))), z1(e0) * 0.999)
  e1 = max(gate_to_real(rise(and(voice.gate, k == 37))), z1(e1) * 0.998)
  e2 = max(gate_to_real(rise(and(voice.gate, k == 38))), z1(e2) * 0.997)
  out = voice_sum((sin(e0 * 30) * e0 + sin(e1 * 41) * e1 + sin(e2 * 52) * e2) * voice.velocity)
})";
  Compiled c;
  compile(c, src, true, true);
  const Schedule& s = c.sched;
  REQUIRE(s.cones.cones.size() == 3);
  REQUIRE(s.cones.regions.size() == s.regions.size());
  std::vector<uint32_t> regionsOf(3, 0);
  for (uint32_t r = 0; r < s.regions.size(); ++r) {
    const VoiceConeRegion& cr = s.cones.regions[r];
    if (cr.cone == kNone) continue;
    REQUIRE(cr.cone < 3);
    ++regionsOf[cr.cone];
    CHECK(s.regions[r].kind != RegionKind::Control);
    CHECK(s.regions[r].stage == s.stages[s.cones.cones[cr.cone].stage].index);
  }
  for (uint32_t k = 0; k < 3; ++k) {
    const VoiceCone& cone = s.cones.cones[k];
    CAPTURE(k);
    CHECK(regionsOf[k] >= 1);
    CHECK(s.stages[cone.stage].poly == Poly::Voice);
    REQUIRE(cone.cond.kind == Operand::Kind::Buffer);
    CHECK(s.buffers[cone.cond.index].cls == Buffer::Class::Pattern);
    uint32_t memory = 0;
    for (uint32_t q = cone.firstState; q < cone.firstState + cone.numStates; ++q)
      memory += s.cones.states[q].kind == SleepStateKind::Memory ? 1u : 0u;
    CHECK(memory == 2);  // the rise and the z1
  }
  Compiled off;
  {
    off.text = src;
    off.parsed = parseDetailed(off.text, "test.pqp");
    REQUIRE(off.parsed.ok());
    off.lib.add(off.parsed.file);
    InferOptions io;
    io.library = &off.lib;
    io.voiceContext = true;
    InferResult inf = inferDetailed(off.parsed.file.patches[0], io);
    REQUIRE(inf.ok());
    OptimiseOptions oo;
    oo.sampleRate = 48000.0;
    auto opt = optimise(std::move(inf.typed), oo);
    REQUIRE(opt.ok());
    off.typed = std::move(opt.value());
    ScheduleOptions so;
    so.voiceCones = false;
    ScheduleResult r = scheduleDetailed(off.typed, so);
    REQUIRE(r.ok());
    CHECK_FALSE(r.schedule.cones.any());
  }
  Compiled noSleep;
  compile(noSleep, src, false, true);
  CHECK_FALSE(noSleep.sched.cones.any());
}

// BR.AG: planVoiceCones finds each condition again on the final schedule by its node and kernel among the bool Control
// ops of a voice stage. By node alone it took the node's first Control op of a voice stage. Two pads here, keyed by
// k == 36 and k > 40 (two kernels); the earlier condition op is made an op of the later one's node, as a node that
// lowers to two Control ops would be: the later cone keeps its own condition (not the earlier op's value), and the
// earlier condition, whose node now has no op, plans no cone.
TEST_CASE("BR.AG voice cones: a condition is its node's bool op of the first schedule, not the node's first Control op") {
  Compiled c;
  compile(c, R"(patch Kit {
  out out : audio global mono
  k = voice.key
  e0 = max(gate_to_real(rise(and(voice.gate, k == 36))), z1(e0) * 0.999)
  e1 = max(gate_to_real(rise(and(voice.gate, k > 40))), z1(e1) * 0.998)
  out = voice_sum((sin(e0 * 30) * e0 + sin(e1 * 41) * e1) * voice.velocity)
})", true, true);
  REQUIRE(c.sched.cones.cones.size() == 2);
  std::vector<VoiceConeCondition> conditions;
  draftVoiceCones(c.sched, &conditions);
  REQUIRE(conditions.size() == 2);
  Schedule s = c.sched;
  auto opOf = [&](const VoiceConeCondition& cond) {
    uint32_t at = kNone;
    for (uint32_t i = 0; i < s.ops.size(); ++i)
      if (s.ops[i].node == cond.node && s.ops[i].kernel == cond.kernel && s.ops[i].channel == 0) at = i;
    return at;
  };
  uint32_t first = opOf(conditions[0]), second = opOf(conditions[1]);
  REQUIRE(first != kNone);
  REQUIRE(second != kNone);
  if (first > second) std::swap(first, second);
  REQUIRE(s.ops[first].kernel != s.ops[second].kernel);
  const Operand secondOut = s.operands[s.ops[second].firstOperand + s.ops[second].numIn];
  const Operand firstOut = s.operands[s.ops[first].firstOperand + s.ops[first].numIn];
  REQUIRE_FALSE((firstOut.kind == secondOut.kind && firstOut.index == secondOut.index));
  s.ops[first].node = s.ops[second].node;  // that node now lowers to two Control ops, the other one first
  planVoiceCones(s, conditions);
  REQUIRE(s.cones.cones.size() == 1);
  CHECK(s.cones.cones[0].cond.kind == secondOut.kind);
  CHECK(s.cones.cones[0].cond.index == secondOut.index);
  // A condition that names no op of the schedule (the right node, another kernel): no cone.
  std::vector<VoiceConeCondition> wrong = conditions;
  for (VoiceConeCondition& w : wrong) w.kernel = pq::dsp::Atom::Count_;
  planVoiceCones(s, wrong);
  CHECK_FALSE(s.cones.any());
  // Unchanged, the conditions plan the cones the schedule has.
  Schedule again = c.sched;
  planVoiceCones(again, conditions);
  CHECK(again.cones.cones.size() == 2);
}
