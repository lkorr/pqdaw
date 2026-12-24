// AF.2: a unit's understudy (pq/engine/project_program.h "Understudies"): falling asleep only while both sides agree,
// what is heard at every change-over, waking from a cleared state, images and topologies that arrive meanwhile.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/audio_workers.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/engine/source_taps.h"
#include "pq/graph/parse.h"
#include "pq/graph/project.h"

namespace graph = pq::graph;
namespace eng = pq::engine;
using eng::SleepPhase;
using eng::SleepWant;

namespace {

constexpr double kSr = 48000.0;
constexpr uint32_t kBlock = 64;
constexpr uint32_t blocksOf(double seconds) { return static_cast<uint32_t>(seconds * kSr / kBlock) + 1; }

// Tones of the song position only (stateless: the beat runs at 1 per second).
const char* kPatches = R"(
patch Tone {
  param g = 0.5 [0..1]
  out out : audio global mono
  out = sine(transport.beat * 220) * g
}
patch Quarter {
  param g = 0.5 [0..1]
  out out : audio global mono
  out = sine(transport.beat * 220 + 0.25) * g
}
patch Louder {
  param g = 0.5 [0..1]
  out out : audio global mono
  out = sine(transport.beat * 220) * g * 1.01
}
patch Tail {
  param g = 0.5 [0..1]
  out out : audio global mono
  x = sine(transport.beat * 220) * g
  d = delay(x + d * 0.5, 50ms, 1s)
  out = x + d
}
patch Synth {
  param g = 0.5 [0..1]
  out out : audio global mono
  out = voice_sum(sine(transport.beat * 220) * gate_to_real(voice.gate) * g)
}
patch Renamed {
  param g = 0.5 [0..1]
  out other : audio global mono
  other = voice_sum(sine(transport.beat * 220) * gate_to_real(voice.gate) * g)
}
patch Held {
  param g = 0.5 [0..1]
  out out : audio global mono
  out = sine(transport.beat * 220) * g
}
patch Other {
  param g = 0.5 [0..1]
  out out : audio global mono
  out = sine(phasor(331Hz)) * 0.2 * g
}
patch M {
  in in : audio global mono
  out out : audio global mono
  out = in
}
)";

struct Notes {  // one held note, from the first block; starts again when asked
  uint32_t id = 0;
  uint32_t restarts = 0;
  bool start = true;
  uint32_t keyAt = 0;     // block of a live key (0: none)
  uint32_t endAt = 0;     // block the note ends in (0: never); it does not start again then
  uint32_t block = 0;
  static void produce(void* self, int64_t, uint32_t, eng::EventBuffer& out) noexcept {  // RT-safe
    auto& n = *static_cast<Notes*>(self);
    if (n.start) {
      n.start = false;
      if (n.id != 0) out.push(eng::noteOff(0, n.id));
      out.push(eng::noteOn(0, ++n.id, 220.0f, 1.0f));
    }
    if (n.endAt != 0 && n.block == n.endAt) out.push(eng::noteOff(0, n.id));
    if (n.keyAt != 0 && n.block == n.keyAt) out.push(eng::noteOn(0, 0xE0000001u, 330.0f, 1.0f));
    ++n.block;
  }
  static void restart(void* self, uint32_t slot) noexcept {
    auto& n = *static_cast<Notes*>(self);
    if (slot != 0) return;
    n.start = n.endAt == 0 || n.block <= n.endAt;
    ++n.restarts;
  }
};

struct Rig {
  graph::PatchFile file;
  std::vector<std::unique_ptr<graph::Patch>> patches;
  graph::PatchLibrary lib;
  graph::ProjectGraph g;
  std::unique_ptr<eng::ProjectCompiler> compiler;
  std::unique_ptr<Notes> notes = std::make_unique<Notes>();
  std::unique_ptr<eng::ProjectProgram> program;
  int64_t time = 0;
  uint64_t violations = 0;
  uint64_t parallelBlocks = 0;
  std::vector<float> out;

  const graph::Patch* patch(const std::string& name) const {
    for (const auto& p : patches)
      if (p->name() == name) return p.get();
    REQUIRE_MESSAGE(false, name);
    return nullptr;
  }
  static eng::ProjectCompileOptions options() {
    eng::ProjectCompileOptions o;
    o.sampleRate = kSr;
    o.maxBlockFrames = kBlock;
    o.voice.maxVoices = 8;
    o.paramLinks.push_back({0, "g", 1});
    return o;
  }
  explicit Rig(const std::string& live, eng::AudioWorkers* workers = nullptr) {
    auto pr = graph::parseDetailed(kPatches, "understudy.pqp");
    REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? std::string() : pr.diagnostics.front().message));
    for (graph::Patch& p : pr.file.patches) patches.push_back(std::make_unique<graph::Patch>(std::move(p)));
    const bool voices = live == "Synth";
    g.library = &lib;
    g.tracks.push_back({1, "A", patch(live), voices ? graph::TrackRole::Instrument : graph::TrackRole::Audio, voices ? 0u : graph::kNone});
    g.tracks.push_back({2, "B", patch("Other"), graph::TrackRole::Audio, graph::kNone});
    g.tracks.push_back({3, "M", patch("M"), graph::TrackRole::Master, graph::kNone});
    for (uint32_t k = 0; k < 2; ++k) g.wires.push_back({{k, "out"}, {2, "in"}, graph::WireKind::Audio});
    g.output = {2, "out"};
    compiler = std::make_unique<eng::ProjectCompiler>(options());
    auto b = compiler->build(g);
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
    eng::ProjectConfig pc;
    pc.sampleRate = kSr;
    pc.maxBlockFrames = kBlock;
    pc.numOut = 1;
    pc.numProjectParams = 4;
    pc.parallelMinMicros = 0;
    pc.eventSources.push_back({&Notes::produce, notes.get()});
    pc.restartNotes = {&Notes::restart, notes.get()};
    eng::ProjectLayout layout = b.value().layout;
    for (const std::string& k : layout.busKey) layout.busView.push_back(k == "1:out" ? 5u : eng::kNoSourceSlot);  // VS.1
    auto prog = eng::ProjectProgram::create(pc, std::move(layout));
    REQUIRE(prog.ok());
    program = std::move(prog.value());
    program->setWorkers(workers);
    for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(program->publish(u, std::move(b.value().images[u])).ok());
    program->projectParams()[1] = 0.5f;
    program->transport().playing = true;
    program->transport().beatsPerFrame = 1.0 / kSr;
  }
  uint32_t unitA() const { return compiler->partition().unitOf[0]; }
  uint32_t busA() const {
    for (uint32_t b = 0; b < program->layout().busKey.size(); ++b)
      if (program->layout().busKey[b] == "1:out") return b;
    return eng::kNoBus;
  }
  void understudy(const std::string& name) {
    graph::ProjectGraph h = g;
    h.tracks[0].patch = patch(name);
    h.tracks[0].role = graph::TrackRole::Audio;
    h.tracks[0].eventSlot = graph::kNone;
    eng::ProjectCompiler c(options());
    auto b = c.build(h);
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
    REQUIRE(b.value().layout.busKey == program->layout().busKey);
    const auto st = program->setUnderstudy(unitA(), std::move(b.value().images[c.partition().unitOf[0]]));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? "" : st.error().message));
  }
  SleepPhase phase() const { return program->sleepInfo(unitA()).phase; }
  void run(uint32_t blocks) {
    float l[kBlock];
    float* outs[1] = {l};
    for (uint32_t k = 0; k < blocks; ++k) {
      eng::AudioBlock ab;
      ab.out = outs;
      ab.numOut = 1;
      ab.frames = kBlock;
      ab.frameTime = time;
      const uint64_t before = pq::alloc_trap::violationCount();
      {
        pq::RtScope rt;
        pq::DenormalGuard dg;
        program->process(ab);
      }
      violations += pq::alloc_trap::violationCount() - before;
      parallelBlocks += program->ranParallel() ? 1 : 0;
      const float* a = program->bus(busA(), 0);
      out.insert(out.end(), a, a + kBlock);
      time += kBlock;
    }
  }
  // Runs until the unit is in phase `p`; the blocks it took (0 … max: not reached).
  uint32_t runTo(SleepPhase p, double seconds) {
    const uint32_t max = blocksOf(seconds);
    for (uint32_t k = 0; k < max; ++k) {
      if (phase() == p) return k;
      run(1);
    }
    REQUIRE_MESSAGE(phase() == p, "phase " << static_cast<int>(phase()));
    return max;
  }
};

float rmsDb(const float* x, size_t n) {
  double s = 0.0;
  for (size_t i = 0; i < n; ++i) s += static_cast<double>(x[i]) * x[i];
  return static_cast<float>(10.0 * std::log10(std::max(s / static_cast<double>(n), 1e-30)));
}
float maxStep(const std::vector<float>& x, size_t from) {  // the largest second difference (a click)
  float m = 0.0f;
  for (size_t i = std::max<size_t>(from, 2); i < x.size(); ++i) m = std::max(m, std::fabs(x[i] - 2.0f * x[i - 1] + x[i - 2]));
  return m;
}

}  // namespace

// VS.1: a view's tap on the track's bus reads what is heard, whoever fills the bus.
TEST_CASE("AF.2 understudy: a source tap on its bus hears the same samples live, asleep and through both changes") {
  Rig r("Tone");
  auto taps = std::make_shared<eng::SourceTaps>();
  taps->clock = std::make_shared<eng::SourceClock>();
  auto tap = std::make_shared<eng::SourceTap>(1u << 17, kBlock);
  taps->taps.push_back({5u, tap});
  r.program->setSourceTaps(taps);
  r.understudy("Tone");
  r.run(20);
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
  r.runTo(SleepPhase::Asleep, 2.0);
  r.run(50);
  CHECK(r.program->clearSleeper(r.unitA()));
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Live));
  r.runTo(SleepPhase::Live, 1.0);
  r.run(20);
  REQUIRE(r.out.size() < (1u << 17));
  CHECK(rmsDb(r.out.data(), r.out.size()) > -40.0f);
  REQUIRE(tap->origin.load() != eng::SourceTap::kNever);
  std::vector<float> heard(r.out.size());
  const auto n = static_cast<uint32_t>(heard.size());
  REQUIRE(tap->ring.read(0, 0, n, heard.data()) == n);
  float diff = 0.0f;
  for (uint32_t i = 0; i < n; ++i) diff = std::max(diff, std::fabs(heard[i] - r.out[i]));
  CHECK(diff == 0.0f);
  CHECK(r.violations == 0);
  r.program->setSourceTaps(nullptr);
}

TEST_CASE("AF.2 understudy: asleep and back, the bus never differs; the live image does not run; nothing allocated") {
  Rig ref("Tone"), r("Tone");
  ref.run(blocksOf(4.0));
  r.run(20);
  r.understudy("Tone");
  r.run(20);
  CHECK(r.phase() == SleepPhase::Live);  // nothing starts by itself
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
  const uint32_t took = r.runTo(SleepPhase::Asleep, 2.0);
  CHECK(took >= blocksOf(0.5));  // half a second of agreement first
  const auto i = r.program->sleepInfo(r.unitA());
  CHECK(i.understudy);
  CHECK_FALSE(i.cleared);
  r.run(50);
  // It cannot wake before its live side is cleared: the understudy plays on.
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Live));
  r.run(5);
  CHECK(r.phase() == SleepPhase::Asleep);
  CHECK(r.program->clearSleeper(r.unitA()));
  r.run(1);
  CHECK(r.phase() == SleepPhase::Hidden);
  r.runTo(SleepPhase::Live, 1.0);
  r.run(20);
  CHECK(r.violations == 0);
  CHECK(rmsDb(r.out.data(), r.out.size()) > -12.0f);
  REQUIRE(r.out.size() <= ref.out.size());
  float worst = 0.0f;
  size_t at = 0;
  for (size_t k = 0; k < r.out.size(); ++k)
    if (const float d = std::fabs(r.out[k] - ref.out[k]); d > worst) {
      worst = d;
      at = k;
    }
  CAPTURE(at);
  CHECK(worst == 0.0f);
  // Given back: the image goes once the audio thread has passed.
  CHECK(r.program->dropUnderstudy(r.unitA()).ok());
  const uint64_t freed = r.program->imagesFreed();
  r.run(2);
  (void)r.program->collect();
  CHECK(r.program->imagesFreed() > freed);
  CHECK_FALSE(r.program->sleepInfo(r.unitA()).understudy);
}

TEST_CASE("AF.2 understudy: a param moved while one side stood still reaches it when it runs again") {
  // `Tone` sleeps with g = 0.5 rendered in; the knob turns to 0.25 meanwhile (and stands still again): the live side
  // must have it in its first block, not hear "unchanged" about a value it never saw.
  auto level = [](const Rig& r) { return rmsDb(r.out.data() + r.out.size() - 2400, 2400); };
  Rig r("Tone");
  r.run(20);
  r.understudy("Tone");
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::SleepUnheard));
  r.runTo(SleepPhase::Asleep, 1.0);
  for (const bool cleared : {true, false}) {  // turned before / after the live side was cleared
    CAPTURE(cleared);
    if (cleared) CHECK(r.program->clearSleeper(r.unitA()));
    r.program->projectParams()[1] = cleared ? 0.25f : 0.125f;
    r.run(30);
    if (!cleared) CHECK(r.program->clearSleeper(r.unitA()));
    REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Urgent));
    r.runTo(SleepPhase::Hidden, 0.1);
    r.runTo(SleepPhase::Live, 1.0);
    r.run(blocksOf(0.2));
    CHECK(level(r) == doctest::Approx(cleared ? -15.05f : -21.07f).epsilon(0.01));
    // ... and the understudy, which stood still while the unit was live, plays the new value when it takes over.
    r.program->projectParams()[1] = 0.25f;
    r.run(30);
    REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
    r.runTo(SleepPhase::Asleep, 2.0);
    r.run(blocksOf(0.1));
    CHECK(level(r) == doctest::Approx(-15.05f).epsilon(0.01));
  }
  CHECK(r.violations == 0);
}

TEST_CASE("AF.2 understudy: 1 % off is not the same (-40 dB): the unit stays live") {
  Rig r("Tone");
  r.run(5);
  r.understudy("Louder");
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
  r.run(blocksOf(3.0));
  const auto i = r.program->sleepInfo(r.unitA());
  CHECK(i.phase == SleepPhase::Listening);
  CHECK(i.windows >= 50);
  CHECK(i.agreed == 0);
  CHECK(i.differenceDb == doctest::Approx(-40.1f).epsilon(0.02));
  CHECK_FALSE(r.program->dropUnderstudy(r.unitA()).ok());  // it runs
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Live));
  r.run(1);
  CHECK(r.phase() == SleepPhase::Live);
  CHECK(r.program->dropUnderstudy(r.unitA()).ok());
}

TEST_CASE("AF.2 understudy: the urgent fade keeps the level of what is not alike (measured), without a click") {
  // The two sides are the same tone a quarter period apart: r = 0. An equal-gain fade would lose 3 dB in the middle.
  Rig r("Tone");
  r.run(5);
  r.understudy("Quarter");
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::SleepUnheard));
  r.runTo(SleepPhase::Asleep, 1.0);
  CHECK(r.program->clearSleeper(r.unitA()));
  r.run(20);
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Urgent));
  const size_t from = r.out.size();
  const uint32_t took = r.runTo(SleepPhase::Waking, 1.0);
  CHECK(took <= blocksOf(0.11));  // 50 ms hidden (a window is 50 ms)
  const uint32_t fade = r.runTo(SleepPhase::Live, 1.0);
  CHECK(fade * kBlock / kSr == doctest::Approx(0.3).epsilon(0.05));
  r.run(20);
  const size_t win = static_cast<size_t>(kSr / 220.0 * 2.0);
  float lo = 100.0f, hi = -100.0f;
  for (size_t k = from; k + win <= r.out.size(); k += win / 2) {
    const float db = rmsDb(&r.out[k], win);
    lo = std::min(lo, db);
    hi = std::max(hi, db);
  }
  MESSAGE("level through the wake: " << lo << " .. " << hi << " dBFS");
  CHECK(hi - lo < 0.3f);
  CHECK(r.program->dropUnderstudy(r.unitA()).ok());  // (an urgent wake ends as a calm one)
  CHECK(maxStep(r.out, from) < 1.3f * 0.5f * std::pow(2.0f * 3.14159265f * 220.0f / 48000.0f, 2.0f));
}

TEST_CASE("AF.2 understudy: a calm wake waits for the live side's tail; an urgent one does not") {
  // The understudy has the settled echo (its history), the live side starts from an empty delay line: they agree to
  // -60 dB only after about ten passes of 50 ms.
  for (const bool urgent : {false, true}) {
    CAPTURE(urgent);
    Rig r("Tail");
    r.run(5);
    r.understudy("Tail");
    REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
    r.runTo(SleepPhase::Asleep, 4.0);
    CHECK(r.program->clearSleeper(r.unitA()));
    r.run(10);
    REQUIRE(r.program->askSleep(r.unitA(), urgent ? SleepWant::Urgent : SleepWant::Live));
    r.runTo(SleepPhase::Hidden, 0.1);
    const uint32_t hidden = r.runTo(SleepPhase::Waking, 3.0);
    if (urgent) CHECK(hidden <= blocksOf(0.11));
    else CHECK(hidden >= blocksOf(0.4));
    r.runTo(SleepPhase::Live, 1.0);
    if (!urgent) {
      Rig ref("Tail");
      ref.run(static_cast<uint32_t>(r.out.size() / kBlock));
      double e = 0.0;
      for (size_t k = 0; k < r.out.size(); ++k) e = std::max(e, std::fabs(static_cast<double>(r.out[k] - ref.out[k])));
      CHECK(e < 1.5e-3);  // (-56 dB of the peak at worst, inside the 20 ms)
    }
  }
}

TEST_CASE("AF.2 understudy: a waking voice unit has its held notes again; a key played meanwhile sounds within 5 ms") {
  for (const bool key : {false, true}) {
    CAPTURE(key);
    Rig r("Synth");
    r.run(5);
    r.understudy("Held");
    REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
    r.runTo(SleepPhase::Asleep, 2.0);
    CHECK(r.program->clearSleeper(r.unitA()));
    r.run(100);
    CHECK(r.program->voices(r.unitA())->liveVoices() == 0);
    CHECK(r.notes->restarts == 0);
    if (key) r.notes->keyAt = r.notes->block + 3;
    REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Live));
    r.run(1);
    CHECK(r.notes->restarts == 1);
    CHECK(r.program->voices(r.unitA())->liveVoices() == 1);
    if (key) {
      r.run(3 + 5);  // (the key's block; 5 ms are 3.75 blocks)
      CHECK(r.phase() == SleepPhase::Live);
      CHECK(r.program->voices(r.unitA())->liveVoices() == 2);
      r.run(8);
      // Two voices in phase: twice the level, at once.
      CHECK(rmsDb(r.out.data() + r.out.size() - 440, 440) == doctest::Approx(rmsDb(r.out.data() + 40 * kBlock, 440) + 6.02f).epsilon(0.02));
    } else {
      r.runTo(SleepPhase::Live, 1.0);
      CHECK(maxStep(r.out, 10 * kBlock) < 1.3f * 0.5f * std::pow(2.0f * 3.14159265f * 220.0f / 48000.0f, 2.0f));
    }
    CHECK(r.violations == 0);
  }
}

TEST_CASE("AF.2 understudy: images, topologies and a dropped bus while the unit sleeps") {
  Rig r("Tone");
  r.run(5);
  r.understudy("Tone");
  REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
  r.runTo(SleepPhase::Asleep, 2.0);
  const uint64_t fades = r.program->unitStats(r.unitA()).crossfades;
  // A new image of the sleeping unit goes in without a fade and is not run.
  r.g.tracks[0].patch = r.patch("Louder");
  const uint32_t dirty[1] = {0};
  auto up = r.compiler->update(r.g, dirty);
  REQUIRE(up.ok());
  REQUIRE(up.value().size() == 1);
  REQUIRE(r.program->publish(up.value()[0].unit, std::move(up.value()[0].image)).ok());
  r.run(4);
  CHECK(r.program->unitStats(r.unitA()).swaps == 2);
  CHECK(r.program->unitStats(r.unitA()).crossfades == fades);
  CHECK(r.phase() == SleepPhase::Asleep);
  CHECK(rmsDb(r.out.data() + r.out.size() - 220, 220) == doctest::Approx(-9.03f).epsilon(0.02));
  // Another track goes: the sleeper's bus and understudy stay.
  r.g.tracks.erase(r.g.tracks.begin() + 1);
  r.g.wires.clear();
  r.g.wires.push_back({{0, "out"}, {1, "in"}, graph::WireKind::Audio});
  r.g.output = {1, "out"};
  auto tb = r.compiler->rebuild(r.g, {});
  REQUIRE(tb.ok());
  REQUIRE(r.program->publishTopology(tb.value().layout, std::move(tb.value().units)).ok());
  r.run(40);
  CHECK(r.program->stats().topologySwitches == 1);
  CHECK(r.phase() == SleepPhase::Asleep);
  CHECK(rmsDb(r.out.data() + r.out.size() - 220, 220) == doctest::Approx(-9.03f).epsilon(0.02));
  // Its own track goes (it becomes a zombie with its understudy): nothing breaks, everything is freed.
  graph::ProjectGraph h = r.g;
  h.tracks[0] = {9, "N", r.patch("Other"), graph::TrackRole::Audio, graph::kNone};
  auto tc = r.compiler->rebuild(h, {});
  REQUIRE(tc.ok());
  REQUIRE(r.program->publishTopology(tc.value().layout, std::move(tc.value().units)).ok());
  float l[kBlock];
  float* outs[1] = {l};
  for (int k = 0; k < 60; ++k) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 1;
    ab.frames = kBlock;
    ab.frameTime = r.time;
    pq::DenormalGuard dg;
    r.program->process(ab);
    r.time += kBlock;
    (void)r.program->collect();
  }
  CHECK(r.violations == 0);
  CHECK(r.program->imagesAlive() == 2);
}

// The note-offs of the time a unit sleeps are dropped with its events. Put live without having been cleared, the unit held the note
// for good.
TEST_CASE("AF.2 understudy: a topology that takes its bus puts a sleeper live without the voices it fell asleep with") {
  for (const bool cleared : {false, true})
    for (const bool ends : {false, true}) {
      CAPTURE(cleared);
      CAPTURE(ends);
      Rig r("Synth");
      r.run(5);
      r.understudy("Held");
      REQUIRE(r.program->askSleep(r.unitA(), SleepWant::Sleep));
      r.runTo(SleepPhase::Asleep, 2.0);
      if (cleared) CHECK(r.program->clearSleeper(r.unitA()));
      if (ends) r.notes->endAt = r.notes->block + 2;  // (the note ends while the unit sleeps)
      r.run(10);
      CHECK(r.phase() == SleepPhase::Asleep);
      CHECK(r.program->voices(r.unitA())->liveVoices() == (cleared ? 0u : 1u));
      graph::ProjectGraph h = r.g;
      h.tracks[0].patch = r.patch("Renamed");
      h.wires[0].from.port = "other";
      const uint32_t dirty[1] = {0};
      auto t = r.compiler->rebuild(h, dirty);
      REQUIRE_MESSAGE(t.ok(), (t.ok() ? "" : t.error().message));
      REQUIRE(r.program->publishTopology(t.value().layout, std::move(t.value().units)).ok());
      float l[kBlock];
      float* outs[1] = {l};
      for (int k = 0; k < 40; ++k) {
        eng::AudioBlock ab;
        ab.out = outs;
        ab.numOut = 1;
        ab.frames = kBlock;
        ab.frameTime = r.time;
        const uint64_t before = pq::alloc_trap::violationCount();
        {
          pq::RtScope rt;
          pq::DenormalGuard dg;
          r.program->process(ab);
        }
        r.violations += pq::alloc_trap::violationCount() - before;
        r.time += kBlock;
      }
      CHECK(r.program->stats().topologySwitches == 1);
      CHECK(r.program->sleepInfo(r.unitA()).evicted);
      CHECK(r.phase() == SleepPhase::Live);
      CHECK_FALSE(r.program->clearSleeper(r.unitA()));  // (it runs: nothing to clear)
      CHECK(r.notes->restarts == 1);
      CHECK(r.program->voices(r.unitA())->liveVoices() == (ends ? 0u : 1u));
      CHECK(r.violations == 0);
    }
}

TEST_CASE("AF.2 oracle: a sleeping, a waking and a swapped unit on the pool, bit for bit") {
  auto scenario = [](eng::AudioWorkers* w) {
    auto r = std::make_unique<Rig>("Tail", w);
    r->run(5);
    r->understudy("Tail");
    REQUIRE(r->program->askSleep(r->unitA(), SleepWant::Sleep));
    r->run(blocksOf(2.0));
    REQUIRE(r->phase() == SleepPhase::Asleep);
    REQUIRE(r->program->clearSleeper(r->unitA()));
    r->g.tracks[1].patch = r->patch("Held");  // its neighbour swaps (a crossfade) meanwhile
    const uint32_t dirty[1] = {1};
    auto up = r->compiler->update(r->g, dirty);
    REQUIRE(up.ok());
    for (auto& u : up.value()) REQUIRE(r->program->publish(u.unit, std::move(u.image)).ok());
    r->run(10);
    REQUIRE(r->program->askSleep(r->unitA(), SleepWant::Urgent));
    r->run(blocksOf(0.6));
    CHECK(r->phase() == SleepPhase::Live);
    CHECK(r->violations == 0);
    return r;
  };
  const auto ref = scenario(nullptr);
  for (const uint32_t threads : {2u, eng::AudioWorkers::logicalCores()}) {
    CAPTURE(threads);
    eng::AudioWorkers::Config c;
    c.threads = threads;
    c.realtime = false;
    c.chaosSeed = 5;
    c.chaosMaxDelayMicros = 30;
    auto w = eng::AudioWorkers::create(c);
    REQUIRE(w.ok());
    const auto r = scenario(w.value().get());
    CHECK(r->parallelBlocks > 0);
    REQUIRE(r->out.size() == ref->out.size());
    CHECK(std::memcmp(r->out.data(), ref->out.data(), sizeof(float) * ref->out.size()) == 0);
    r->program->setWorkers(nullptr);
  }
}
