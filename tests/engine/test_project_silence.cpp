// T1.x-silence (SPEC §7.7) at the project level: the image's silence reports (ProcessContext::outSilent / tailsDone /
// dormant) drive the units and the engine.
//   - a unit whose image is dormant is skipped while its buses stay silent (as T3.17-fix2's idle units), bit-exactly:
//     the same samples as running every unit; within the −120 dBFS tail cut of never sleeping;
//   - silent buses are marked by their producer's report, so the units reading them sleep too;
//   - CP.7: a Return whose sends are all down is skipped while the tracks sound, an instrument with an LFO between its
//     notes; their LFOs are then where running would have brought them;
//   - the engine's idle gate waits for every tail (M3 review M15a): an echo 400 ms after a short note plays as without
//     the gate, where the old gate (quiet + 250 ms of silent output) froze it; and the engine still falls asleep once
//     the last echo has died away.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/core/rt_scope.h"
#include "pq/dsp/curve.h"
#include "pq/engine/engine.h"
#include "pq/engine/note_list.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/graph/parse.h"
#include "idle_project_fixture.h"

namespace graph = pq::graph;
namespace eng = pq::engine;

namespace {

constexpr double kSr = 48000.0;
constexpr uint32_t kBlock = 64;

const char* kDevices = R"(
patch Synth {
  param level = 0.3 [0..1]
  out   out : audio voice mono
  target = voice.gate ? 1.0 : 0.0
  env = z1(env + (target - env) * 0.02)
  out = sine(phasor(voice.hz)) * env * level
}

patch Echo {
  in    x : audio global mono
  param time = 400ms [10ms..1s]
  param fb = 0.2 [0..0.9]
  param mix = 0.5 [0..1]
  out   y : audio global mono
  d = delay(x + d * fb, time, 1s)
  y = x + d * mix
}

patch Verb {
  in    x : audio global mono
  param fb = 0.6 [0..0.9]
  out   y : audio global mono
  c1 = delay(x + c1 * fb, 29.7ms, 40ms)
  c2 = delay(x + c2 * fb, 37.1ms, 40ms)
  m  = (c1 + c2) * 0.5
  d  = delay(w, 5ms, 10ms)
  w  = m + d * 0.5
  y  = d - w * 0.5
}
)";

const char* kTracks = R"(
patch Track {
  param vol = 0.5 [0..1]
  out   out  : audio global mono
  out   send : audio global mono
  e = Echo(Synth())
  out  = gain(e, vol, 2ms)
  send = e * 0.3
}

patch Return {
  in    in : audio global mono
  out   out : audio global mono
  out = Verb(in)
}

patch Master {
  in    in : audio global mono
  out   out : audio global mono
  out = tanh(in)
}
)";

struct Project {
  std::string devText, trackText;
  graph::PatchFile devices, tracks;
  graph::PatchLibrary library;
  graph::ProjectGraph graph;
};

std::unique_ptr<Project> makeProject(uint32_t instruments, bool withReturn = true, const char* tracks = kTracks) {
  auto p = std::make_unique<Project>();
  p->devText = kDevices;
  auto d = graph::parseDetailed(p->devText, "devices.pqp");
  REQUIRE(d.ok());
  p->devices = std::move(d.file);
  p->library.add(p->devices);
  graph::ParseOptions po;
  const auto sigs = graph::signatures(p->devices);
  po.externals = sigs;
  p->trackText = tracks;
  auto t = graph::parseDetailed(p->trackText, "tracks.pqp", po);
  REQUIRE(t.ok());
  p->tracks = std::move(t.file);
  graph::ProjectGraph& g = p->graph;
  g.library = &p->library;
  for (uint32_t k = 0; k < instruments; ++k)
    g.tracks.push_back({k + 1, "T" + std::to_string(k), &p->tracks.patches[0], graph::TrackRole::Instrument, k});
  const uint32_t ret = static_cast<uint32_t>(g.tracks.size());
  if (withReturn) g.tracks.push_back({100, "Return", &p->tracks.patches[1], graph::TrackRole::Return, graph::kNone});
  const uint32_t master = static_cast<uint32_t>(g.tracks.size());
  g.tracks.push_back({101, "Master", &p->tracks.patches[2], graph::TrackRole::Master, graph::kNone});
  for (uint32_t k = 0; k < instruments; ++k) {
    g.wires.push_back({{k, "out"}, {master, "in"}, graph::WireKind::Audio});
    if (withReturn) g.wires.push_back({{k, "send"}, {ret, "in"}, graph::WireKind::Audio});
  }
  if (withReturn) g.wires.push_back({{ret, "out"}, {master, "in"}, graph::WireKind::Audio});
  g.output = {master, "out"};
  return p;
}

eng::ProjectCompileOptions compileOptions(bool sleep) {
  eng::ProjectCompileOptions o;
  o.sampleRate = kSr;
  o.maxBlockFrames = kBlock;
  o.voice.maxVoices = 8;
  o.voice.releaseTimeoutMs = 60.0f;  // the tracks' voices have no monitored output: they end 60 ms after note-off
  o.sleep = sleep;
  return o;
}

struct Render {
  std::vector<float> out;
  uint64_t rtViolations = 0;
  std::vector<uint64_t> idleBlocks;  // per unit at the end
  bool quietAtEnd = false;
  uint64_t firstQuiet = ~uint64_t{0};
};

Render renderProject(uint32_t instruments, bool sleep, bool idleUnits, uint64_t frames) {
  auto proj = makeProject(instruments);
  eng::ProjectCompiler compiler(compileOptions(sleep));
  auto b = compiler.build(proj->graph);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  std::vector<std::unique_ptr<eng::NoteListSource>> notes;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 1;
  pc.idleUnits = idleUnits;
  for (uint32_t k = 0; k < instruments; ++k) {
    // A short note per track, staggered; the last one ends at ≈ 0.3 s.
    notes.push_back(std::make_unique<eng::NoteListSource>(
        std::vector<eng::TimedNote>{{static_cast<int64_t>(2000 * k), 960, 220.0f * (1.0f + 0.25f * static_cast<float>(k)), 0.8f, 0.5f}}));
    pc.eventSources.push_back(notes.back()->source());
  }
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = *prog.value();
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  Render r;
  std::vector<float> l(kBlock);
  float* outs[1] = {l.data()};
  for (uint64_t t = 0; t < frames; t += kBlock) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 1;
    ab.frames = kBlock;
    ab.frameTime = static_cast<int64_t>(t);
    r.rtViolations += pq::alloc_trap::countRtViolations([&] {
      pq::DenormalGuard dg;
      program.process(ab);
    });
    r.out.insert(r.out.end(), l.begin(), l.end());
    if (program.quiet() && r.firstQuiet == ~uint64_t{0}) r.firstQuiet = t;
    if (!program.quiet()) r.firstQuiet = ~uint64_t{0};
  }
  for (uint32_t u = 0; u < program.numUnits(); ++u) r.idleBlocks.push_back(program.unitStats(u).idleBlocks);
  r.quietAtEnd = program.quiet();
  return r;
}

}  // namespace

TEST_CASE("project silence: dormant units are skipped bit-exactly; silent buses let their readers sleep (T1.x-silence)") {
  constexpr uint64_t kFrames = 48000 * 8;
  const Render skip = renderProject(3, true, true, kFrames);
  const Render run = renderProject(3, true, false, kFrames);
  const Render never = renderProject(3, false, false, kFrames);
  REQUIRE(skip.out.size() == run.out.size());
  bool same = true;
  double diff = 0.0, peak = 0.0;
  for (size_t i = 0; i < skip.out.size(); ++i) {
    same = same && skip.out[i] == run.out[i];
    diff = std::max(diff, static_cast<double>(std::fabs(skip.out[i] - never.out[i])));
    peak = std::max(peak, static_cast<double>(std::fabs(never.out[i])));
  }
  CHECK(same);  // skipping a dormant unit changes nothing
  MESSAGE("project: peak " << peak << ", max |sleeping - never sleeping| " << diff);
  CHECK(peak > 0.05);
  CHECK(diff <= 1e-5);  // the tails' −120 dBFS cut
  // Every unit (3 instruments, the return, the master) ends up skipped once its tails have died away.
  REQUIRE(skip.idleBlocks.size() == 5);
  for (uint64_t ib : skip.idleBlocks) CHECK(ib > 300);  // the echoes ring for ≈ 5.5 s of the 8 (to −180 dBFS)
  for (uint64_t ib : run.idleBlocks) CHECK(ib == 0);
  CHECK(skip.quietAtEnd);
  CHECK(never.quietAtEnd);  // no sleep plan: tails are not tracked (the T3.17 behaviour)
  // Quiet (for the engine's gate) only once the last echo and the reverb are below −120 dBFS: well after the notes.
  CHECK(skip.firstQuiet > 48000);
  CHECK(skip.rtViolations == 0);
}

TEST_CASE("project silence (CP.7): a Return behind a closed send is skipped while the track sounds, an instrument with an LFO between "
          "its notes; both come back as if they had run") {
  const char* tracks = R"(
patch Track {
  out   out  : audio global mono
  out   send : audio global mono
  e = Synth()
  lfo = shared(sine(phasor(0.7Hz)))
  out  = e * (0.6 + 0.4 * lfo)
  send = e * 0.3
}

patch Return {
  in    in : audio global mono
  param open = 0 [0..1]
  out   out : audio global mono
  lfo = sine(phasor(0.9Hz))
  out = Verb(gain(in, open, 2ms)) * (1 + 0.5 * lfo)
}

patch Master {
  in    in : audio global mono
  out   out : audio global mono
  out = tanh(in)
}
)";
  constexpr uint64_t kBlocks = 9000, kOpen = 1500, kShut = 1700, kGap = 4000, kNote = 7000;
  struct Result {
    std::vector<float> out;
    std::vector<std::vector<uint64_t>> idle;  // per block, per unit
    uint64_t rtViolations = 0;
  };
  auto render = [&](bool idleUnits) {
    auto proj = makeProject(1, true, tracks);
    eng::ProjectCompileOptions co = compileOptions(true);
    co.paramLinks = {{1, "open", 0}};
    eng::ProjectCompiler compiler(co);
    auto b = compiler.build(proj->graph);
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
    eng::NoteListSource notes({{0, static_cast<int64_t>(kGap * kBlock), 220.0f, 0.8f, 0.5f},
                               {static_cast<int64_t>(kNote * kBlock + 21), 48000, 330.0f, 0.8f, 0.5f}});
    eng::ProjectConfig pc;
    pc.sampleRate = kSr;
    pc.maxBlockFrames = kBlock;
    pc.numOut = 1;
    pc.idleUnits = idleUnits;
    pc.eventSources.push_back(notes.source());
    auto prog = eng::ProjectProgram::create(pc, b.value().layout);
    REQUIRE(prog.ok());
    eng::ProjectProgram& program = *prog.value();
    program.reserveProjectParams(1);
    program.adoptProjectParams();
    program.projectParams()[0] = 0.0f;
    for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
    Result r;
    std::vector<float> l(kBlock);
    float* outs[1] = {l.data()};
    for (uint64_t k = 0; k < kBlocks; ++k) {
      if (k == kOpen || k == kShut) program.projectParams()[0] = k == kOpen ? 0.8f : 0.0f;
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      ab.frameTime = static_cast<int64_t>(k * kBlock);
      r.rtViolations += pq::alloc_trap::countRtViolations([&] {
        pq::DenormalGuard dg;
        program.process(ab);
      });
      r.out.insert(r.out.end(), l.begin(), l.end());
      std::vector<uint64_t> idle;
      for (uint32_t u = 0; u < program.numUnits(); ++u) idle.push_back(program.unitStats(u).idleBlocks);
      r.idle.push_back(std::move(idle));
    }
    return r;
  };
  const Result on = render(true), all = render(false);
  CHECK(on.rtViolations == 0);
  REQUIRE(on.idle[0].size() == 3);  // the track, the return, the master
  size_t differs = 0;
  while (differs < on.out.size() && on.out[differs] == all.out[differs]) ++differs;
  CHECK(differs == on.out.size());
  auto slept = [&](uint32_t unit, uint64_t from, uint64_t to) { return on.idle[to - 1][unit] - on.idle[from][unit]; };
  CHECK(slept(1, 100, kOpen) == kOpen - 101);  // the track sounds, its send is down
  CHECK(slept(1, kOpen - 1, kShut + 1) == 0);
  CHECK(slept(1, kGap - 100, kGap) == 99);     // the reverb's tail is over
  CHECK(slept(0, 0, kGap) == 0);
  CHECK(slept(0, kNote - 500, kNote) == 499);  // between the notes
  CHECK(slept(0, kNote - 1, kNote + 100) == 0);
  float open = 0.0f, shut = 0.0f;
  for (size_t i = 0; i < on.out.size(); ++i) (i < kGap * kBlock ? open : shut) = std::max(i < kGap * kBlock ? open : shut, std::fabs(on.out[i]));
  CHECK(open > 0.05f);
  CHECK(shut > 0.05f);  // the second note is heard
}

// OP.4: a silent bus is neither scanned nor, once zeros are published for a window that held nothing else, published
// again. What readMeters() returns must be what scanning every block gives: per window (the blocks since the previous
// read) the peak, the mean square over ALL its frames (silent blocks included) and the last sample; windows read at
// several cadences, across sound -> tail -> silence -> sound again (a second note wakes the idle units).
TEST_CASE("project meters: a bus read through its silence equals scanning every block (OP.4)") {
  for (const uint32_t every : {1u, 16u, 37u, 400u}) {
    CAPTURE(every);
    auto proj = makeProject(2);
    eng::ProjectCompiler compiler(compileOptions(true));
    auto b = compiler.build(proj->graph);
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
    eng::ProjectLayout layout = b.value().layout;
    layout.busMetered.assign(layout.busWidth.size(), 1);
    REQUIRE(layout.outputBus < layout.busWidth.size());
    constexpr uint64_t kFrames = 48000 * 14;
    constexpr int64_t kSecond = 48000 * 9;  // after every tail has died away: the units are idle, the buses silent
    std::vector<std::unique_ptr<eng::NoteListSource>> notes;
    eng::ProjectConfig pc;
    pc.sampleRate = kSr;
    pc.maxBlockFrames = kBlock;
    pc.numOut = 1;
    pc.idleUnits = true;
    for (uint32_t k = 0; k < 2; ++k) {
      std::vector<eng::TimedNote> list{{static_cast<int64_t>(2000 * k), 960, 220.0f * (1.0f + 0.25f * static_cast<float>(k)), 0.8f, 0.5f}};
      if (k == 0) list.push_back({kSecond, 960, 330.0f, 0.8f, 0.5f});
      notes.push_back(std::make_unique<eng::NoteListSource>(std::move(list)));
      pc.eventSources.push_back(notes.back()->source());
    }
    auto prog = eng::ProjectProgram::create(pc, layout);
    REQUIRE(prog.ok());
    eng::ProjectProgram& program = *prog.value();
    for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
    std::vector<uint32_t> buses(layout.busWidth.size());
    for (uint32_t i = 0; i < buses.size(); ++i) buses[i] = i;
    std::vector<eng::BusLevel> levels(buses.size());
    std::vector<float> l(kBlock);
    float* outs[1] = {l.data()};
    uint64_t rtViolations = 0, windows = 0, silentWindows = 0, loudAfterSilence = 0, wrong = 0;
    float peak = 0.0f;
    double sumSq = 0.0;
    uint64_t n = 0, block = 0;
    for (uint64_t t = 0; t < kFrames; t += kBlock, ++block) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      ab.frameTime = static_cast<int64_t>(t);
      rtViolations += pq::alloc_trap::countRtViolations([&] {
        pq::DenormalGuard dg;
        program.process(ab);
      });
      for (const float x : l) {
        peak = std::max(peak, std::fabs(x));
        sumSq += static_cast<double>(x) * x;
      }
      n += kBlock;
      if ((block + 1) % every != 0) continue;
      program.readMeters(buses, levels);
      const eng::BusLevel& out = levels[layout.outputBus];  // the device's output is this bus
      const double ms = sumSq / static_cast<double>(n);
      const bool ok = out.channels == 1 && out.peak[0] == peak &&
                      std::fabs(static_cast<double>(out.meanSquare[0]) - ms) <= 1e-5 * ms + 1e-30 &&
                      (peak != 0.0f || out.meanSquare[0] == 0.0f);
      if (!ok) {
        ++wrong;
        if (wrong <= 3) MESSAGE("window ending at block " << block << ": peak " << out.peak[0] << " want " << peak << ", ms "
                                << out.meanSquare[0] << " want " << ms);
      }
      // Every other metered bus: zero levels exactly when its window was silent is checked through the output bus's
      // producers too (a track bus that reads 0 while the output is loud would be a stale fast path).
      ++windows;
      if (peak == 0.0f) ++silentWindows;
      else if (silentWindows > 0 && t >= static_cast<uint64_t>(kSecond)) ++loudAfterSilence;
      peak = 0.0f;
      sumSq = 0.0;
      n = 0;
    }
    CHECK(wrong == 0);
    CHECK(rtViolations == 0);
    CHECK(windows > 10);
    CHECK(silentWindows > 0);      // the fast path's windows
    CHECK(loudAfterSilence > 0);   // and the meter came back with the second note
    bool idled = false;
    for (uint32_t u = 0; u < program.numUnits(); ++u) idled = idled || program.unitStats(u).idleBlocks > 0;
    CHECK(idled);
  }
}

TEST_CASE("project silence: the stdlib reverb/delay fixture falls fully asleep after its tails (T1.x-silence)") {
  // The acceptance fixture (idle_project_fixture.h; 30 tracks in bench/engine/bench_silence.cpp), 6 tracks here.
  constexpr uint32_t kFixtureTracks = 6;
  auto proj = idle_fixture::makeProject(kFixtureTracks);
  REQUIRE(proj != nullptr);
  eng::ProjectCompiler compiler(compileOptions(true));
  auto b = compiler.build(proj->graph);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  // Every track's chain sleeps as segments (the instrument units' global stage, the return, the master).
  for (uint32_t u = 0; u < compiler.numUnits(); ++u) {
    INFO("unit " << u);
    CHECK_FALSE(compiler.unit(u).schedule->sleep.segments.empty());
    CHECK(compiler.unit(u).schedule->sleep.dormantCapable);
  }
  std::vector<std::unique_ptr<eng::NoteListSource>> notes;
  eng::ProjectConfig pc;
  pc.sampleRate = kSr;
  pc.maxBlockFrames = kBlock;
  pc.numOut = 2;
  for (uint32_t k = 0; k < kFixtureTracks; ++k) {
    notes.push_back(std::make_unique<eng::NoteListSource>(idle_fixture::chord(k)));
    pc.eventSources.push_back(notes.back()->source());
  }
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  eng::ProjectProgram& program = *prog.value();
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program.publish(u, std::move(b.value().images[u])).ok());
  std::vector<float> l(kBlock), r(kBlock);
  float* outs[2] = {l.data(), r.data()};
  double peak = 0.0;
  uint64_t allAsleepFrom = ~uint64_t{0}, rt = 0;
  std::vector<uint64_t> before(program.numUnits(), 0);
  for (uint64_t t = 0; t < 48000 * 14; t += kBlock) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = static_cast<int64_t>(t);
    rt += pq::alloc_trap::countRtViolations([&] {
      pq::DenormalGuard dg;
      program.process(ab);
    });
    for (float x : l) peak = std::max(peak, static_cast<double>(std::fabs(x)));
    bool all = true;
    for (uint32_t u = 0; u < program.numUnits(); ++u) {
      all = all && program.unitStats(u).idleBlocks == before[u] + 1;
      before[u] = program.unitStats(u).idleBlocks;
    }
    if (all && allAsleepFrom == ~uint64_t{0}) allAsleepFrom = t;
    if (!all) allAsleepFrom = ~uint64_t{0};
  }
  MESSAGE("stdlib fixture (" << kFixtureTracks << " tracks): peak " << peak << ", every unit skipped from " << allAsleepFrom / 48000.0
                             << " s on");
  CHECK(peak > 0.05);
  CHECK(allAsleepFrom >= 48000 * 3);  // not before the echoes have died away …
  CHECK(allAsleepFrom <= 48000 * 13);  // … but then for good
  CHECK(program.quiet());
  CHECK(rt == 0);
}

TEST_CASE("engine silence: the idle gate waits for every tail (M3 review M15a; T1.x-silence)") {
  auto renderEngine = [](float sleepAfterMs, bool sleep, uint64_t frames, bool& asleepAtEnd, uint64_t& asleepBlocks) {
    eng::EngineConfig ec;
    ec.sampleRate = kSr;
    ec.blockFrames = kBlock;
    ec.numOut = 1;
    ec.maxSlots = 4;
    ec.sleepAfterMs = sleepAfterMs;
    auto engine = eng::Engine::create(ec);
    REQUIRE(engine.ok());
    eng::Engine& e = *engine.value();
    auto proj = makeProject(1, false);  // instrument + echo → master: nothing else masks the gap before the echo
    eng::ProjectCompiler compiler(compileOptions(sleep));
    auto b = compiler.build(proj->graph);
    REQUIRE(b.ok());
    auto prog = eng::ProjectProgram::create(e.projectConfig(), b.value().layout);
    REQUIRE(prog.ok());
    for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(prog.value()->publish(u, std::move(b.value().images[u])).ok());
    e.setProgram(std::move(prog.value()));
    std::vector<float> out, l(kBlock);
    float* outs[1] = {l.data()};
    for (uint64_t t = 0; t < frames; t += kBlock) {
      if (t == 4800) e.audition(0, 330.0f, 100.0f, 960);  // a 20 ms note at 0.1 s; its first echo at 0.5 s
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      pq::DenormalGuard dg;
      e.process(ab);
      out.insert(out.end(), l.begin(), l.end());
    }
    asleepAtEnd = e.asleep();
    asleepBlocks = e.stats().asleepBlocks;
    return out;
  };
  constexpr uint64_t kFrames = 48000 * 9;
  bool a1 = false, a2 = false, a3 = false;
  uint64_t s1 = 0, s2 = 0, s3 = 0;
  const std::vector<float> gated = renderEngine(100.0f, true, kFrames, a1, s1);
  const std::vector<float> free = renderEngine(0.0f, true, kFrames, a2, s2);
  const std::vector<float> legacy = renderEngine(100.0f, false, kFrames, a3, s3);  // no sleep plan: no tail tracking
  REQUIRE(gated.size() == free.size());
  auto energy = [](const std::vector<float>& x, uint64_t from, uint64_t to) {
    double e = 0.0;
    for (uint64_t i = from; i < to && i < x.size(); ++i) e += static_cast<double>(x[i]) * x[i];
    return e;
  };
  bool same = true;
  for (size_t i = 0; i < gated.size(); ++i) same = same && gated[i] == free[i];
  CHECK(same);                                         // the gate never cut a tail
  CHECK(energy(gated, 24000, 26000) > 1e-3);           // the first echo, 400 ms after the note
  CHECK(energy(legacy, 24000, 26000) < energy(gated, 24000, 26000) * 1e-3);  // the old gate froze it (M15a)
  CHECK(a1);                                           // and it still sleeps once every tail is done
  CHECK(s1 > 0);
  CHECK_FALSE(a2);
}

// AF.0 (engine-block-3): an audition on a slot no unit reads (a MIDI track that plays nothing) never ended: the engine
// stayed awake for good, and once maxAuditions of them had piled up no clicked note sounded on any track.
TEST_CASE("AF.0 engine: auditions on a slot nothing reads end, let the engine sleep and leave room for others") {
  eng::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = kBlock;
  ec.numOut = 1;
  ec.maxSlots = 4;
  ec.sleepAfterMs = 100.0f;
  auto engine = eng::Engine::create(ec);
  REQUIRE(engine.ok());
  eng::Engine& e = *engine.value();
  auto proj = makeProject(1, false);
  eng::ProjectCompiler compiler(compileOptions(true));
  auto b = compiler.build(proj->graph);
  REQUIRE(b.ok());
  auto prog = eng::ProjectProgram::create(e.projectConfig(), b.value().layout);
  REQUIRE(prog.ok());
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(prog.value()->publish(u, std::move(b.value().images[u])).ok());
  e.setProgram(std::move(prog.value()));
  uint64_t rt = 0;
  auto run = [&](uint64_t frames) {
    float peak = 0.0f;
    std::vector<float> l(kBlock);
    float* outs[1] = {l.data()};
    for (uint64_t t = 0; t < frames; t += kBlock) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      rt += pq::alloc_trap::countRtViolations([&] {
        pq::DenormalGuard dg;
        e.process(ab);
      });
      for (float x : l) peak = std::max(peak, std::fabs(x));
    }
    return peak;
  };
  (void)run(48000);
  REQUIRE(e.asleep());
  e.audition(2, 330.0f, 100.0f, 960);  // (slot 2: no track of the project)
  CHECK(run(48000) == 0.0f);
  CHECK(e.asleep());
  for (int i = 0; i < 40; ++i) {
    e.audition(2, 330.0f, 100.0f, 960);
    (void)run(kBlock);
  }
  (void)run(4800);
  e.audition(0, 330.0f, 100.0f, 960);
  CHECK(run(9600) > 0.01f);
  CHECK(rt == 0);
}

// M4 review M4: the project param block and the param ring grow while the engine runs (a project with more params
// than the engine was made for plays every stored value), and the writes stay in order across a ring change. L1: an
// idle unit no longer compares its linked params every block, so the generation it skips by must move with every
// write: a write to a sleeping unit's linked param wakes it in the next block.
TEST_CASE("engine: the project param block and the param ring grow while running; idle units still wake on a write (M4, L1)") {
  eng::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = kBlock;
  ec.numOut = 1;
  ec.maxSlots = 4;
  ec.sleepAfterMs = 0.0f;
  ec.numProjectParams = 4;
  ec.paramRing = 4;
  auto engine = eng::Engine::create(ec);
  REQUIRE(engine.ok());
  eng::Engine& e = *engine.value();
  auto proj = makeProject(1, false);
  eng::ProjectCompileOptions co = compileOptions(true);
  co.paramLinks = {{0, "vol", 2}};
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(proj->graph);
  REQUIRE(b.ok());
  auto prog = eng::ProjectProgram::create(e.projectConfig(), b.value().layout);
  REQUIRE(prog.ok());
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(prog.value()->publish(u, std::move(b.value().images[u])).ok());
  e.setProgram(std::move(prog.value()));
  eng::ProjectProgram& program = *e.program();
  std::vector<float> l(kBlock);
  float* outs[1] = {l.data()};
  auto run = [&](int blocks) {
    for (int i = 0; i < blocks; ++i) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      pq::DenormalGuard dg;
      e.process(ab);
    }
  };
  CHECK(e.setParam(2, 0.25f));
  run(4);
  CHECK(program.projectParams()[2] == 0.25f);
  {  // VP.9: a control mapping's CC writes the param block in the block that drains it (RtScope on the block)
    eng::LiveRouteDesc d;
    eng::LiveControlDesc c;
    c.sources = 1u;
    c.kind = eng::ControlSource::Cc;
    c.number = 74;
    c.param = 2;
    c.takeover = eng::ControlTakeover::None;
    c.state = std::make_shared<eng::ControlState>();
    d.controls.push_back(c);
    auto img = eng::LiveRouteImage::build(d);
    REQUIRE(img.ok());
    e.liveInput().publish(std::move(img.value()));
    eng::RawMidi m;
    m.status = 0xB0;
    m.d1 = 74;
    m.d2 = 127;
    REQUIRE(e.liveInput().ports().push(0, m));
    {
      pq::RtScope rt;
      run(1);
    }
    CHECK(program.projectParams()[2] == 1.0f);
    e.liveInput().publish(nullptr);
    e.liveInput().collect(true);
  }
  CHECK(e.setParam(2, 0.25f));
  run(2);
  CHECK(program.projectParams()[2] == 0.25f);
  // More writes than the ring holds would be dropped: grow it (and the block) first, as ProjectLink does.
  CHECK(e.setParam(1, 1.0f));  // into the old ring
  program.reserveProjectParams(1000);
  e.growParamRing(1024);
  CHECK(e.paramRingCapacity() >= 1024);
  CHECK(program.projectParamCapacity() == 1000);
  bool all = true;
  for (uint32_t s = 3; s < 1000; ++s) all = all && e.setParam(s, static_cast<float>(s));
  CHECK(all);
  CHECK(e.setParam(1, 2.0f));  // into the new ring: after the old ring's write
  run(1);
  REQUIRE(program.projectParams().size() == 1000);
  CHECK(program.projectParams()[1] == 2.0f);
  CHECK(program.projectParams()[2] == 0.25f);  // copied over from the old block
  CHECK(program.projectParams()[999] == 999.0f);
  e.collect();  // frees the old ring
  // A unit linked past the old block size (a new link after the growth: a rebuild, as ProjectLink's) reads its value.
  compiler.setParamLinks({{0, "vol", 900}});
  auto tb = compiler.rebuild(proj->graph, {});
  REQUIRE(tb.ok());
  CHECK(tb.value().compiled == 1);  // T0's unit (its links changed)
  REQUIRE(program.publishTopology(tb.value().layout, std::move(tb.value().units)).ok());
  CHECK(e.setParam(900, 0.125f));
  run(1000);  // the swap, then nothing sounds or changes: the units go idle
  uint32_t t0 = 0;
  while (t0 < program.numUnits() && program.layout().units[t0].name != "T0") ++t0;
  REQUIRE(t0 < program.numUnits());
  const auto vols = program.params(t0);
  CHECK(std::find(vols.begin(), vols.end(), 0.125f) != vols.end());
  const uint64_t idle0 = program.unitStats(t0).idleBlocks;
  run(10);
  REQUIRE(program.unitStats(t0).idleBlocks == idle0 + 10);  // asleep, skipping the link scan
  CHECK(e.setParam(900, 0.5f));
  run(1);
  CHECK(program.unitStats(t0).idleBlocks == idle0 + 10);  // the write woke it (its param changed)
  const auto vols2 = program.params(t0);
  CHECK(std::find(vols2.begin(), vols2.end(), 0.5f) != vols2.end());
}

TEST_CASE("engine: a unit at rest runs in the block after a curve it reads was published, and rests again") {
  eng::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = kBlock;
  ec.numOut = 1;
  ec.maxSlots = 4;
  ec.sleepAfterMs = 0.0f;
  auto engine = eng::Engine::create(ec);
  REQUIRE(engine.ok());
  eng::Engine& e = *engine.value();
  std::string tracks = kTracks;
  const std::string plain = "gain(e, vol, 2ms)";
  REQUIRE(tracks.find(plain) != std::string::npos);
  tracks.replace(tracks.find(plain), plain.size(), "gain(e, curve(vol, 1, 1), 2ms)");
  auto proj = makeProject(1, false, tracks.c_str());
  auto linear = [](double top) { return pq::dsp::compileCurve(pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, 0.0, top)); };
  pq::EpochReclaimer rec{1};
  pq::dsp::CurveSlot slot(linear(1.0)), other(linear(1.0));
  const std::vector<const pq::dsp::CurveSlot*> slots{nullptr, &slot};
  eng::Resources res;
  res.curves = slots;
  eng::ProjectCompileOptions co = compileOptions(true);
  co.resources = &res;
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(proj->graph);
  REQUIRE(b.ok());
  auto prog = eng::ProjectProgram::create(e.projectConfig(), b.value().layout);
  REQUIRE(prog.ok());
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(prog.value()->publish(u, std::move(b.value().images[u])).ok());
  e.setProgram(std::move(prog.value()));
  eng::ProjectProgram& program = *e.program();
  std::vector<float> l(kBlock);
  float* outs[1] = {l.data()};
  auto run = [&](int blocks) {
    for (int i = 0; i < blocks; ++i) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      pq::RtScope rt;
      pq::DenormalGuard dg;
      e.process(ab);
    }
  };
  run(2000);
  uint32_t t0 = 0;
  while (t0 < program.numUnits() && program.layout().units[t0].name != "T0") ++t0;
  REQUIRE(t0 < program.numUnits());
  auto idle = [&] { return program.unitStats(t0).idleBlocks; };
  uint64_t at = idle();
  run(10);
  REQUIRE(idle() == at + 10);  // at rest
  at = idle();
  REQUIRE(other.publish(linear(0.25), rec));  // a curve it does not read
  run(10);
  CHECK(idle() == at + 10);
  at = idle();
  REQUIRE(slot.publish(linear(0.5), rec));
  run(1);
  CHECK(idle() == at);
  run(2000);
  at = idle();
  run(10);
  CHECK(idle() == at + 10);
}

// AQ.16: there is one param generation for the whole project; a unit is told "changed" (and its image makes its param pass)
// only when a param it reads has another value. A moving lane on one track used to cost every unit that pass, per block.
namespace {
class ParamPasses final : public eng::ProgramImage {  // counts the blocks whose params may differ from the block before
public:
  ParamPasses(std::unique_ptr<eng::ProgramImage> inner, int& passes) : inner_(std::move(inner)), passes_(passes) {}
  void process(eng::ProcessContext& ctx) noexcept override {
    if (!ctx.paramsUnchanged) ++passes_;
    inner_->process(ctx);
  }
  const graph::StateLayout& stateLayout() const noexcept override { return inner_->stateLayout(); }
  const eng::ImageInterface& io() const noexcept override { return inner_->io(); }
  eng::StateArena stateArena() noexcept override { return inner_->stateArena(); }
  uint64_t rejectedBlocks() const noexcept override { return inner_->rejectedBlocks(); }

private:
  std::unique_ptr<eng::ProgramImage> inner_;
  int& passes_;
};
}  // namespace

TEST_CASE("engine (AQ.16): a param that moves costs only the units that read it a param pass") {
  eng::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = kBlock;
  ec.numOut = 1;
  ec.maxSlots = 4;
  ec.sleepAfterMs = 0.0f;
  ec.idleUnits = false;  // every unit runs in every block
  ec.numProjectParams = 4;
  auto engine = eng::Engine::create(ec);
  REQUIRE(engine.ok());
  eng::Engine& e = *engine.value();
  auto proj = makeProject(2, false);
  eng::ProjectCompileOptions co = compileOptions(true);
  co.paramLinks = {{0, "vol", 0}, {1, "vol", 1}};
  eng::ProjectCompiler compiler(co);
  auto b = compiler.build(proj->graph);
  REQUIRE(b.ok());
  auto prog = eng::ProjectProgram::create(e.projectConfig(), b.value().layout);
  REQUIRE(prog.ok());
  std::vector<int> passes(b.value().images.size(), 0);
  for (uint32_t u = 0; u < b.value().images.size(); ++u) {
    eng::UnitImage image = std::move(b.value().images[u]);
    image.image = std::make_unique<ParamPasses>(std::move(image.image), passes[u]);
    REQUIRE(prog.value()->publish(u, std::move(image)).ok());
  }
  e.setProgram(std::move(prog.value()));
  eng::ProjectProgram& program = *e.program();
  std::vector<float> l(kBlock);
  float* outs[1] = {l.data()};
  auto run = [&](int blocks) {
    for (int i = 0; i < blocks; ++i) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      pq::RtScope rt;
      pq::DenormalGuard dg;
      e.process(ab);
    }
  };
  auto unit = [&](const char* name) {
    uint32_t u = 0;
    while (u < program.numUnits() && program.layout().units[u].name != name) ++u;
    REQUIRE(u < program.numUnits());
    return u;
  };
  const uint32_t t0 = unit("T0"), t1 = unit("T1");
  CHECK(e.setParam(0, 0.5f));
  CHECK(e.setParam(1, 0.5f));
  run(4);
  CHECK(passes[t0] >= 1);  // a new image reads them all
  CHECK(passes[t1] >= 1);
  std::fill(passes.begin(), passes.end(), 0);
  run(8);
  for (int n : passes) CHECK(n == 0);
  for (int k = 0; k < 8; ++k) {
    CHECK(e.setParam(0, 0.5f + 0.05f * static_cast<float>(k + 1)));
    run(1);
  }
  run(2);
  for (uint32_t u = 0; u < passes.size(); ++u) CHECK(passes[u] == (u == t0 ? 8 : 0));
  CHECK(program.params(t0)[0] == doctest::Approx(0.9f));  // (and params() may have been written through: one pass)
  run(2);
  CHECK(passes[t0] == 9);
  CHECK(e.setParam(1, 0.5f));  // the value it has
  run(2);
  CHECK(passes[t1] == 0);
}

// TMM.13-fix1 L4: a timeline that cannot register with the sample reclaimer (every reader slot taken) would read frame
// tables and sample residencies without QSBR protection: the engine is refused instead of running unprotected.
TEST_CASE("engine: no reader slot left on the sample reclaimer refuses the engine (TMM.13-fix1 L4)") {
  pq::EpochReclaimer reclaimer(1);
  eng::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = kBlock;
  ec.numOut = 1;
  ec.maxSlots = 4;
  ec.timeline.sampleReclaimer = &reclaimer;
  auto first = eng::Engine::create(ec);
  REQUIRE(first.ok());
  auto second = eng::Engine::create(ec);  // the one slot is the first engine's
  REQUIRE_FALSE(second.ok());
  CHECK(second.error().message.find("reader slot") != std::string::npos);
  first.value().reset();  // its slot is free again
  CHECK(eng::Engine::create(ec).ok());
}
