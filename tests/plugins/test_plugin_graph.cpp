// VP.4: the `plugin` op in both backends (interpreter, JIT): one slot call per block with the op's buffers in place,
// changed params as points at offset 0, the crossfade's second image served from the first call's output, the
// reported latency on the path (PDC), RtScope on the slot path; and a real pq_test_fx / pq_test_synth behind a
// HostedPlugin.

#include <doctest/doctest.h>

#include <atomic>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "plugin_test_util.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/note_events.h"
#include "pq/engine/plugin_slot.h"
#include "pq/graph/infer.h"
#include "pq/graph/latency.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"
#include "pq/graph/schedule.h"
#include "pq/jit/compiler.h"
#include "pq/plugins/hosted_plugin.h"

namespace {

namespace eng = pq::engine;
namespace g = pq::graph;
using pq::plugins::PluginFormat;

constexpr uint32_t kBlock = 256;

struct Compiled {
  g::TypedPatch typed;
  g::Schedule sched;
};
Compiled compileText(const std::string& text) {
  g::ParseResult pr = g::parseDetailed(text, "test.pqp");
  REQUIRE(pr.ok());
  g::PatchLibrary lib;
  lib.add(pr.file);
  g::InferOptions io;
  io.library = &lib;
  auto inf = g::infer(pr.file.patches[0], io);
  REQUIRE(inf.ok());
  g::OptimiseOptions oo;
  oo.sampleRate = 48000;
  auto opt = g::optimise(std::move(inf.value()), oo);
  REQUIRE(opt.ok());
  g::ScheduleOptions so;
  so.sampleRate = 48000;
  auto s = g::schedule(opt.value(), so);
  if (!s.ok()) MESSAGE(s.error().message);
  REQUIRE(s.ok());
  Compiled c;
  c.typed = std::move(opt.value());
  c.sched = std::move(s.value());
  return c;
}

// A plugin stand-in: out = in · (1 + gain) where gain is the last param 7 point; counts calls, logs points.
struct Fake {
  uint32_t calls = 0;
  float gain = 0.0f;
  std::vector<eng::PluginParamPoint> points;  // reserved: no allocation on the audio path
  uint32_t numPoints = 0;
  static bool fn(void* user, const eng::PluginCall& c) noexcept {
    auto& f = *static_cast<Fake*>(user);
    ++f.calls;
    for (uint32_t k = 0; k < c.numParams; ++k) {
      if (f.numPoints < f.points.size()) f.points[f.numPoints++] = c.params[k];
      if (c.params[k].id == 7) f.gain = c.params[k].value;
    }
    for (uint32_t ch = 0; ch < c.numOut; ++ch)
      for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = c.in[ch][i] * (1.0f + f.gain) + c.sc[ch][i];
    return true;
  }
};

const char* kPatch = R"(
patch P {
  in x : audio stereo
  param g = 0.25 [0..1]
  out y : audio stereo
  y = plugin(0, 0, x, 0, 0, 7, g)
}
)";

enum class Backend { Interp, Jit };

std::unique_ptr<eng::ProgramImage> build(const g::Schedule& s, const eng::Resources& res, Backend b,
                                         eng::SleepMode sleep = eng::SleepMode::On) {
  if (b == Backend::Interp) {
    eng::InterpretOptions o;
    o.sleep = sleep;
    o.maxBlockFrames = kBlock;
    o.resources = &res;
    auto r = eng::buildInterpreted(s, o);
    REQUIRE(r.ok());
    return std::move(r.value());
  }
  static std::unique_ptr<pq::jit::Compiler> jit = [] {
    auto c = pq::jit::Compiler::create();
    REQUIRE(c.ok());
    return std::move(c.value());
  }();
  pq::jit::CompileOptions o;
  o.sleep = sleep;
  o.maxBlockFrames = kBlock;
  o.resources = &res;
  auto r = jit->compile(s, o);
  REQUIRE(r.ok());
  return std::move(r.value());
}

struct Io {
  std::vector<float> inL = std::vector<float>(kBlock), inR = std::vector<float>(kBlock);
  std::vector<float> outL = std::vector<float>(kBlock), outR = std::vector<float>(kBlock);
  const float* in[2];
  float* out[2];
  float params[1] = {0.25f};
  Io() {
    in[0] = inL.data();
    in[1] = inR.data();
    out[0] = outL.data();
    out[1] = outR.data();
    for (uint32_t i = 0; i < kBlock; ++i) {
      inL[i] = std::sin(0.01f * float(i));
      inR[i] = 0.5f;
    }
  }
  eng::ProcessContext ctx(int64_t block) {
    eng::ProcessContext c;
    c.frames = kBlock;
    c.sampleRate = 48000;
    c.sampleTime = block * kBlock;
    c.in = in;
    c.numIn = 2;
    c.out = out;
    c.numOut = 2;
    c.params = params;
    c.numParams = 1;
    return c;
  }
};

}  // namespace

TEST_CASE("plugin op: one call per block, params as points at offset 0, in place, both backends") {
  const auto compiled = compileText(kPatch);
  const g::Schedule& s = compiled.sched;
  uint32_t pluginOps = 0;
  for (const g::Op& op : s.ops) pluginOps += op.kind == g::OpKind::Plugin;
  CHECK(pluginOps == 1);
  for (Backend b : {Backend::Interp, Backend::Jit}) {
    CAPTURE(int(b));
    Fake fake;
    fake.points.resize(64);
    eng::PluginSlot slot(kBlock, &Fake::fn, &fake, true);
    std::atomic<eng::PluginSlot*> slots[] = {&slot};
    eng::Resources res;
    res.plugins = slots;
    auto img = build(s, res, b);
    Io io;
    pq::alloc_trap::ExpectViolations expect;
    {
      pq::RtScope rt;
      for (int64_t k = 0; k < 10; ++k) {
        if (k == 5) io.params[0] = 0.5f;
        eng::ProcessContext c = io.ctx(k);
        img->process(c);
      }
    }
    CHECK(expect.count() == 0);
    CHECK(fake.calls == 10);
    REQUIRE(fake.numPoints == 2);  // the first block's value, then the change in block 5
    CHECK(fake.points[0].id == 7);
    CHECK(fake.points[0].value == doctest::Approx(0.25));
    CHECK(fake.points[1].value == doctest::Approx(0.5));
    for (uint32_t i = 0; i < kBlock; ++i) {
      CHECK(io.outL[i] == doctest::Approx(io.inL[i] * 1.5f));
      CHECK(io.outR[i] == doctest::Approx(0.75f));
      if (io.outL[i] != doctest::Approx(io.inL[i] * 1.5f)) break;
    }
  }
}

// PX.8: a cable-driven param (a per-frame signal) is sampled every kPluginParamStride frames of a 256-frame call, as
// 64-frame calls would see it; a knob (block constant) only at offset 0.
TEST_CASE("plugin op: a per-frame param gets a point every 64 frames of a block, ascending; a knob one at offset 0") {
  const auto compiled = compileText(R"(
patch P {
  in x : audio stereo
  param g = 0.25 [0..1]
  out y : audio stereo
  ph = phasor(40)
  y = plugin(0, 0, x, 0, 0, 7, ph, 0, 9, g)
}
)");
  for (Backend b : {Backend::Interp, Backend::Jit}) {
    CAPTURE(int(b));
    Fake fake;
    fake.points.resize(64);
    eng::PluginSlot slot(kBlock, &Fake::fn, &fake, true);
    std::atomic<eng::PluginSlot*> slots[] = {&slot};
    eng::Resources res;
    res.plugins = slots;
    auto img = build(compiled.sched, res, b);
    Io io;
    pq::alloc_trap::ExpectViolations expect;
    {
      pq::RtScope rt;
      eng::ProcessContext c = io.ctx(0);
      img->process(c);
    }
    CHECK(expect.count() == 0);
    REQUIRE(fake.numPoints == 5);  // param 7 at 0 / 64 / 128 / 192, param 9 at 0
    uint32_t prev = 0, at7 = 0;
    float last = -1.0f;
    for (uint32_t i = 0; i < fake.numPoints; ++i) {
      const eng::PluginParamPoint& p = fake.points[i];
      CHECK(p.offset >= prev);
      prev = p.offset;
      if (p.id == 9) {
        CHECK(p.offset == 0);
        CHECK(p.value == doctest::Approx(0.25));
        continue;
      }
      CHECK(p.id == 7);
      CHECK(p.offset == at7 * eng::kPluginParamStride);
      CHECK(p.value > last);  // the phasor rises (40 Hz: 0.053 per 64 frames)
      last = p.value;
      ++at7;
    }
    CHECK(at7 == kBlock / eng::kPluginParamStride);
  }
}

TEST_CASE("plugin op: a crossfade's second image reuses the first call's output; a missing slot passes through") {
  const auto compiled = compileText(kPatch);
  for (Backend b : {Backend::Interp, Backend::Jit}) {
    CAPTURE(int(b));
    Fake fake;
    fake.points.resize(64);
    eng::PluginSlot slot(kBlock, &Fake::fn, &fake, true);
    std::atomic<eng::PluginSlot*> slots[] = {&slot};
    eng::Resources res;
    res.plugins = slots;
    auto a = build(compiled.sched, res, b);
    auto bimg = build(compiled.sched, res, b);
    Io io, io2;
    for (int64_t k = 0; k < 8; ++k) {
      eng::ProcessContext c = io.ctx(k), c2 = io2.ctx(k);
      c.pluginCache = true;
      c2.pluginTwin = true;
      a->process(c);
      bimg->process(c2);
    }
    CHECK(fake.calls == 8);  // processed once per block
    CHECK(slot.reused() == 8);
    CHECK(io.outL == io2.outL);
    CHECK(io.outR == io2.outR);

    eng::Resources none;  // no slot behind index 0: a pass-through
    auto c = build(compiled.sched, none, b);
    Io io3;
    eng::ProcessContext ctx = io3.ctx(0);
    c->process(ctx);
    CHECK(io3.outL == io3.inL);
    CHECK(io3.outR == io3.inR);
  }
}

TEST_CASE("plugin op: the reported latency is the path's (PDC); global even when a voice signal reaches it") {
  {
    const auto c = compileText(R"(
patch L {
  in x : audio stereo
  out y : audio stereo
  y = plugin(0, 64, x)
}
)");
    const std::vector<double> lat = g::pathLatency(c.typed);
    double maxLat = 0;
    for (double v : lat) maxLat = std::max(maxLat, v);
    CHECK(maxLat == 64.0);
  }
  {  // a voice signal into it is summed into the global input (the declared poly): the plugin still runs once
    const auto c = compileText(R"(
patch V {
  out y : audio stereo
  y = plugin(0, 0, sine(phasor(voice.hz)))
}
)");
    uint32_t ops = 0;
    for (const g::Stage& st : c.sched.stages)
      for (uint32_t i = st.firstOp; i < st.firstOp + st.numOps; ++i)
        if (c.sched.ops[i].kind == g::OpKind::Plugin) {
          ++ops;
          CHECK(st.poly == g::Poly::Global);
          CHECK(c.sched.ops[i].lanes == 1);
        }
    CHECK(ops == 1);
  }
}

// AQ.25: a plugin's own region never sleeps (the slot has its own idle rule), but it was also the region of the effects
// before it, and those after it had no source to wait for: a reverb behind a synth plugin ran in silence for ever.
TEST_CASE("plugin op (AQ.25): the effects before and after a plugin sleep while it is silent and wake in the block it sounds in") {
  // In: a tone in blocks 8 to 11 and 300 to 303. The plugin passes its input on (Fake) or is an instrument that sounds in
  // those blocks whatever its input.
  struct Synth {
    int64_t block = 0;
    static bool on(int64_t b) noexcept { return (b >= 8 && b < 12) || (b >= 300 && b < 304); }
    static bool fn(void* user, const eng::PluginCall& c) noexcept {
      auto& f = *static_cast<Synth*>(user);
      const bool s = on(f.block++);
      for (uint32_t ch = 0; ch < c.numOut; ++ch)
        for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = s ? std::sin(0.05f * float(i)) : 0.0f;
      return true;
    }
  };
  const auto effect = compileText(R"(
patch Effect {
  in  x : audio stereo
  out y : audio stereo
  a = delay(x[0] + a * 0.4, 5ms, 20ms)
  p = plugin(0, 0, a)
  b = delay(p[0] + b * 0.4, 7ms, 20ms)
  y = b
}
)");
  const auto instrument = compileText(R"(
patch Instrument {
  in  x : audio stereo
  out y : audio stereo
  p = plugin(0, 0, 0)
  b = delay(p[0] + b * 0.4, 7ms, 20ms)
  y = b + x * 0
}
)");
  for (const auto* c : {&effect, &instrument}) {
    const g::Schedule& s = c->sched;
    CHECK(s.sleep.segments.size() == (c == &effect ? 2u : 1u));  // before and after it; after it
    for (const g::Region& r : s.regions)
      for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i)
        if (s.ops[i].kind == g::OpKind::Plugin) CHECK(r.numOps == 1);
    for (Backend b : {Backend::Interp, Backend::Jit}) {
      CAPTURE(c == &effect);
      CAPTURE(int(b));
      std::vector<float> sound[2];
      for (const bool sleeps : {false, true}) {
        Fake fake;
        Synth synth;
        eng::PluginSlot slot(kBlock, c == &effect ? &Fake::fn : &Synth::fn, c == &effect ? static_cast<void*>(&fake) : &synth, true);
        std::atomic<eng::PluginSlot*> slots[] = {&slot};
        eng::Resources res;
        res.plugins = slots;
        auto img = build(s, res, b, sleeps ? eng::SleepMode::On : eng::SleepMode::Off);
        Io io;
        std::fill(io.inR.begin(), io.inR.end(), 0.0f);
        const std::vector<float> tone = io.inL, zeros(kBlock);
        pq::alloc_trap::ExpectViolations expect;
        for (int64_t k = 0; k < 600; ++k) {
          io.in[0] = Synth::on(k) ? tone.data() : zeros.data();
          eng::ProcessContext ctx = io.ctx(k);
          {
            pq::RtScope rt;
            img->process(ctx);
          }
          sound[sleeps].insert(sound[sleeps].end(), io.outL.begin(), io.outL.end());
          if (sleeps && k == 14) CHECK_FALSE(ctx.tailsDone);  // what the plugin feeds still rings (the engine's idle gate asks)
          if (sleeps && (k == 299 || k == 599)) CHECK(ctx.tailsDone);
        }
        CHECK(expect.count() == 0);
        REQUIRE(img->sleepStats() != nullptr);
        if (sleeps) {
          const uint32_t n = c == &effect ? 2 : 1;
          CHECK(img->sleepStats()->sleeps >= 2 * n);  // after each sound
          CHECK(img->sleepStats()->asleepBlocks > 300 * n);
        }
      }
      // Asleep, only what is under -180 dB is missing; the first frames of the second sound are there.
      float worst = 0.0f, onset = 0.0f;
      for (size_t i = 0; i < sound[0].size(); ++i) worst = std::max(worst, std::fabs(sound[0][i] - sound[1][i]));
      for (size_t i = 300 * kBlock; i < 303 * kBlock; ++i) onset = std::max(onset, std::fabs(sound[1][i]));
      CHECK(worst <= 1e-8f);
      CHECK(onset > 0.1f);
    }
  }
}

TEST_CASE("plugin op: pq_test_fx (VST3, CLAP) through a HostedPlugin, under RtScope") {
  const auto compiled = compileText(kPatch);
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(int(f));
    pq::plugins::PluginDescriptor d = pqt::describeOne(pqt::fxPath(f));
    REQUIRE(!d.uid.empty());
    auto h = pq::plugins::HostedPlugin::create(d, 48000, kBlock);
    REQUIRE(h.ok());
    std::atomic<eng::PluginSlot*> slots[] = {&h.value()->slot()};
    eng::Resources res;
    res.plugins = slots;
    auto img = build(compiled.sched, res, Backend::Jit);
    Io io;
    // param 7 does not exist in pq_test_fx (ignored); gain stays 0.5 = unity: out = in.
    pq::alloc_trap::ExpectViolations expect;
    {
      pq::RtScope rt;
      for (int64_t k = 0; k < 20; ++k) {
        eng::ProcessContext c = io.ctx(k);
        img->process(c);
      }
    }
    CHECK(expect.count() == 0);
    CHECK(h.value()->slot().calls() == 20);
    for (uint32_t i = 0; i < kBlock; ++i)
      if (io.outL[i] != doctest::Approx(io.inL[i]).epsilon(1e-6)) {
        CHECK(io.outL[i] == doctest::Approx(io.inL[i]));
        break;
      }
  }
}

TEST_CASE("plugin op: notes reach an instrument plugin as on / off at the nearest 12-TET key") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(int(f));
    const std::string path = pqt::synthPath(f);
    pq::plugins::PluginDescriptor d = pqt::describeOne(path);
    REQUIRE(!d.uid.empty());
    auto h = pq::plugins::HostedPlugin::create(d, 48000, kBlock);
    REQUIRE(h.ok());
    pqt::drainLog(path);
    const auto compiled = compileText(R"(
patch S {
  out y : audio stereo
  y = plugin(0, 0)
}
)");
    std::atomic<eng::PluginSlot*> slots[] = {&h.value()->slot()};
    eng::Resources res;
    res.plugins = slots;
    auto img = build(compiled.sched, res, Backend::Interp);
    Io io;
    eng::NoteEvent evs[2] = {eng::noteOn(10, 5, 440.0f * std::pow(2.0f, 0.3f / 12.0f), 0.8f), eng::noteOff(20, 5)};
    double energy = 0;
    for (int64_t k = 0; k < 6; ++k) {
      eng::ProcessContext c = io.ctx(k);
      eng::EventList list;
      if (k == 0) list = {evs, 1};
      if (k == 4) list = {evs + 1, 1};
      c.events = &list;
      img->process(c);
      if (k < 4)
        for (float v : io.outL) energy += double(v) * v;
    }
    CHECK(energy > 1.0);
    const auto log = pqt::drainLog(path);
    int on = -1, off = -1;
    uint32_t onOffset = 0;
    for (const PqTestLogEntry& e : log) {
      if (e.kind == kPqLogNoteOn) {
        on = e.key;
        onOffset = e.offset;
      }
      if (e.kind == kPqLogNoteOff) off = e.key;
    }
    CHECK(on == 69);
    CHECK(onOffset == 10);
    CHECK(off == 69);
  }
}

namespace {

// A bare slot call of one block (no image): silent stereo in, the given points, the block's context at `block`.
struct SlotCall {
  std::vector<float> zeros = std::vector<float>(kBlock, 0.0f);
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  eng::ProcessContext ctx;
  eng::PluginCall call(int64_t block, const eng::PluginParamPoint* pts = nullptr, uint32_t n = 0, bool silent = true) {
    ctx = eng::ProcessContext{};
    ctx.frames = kBlock;
    ctx.sampleRate = 48000;
    ctx.sampleTime = block * kBlock;
    eng::PluginCall c;
    c.frames = kBlock;
    c.in[0] = c.in[1] = zeros.data();
    c.sc[0] = c.sc[1] = zeros.data();
    c.out[0] = l.data();
    c.out[1] = r.data();
    c.numOut = 2;
    c.params = pts;
    c.numParams = n;
    c.ctx = &ctx;
    c.inSilent = silent;
    return c;
  }
};

}  // namespace

// VP.13a (review L7): the slot processes a block at most once: a second call for the same block that is not a
// crossfade twin (the old unit's fading image of a device moved to another track) passes through, under RtScope.
TEST_CASE("VP.13a plugin slot: a second caller of a processed block passes through (a moved device's fade)") {
  Fake fake;
  fake.points.resize(8);
  eng::PluginSlot slot(kBlock, &Fake::fn, &fake, true);
  SlotCall a, b;
  pq::alloc_trap::ExpectViolations expect;
  {
    pq::RtScope rt;
    for (int64_t k = 0; k < 4; ++k) {
      slot.process(a.call(k));  // the new unit's image
      slot.process(b.call(k));  // the old unit's fading image, the same block
    }
  }
  CHECK(expect.count() == 0);
  CHECK(fake.calls == 4);
  CHECK(slot.calls() == 4);
  CHECK(slot.repeated() == 4);
  CHECK(slot.contended() == 0);
}

// VP.13a (review M5): a wake request (the pump's answer to a CLAP request_process / params.request_flush) calls an
// idle plugin in the next block; the idle rule takes it again after.
TEST_CASE("VP.13a HostedPlugin: wake() calls an idle plugin in the next block") {
  pq::plugins::PluginDescriptor d = pqt::describeOne(pqt::fxPath(PluginFormat::Clap));
  REQUIRE(!d.uid.empty());
  auto h = pq::plugins::HostedPlugin::create(d, 48000, kBlock);
  REQUIRE(h.ok());
  pq::plugins::HostedPlugin& hp = **h;
  SlotCall s;
  int64_t k = 0;
  const int64_t silent = static_cast<int64_t>(pq::plugins::HostedPlugin::kMinTailSeconds * 48000.0) / kBlock;
  pq::alloc_trap::ExpectViolations expect;
  {
    pq::RtScope rt;
    // BR22.M: silent in, tail 0: skipped once it was silent for kMinTailSeconds (the reported tail is a lower bound;
    // this case expected it from the second block on).
    for (; k < silent - 1; ++k) hp.slot().process(s.call(k));
    CHECK(hp.idleBlocks() == 0);
    for (; k < silent + 8; ++k) hp.slot().process(s.call(k));
  }
  const uint64_t idle = hp.idleBlocks();
  CHECK(idle >= 4);
  hp.wake();
  {
    pq::RtScope rt;
    hp.slot().process(s.call(k++));
  }
  CHECK(hp.idleBlocks() == idle);  // called
  {
    pq::RtScope rt;
    for (int64_t i = 0; i < silent + 8; ++i) hp.slot().process(s.call(k++));  // (what woke it may sound: the 10 s anew)
  }
  CHECK(expect.count() == 0);
  CHECK(hp.idleBlocks() > idle);  // idle again
}

// VP.13a (review M3): the values the processor was given reach a VST3 edit controller at UI rate (syncController);
// a CLAP has one object (nothing to sync).
TEST_CASE("VP.13a HostedPlugin: a VST3 controller hears the param values the processor was given") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(int(f));
    pq::plugins::PluginDescriptor d = pqt::describeOne(pqt::fxPath(f));
    REQUIRE(!d.uid.empty());
    auto h = pq::plugins::HostedPlugin::create(d, 48000, kBlock);
    REQUIRE(h.ok());
    pq::plugins::HostedPlugin& hp = **h;
    SlotCall s;
    const eng::PluginParamPoint gain[] = {{1, 0.8f}};
    pq::alloc_trap::ExpectViolations expect;
    {
      pq::RtScope rt;
      hp.slot().process(s.call(0, gain, 1, false));
      hp.slot().process(s.call(1, nullptr, 0, false));
    }
    CHECK(expect.count() == 0);
    if (f == PluginFormat::Vst3) {
      CHECK(hp.instance()->getParam(1) == doctest::Approx(0.5));  // the controller has not heard it yet
      CHECK(hp.syncController() == 1);
      CHECK(hp.instance()->getParam(1) == doctest::Approx(0.8));
      CHECK(hp.syncController() == 0);  // told once
    } else {
      CHECK(hp.syncController() == 0);
      CHECK(hp.instance()->getParam(1) == doctest::Approx(0.8));  // (CLAP: the plugin's own value)
    }
  }
}

// VP.13a (review M1): a plugin that announces its latency in every activation (CLAP latency.changed in activate, VST3
// restartComponent(kLatencyChanged) in setActive) leaves nothing raised after a restart: the pump does not restart it
// again.
TEST_CASE("VP.13a HostedPlugin: a restart takes what its own activation announced") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE(int(f));
    const std::string path = pqt::synthPath(f);
    pq::plugins::PluginDescriptor d = pqt::describeOne(path);
    REQUIRE(!d.uid.empty());
    auto h = pq::plugins::HostedPlugin::create(d, 48000, kBlock);
    REQUIRE(h.ok());
    pq::plugins::HostedPlugin& hp = **h;
    auto setMode = pqt::pluginFn<PqTestSetModeFn>(path, "pq_test_plugin_set_mode");
    REQUIRE(setMode != nullptr);
    setMode(kPqModeLatencyEveryActivate);
    (void)hp.instance()->pumpMainThread();
    REQUIRE(hp.restart(48000, kBlock).ok());
    const uint32_t flags = hp.instance()->requests().peekFlags();
    setMode(0);
    CHECK((flags & pq::plugins::request::kLatencyChanged) == 0);
    CHECK((flags & pq::plugins::request::kRestart) == 0);
  }
}
