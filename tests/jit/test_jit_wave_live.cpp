// TMM.8: wavetable_live and wavetable_shape inside oversample regions through whole images — the interpreter and the
// JIT bit-identical (audio-rate and param-rate controls, corrections on, table swaps), nothing allocates in process().
#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../dsp/frame_table_fixtures.h"
#include "../engine/interp_harness.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/note_events.h"
#include "pq/engine/program_host.h"
#include "pq/engine/voices.h"
#include "pq/jit/compiler.h"

using namespace interp_test;
namespace jit = pq::jit;
namespace dsp = pq::dsp;

namespace {

using TablePtr = std::shared_ptr<const dsp::FrameTable>;

jit::Compiler& compiler() {
  static std::unique_ptr<jit::Compiler> c = [] {
    auto r = jit::Compiler::create();
    REQUIRE(r.ok());
    return std::move(r.value());
  }();
  return *c;
}

TablePtr build(std::vector<ftfix::Cycle> cycles, bool antiderivative) {
  dsp::FrameTableBuilder b;
  ftfix::SpecHolder s(std::move(cycles), 48000, 16);
  s.spec.antiderivative = antiderivative;
  auto t = b.build(s.spec);
  REQUIRE(t.ok());
  return std::make_shared<const dsp::FrameTable>(std::move(t.value()));
}

// Slot 1: Phase-mode tables; slot 2: Shape-mode tables (with the antiderivative arrays).
struct Rig {
  pq::EpochReclaimer rec{1};
  pq::EpochReclaimer::ReaderId reader{};
  TablePtr a1 = build({ftfix::basic(dsp::BasicCycle::Saw), ftfix::basic(dsp::BasicCycle::Square)}, false);
  TablePtr b1 = build(ftfix::drawnFixture(4), false);
  TablePtr a2 = build({ftfix::basic(dsp::BasicCycle::Square)}, true);
  TablePtr b2 = build({ftfix::basic(dsp::BasicCycle::Saw), ftfix::basic(dsp::BasicCycle::Triangle)}, true);
  std::unique_ptr<dsp::FrameTableSlot> s1 = std::make_unique<dsp::FrameTableSlot>(a1);
  std::unique_ptr<dsp::FrameTableSlot> s2 = std::make_unique<dsp::FrameTableSlot>(a2);
  std::vector<const dsp::FrameTableSlot*> slots{nullptr, s1.get(), s2.get()};
  eng::Resources res;
  Rig() {
    reader = *rec.registerReader();
    res.frameTables = slots;
  }
  ~Rig() { rec.unregisterReader(reader); }
  void swap(bool toB) {
    s1->publish(toB ? b1 : a1, rec);
    s2->publish(toB ? b2 : a2, rec);
    rec.collect();
  }
};

pq::Result<std::unique_ptr<eng::ProgramImage>> buildImage(int backend, const Schedule& s, const eng::Resources& res) {
  if (backend == 0) {
    eng::InterpretOptions io;
    io.maxBlockFrames = 64;
    io.maxVoiceGroups = 1;
    io.resources = &res;
    return eng::buildInterpreted(s, io);
  }
  jit::CompileOptions o;
  o.maxBlockFrames = 64;
  o.maxVoiceGroups = 1;
  o.resources = &res;
  return compiler().compile(s, o);
}

// The Wavetable's live path (modulated warp and sync from an audio input, a param fold, Pulse width, corrections) at
// ×4 and Shape mode at ×2, as the meta expansion builds them.
const char* kPatch = R"(
patch W {
  in ph : audio
  in m : audio
  param fold = 0.2 [0..1]
  param pos = 0.3 [0..1]
  out y : audio
  out z : audio
  oversample(4, phase: ph) {
    y = wavetable_live(ph, pos, m, fold, m * 0.5 + 0.5, 0, 0, 0, 1, 2, 1)
  }
  oversample(2) {
    z = wavetable_shape(m * 1.5, pos, 2)
  }
}
)";

}  // namespace

TEST_CASE("wavetable_live / wavetable_shape in oversample regions: interpreter == JIT through swaps; no allocation") {
  const Compiled c = compileText(kPatch);
  constexpr uint32_t kBlock = 41, kN = 41 * 100;
  std::vector<float> phase(kN), mod(kN);
  double acc = 0.0;
  for (uint32_t n = 0; n < kN; ++n) {
    phase[n] = static_cast<float>(acc);
    acc += (220.0 + 1500.0 * n / kN) / 48000.0;
    acc -= std::floor(acc);
    mod[n] = static_cast<float>(std::sin(n * 2.0 * 3.14159265358979 * 700.0 / 48000.0));
  }
  std::vector<float> outs[2][2];
  uint64_t violations = 0;
  for (int backend = 0; backend < 2; ++backend) {
    CAPTURE(backend);
    Rig rig;
    auto img = buildImage(backend, c.sched, rig.res);
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const eng::ImageInterface& face = (*img)->io();
    REQUIRE(face.globalIn.size() == 2);
    REQUIRE(face.globalOut.size() == 2);
    std::vector<float> in[2] = {std::vector<float>(64), std::vector<float>(64)};
    std::vector<float> out[2] = {std::vector<float>(64), std::vector<float>(64)};
    const float* inP[2] = {in[0].data(), in[1].data()};
    float* outP[2] = {out[0].data(), out[1].data()};
    for (uint32_t t0 = 0, blk = 0; t0 < kN; t0 += kBlock, ++blk) {
      if (blk == 30) rig.swap(true);
      if (blk == 31) rig.swap(false);  // inside the first fade: it waits (AU.fold), then fades on
      if (blk == 70) rig.swap(true);
      for (uint32_t s = 0; s < 2; ++s)
        std::copy_n((face.globalIn[s].ordinal == 0 ? phase : mod).begin() + t0, kBlock, in[s].begin());
      eng::ProcessContext ctx;
      ctx.frames = kBlock;
      ctx.sampleRate = 48000.0;
      ctx.sampleTime = t0;
      ctx.in = inP;
      ctx.numIn = 2;
      ctx.out = outP;
      ctx.numOut = 2;
      violations += pq::alloc_trap::countRtViolations([&] {
        pq::DenormalGuard dg;
        (*img)->process(ctx);
      });
      rig.rec.quiescent(rig.reader);
      const pq::graph::Patch& P = c.sched.rewritten ? c.sched.rewritten->patch : c.typed.patch;
      for (uint32_t s = 0; s < 2; ++s) {
        const uint32_t k = P.nodeName(face.globalOut[s].node) == "z" ? 1u : 0u;
        outs[backend][k].insert(outs[backend][k].end(), out[s].begin(), out[s].begin() + kBlock);
      }
    }
  }
  CHECK(violations == 0);
  for (int k = 0; k < 2; ++k) {
    CAPTURE(k);
    REQUIRE(outs[0][k].size() == outs[1][k].size());
    CHECK(std::memcmp(outs[0][k].data(), outs[1][k].data(), outs[0][k].size() * sizeof(float)) == 0);
    double peak = 0;
    bool finite = true;
    for (const float v : outs[0][k]) {
      finite &= std::isfinite(v);
      peak = std::max(peak, std::fabs(static_cast<double>(v)));
    }
    CHECK(finite);
    CHECK(peak > 0.2);
  }
}

// CP.4 (pq/dsp/atoms.h "KernelFramePair"): a feedback loop through wavetable_live inside its oversample region — its own
// output, a sample late, into its phase distortion (the ticket 2026-12-17_23-52-58's loop shape: BR.B runs it one inner
// frame a call). The JIT calls the kernel's per-frame pair there (prepare at the block's first frame, step per frame);
// the interpreter calls the kernel: bit-identical, Mirror with corrections and Bend without, through a table swap and
// its crossfade (the step's fallback to the kernel), at odd block sizes; nothing allocates.
TEST_CASE("wavetable_live in a per-sample feedback loop: the JIT's per-frame pair == the interpreter's kernel (CP.4)") {
  for (const char* modes : {"1, 1", "0, 0", "2, 1", "0, 1", "1.25, 1", "0.25, 0"}) {  // the warp mode, the corrections (after the table)
    CAPTURE(std::string(modes));
    const std::string text = std::string(R"(
patch L {
  in ph : audio
  param pos = 0.3 [0..1]
  out y : audio
  oversample(4, phase: ph) {
    w = wavetable_live(ph, pos, 0.25, 0, 0, z1(w) * 0.6, 0, 0, 1, )") + modes + R"()
    y = w
  }
}
)";
    const Compiled c = compileText(text.c_str());
    jit::CompileStats st;
    {
      Rig rig;
      jit::CompileOptions o;
      o.maxBlockFrames = 64;
      o.maxVoiceGroups = 1;
      o.resources = &rig.res;
      REQUIRE(compiler().compile(c.sched, o, &st).ok());
    }
    CHECK(st.framePairs + st.wavetablesInline >= 1);  // (SW.J2: the frame generated inline, its prepare the pair's)
    constexpr uint32_t kBlock = 37, kN = 37 * 80;
    std::vector<float> phase(kN);
    double acc = 0.0;
    for (uint32_t n = 0; n < kN; ++n) {
      phase[n] = static_cast<float>(acc);
      acc += 330.0 / 48000.0;
      acc -= std::floor(acc);
    }
    std::vector<float> outs[2];
    uint64_t violations = 0;
    for (int backend = 0; backend < 2; ++backend) {
      CAPTURE(backend);
      Rig rig;
      auto img = buildImage(backend, c.sched, rig.res);
      REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
      std::vector<float> in(64), out(64);
      const float* inP[1] = {in.data()};
      float* outP[1] = {out.data()};
      for (uint32_t t0 = 0, blk = 0; t0 < kN; t0 += kBlock, ++blk) {
        if (blk == 20) rig.s1->tap()->addReader();  // AQ.2: watched from here on
        if (blk == 40) rig.swap(true);
        std::copy_n(phase.begin() + t0, kBlock, in.begin());
        eng::ProcessContext ctx;
        ctx.frames = kBlock;
        ctx.sampleRate = 48000.0;
        ctx.sampleTime = t0;
        ctx.in = inP;
        ctx.numIn = 1;
        ctx.out = outP;
        ctx.numOut = 1;
        violations += pq::alloc_trap::countRtViolations([&] {
          pq::DenormalGuard dg;
          (*img)->process(ctx);
        });
        rig.rec.quiescent(rig.reader);
        outs[backend].insert(outs[backend].end(), out.begin(), out.begin() + kBlock);
      }
    }
    CHECK(violations == 0);
    REQUIRE(outs[0].size() == outs[1].size());
    CHECK(std::memcmp(outs[0].data(), outs[1].data(), outs[0].size() * sizeof(float)) == 0);
    double peak = 0;
    for (const float v : outs[0]) peak = std::max(peak, std::fabs(static_cast<double>(v)));
    CHECK(peak > 0.2);
    CHECK(std::isfinite(peak));
  }
}

// SW.J2 (pq/dsp/wave_live_ir.h): the generated frame of the live Wavetable in a per-sample voice loop — warp and fold
// per sample from the loop, a param drive (0: off at run time) and bias (on), position / drive / bias moving (ramps), every warp mode with and without
// corrections — through 1 voice (lane 0), 3 (a sparse group: masked lanes), 8 (all lanes), voices ending (a lane that
// ran and is free: the step clears it) and a table swap with its crossfade (the step's fallback): interpreter == JIT bit
// for bit, nothing allocates, and with PQ_JIT_INLINE_WAVETABLE unset the frame is generated. AQ.2: a reader on the tap
// for 40 of the blocks (an open panel) changes no bit, and gets one sample per 8 base-rate frames from the JIT's loop.
TEST_CASE("wavetable_live in a per-sample voice loop: the generated frame == the interpreter's kernel (SW.J2)") {
  for (const char* modes : {"0, 0", "0, 1", "1, 0", "1, 1", "2, 0", "2, 1"})
    for (const char* drive : {"0", "0.4"}) {
      CAPTURE(std::string(modes));
      CAPTURE(std::string(drive));
      const std::string text = std::string(R"(
patch VL {
  param pos = 0.3 [0..1]
  param dr = )") + drive + R"( [0..1]
  param bi = 0.25 [-1..1]
  out y : audio voice
  ph = phasor(voice.hz)
  oversample(4, phase: ph) {
    w = wavetable_live(ph, pos, 0.2 + z1(w) * 0.3, z1(w) * 0.2 + 0.2, 0.1, z1(w) * 0.6, dr, bi, 1, )" + modes + R"()
    y = w * gate_to_real(voice.gate)
  }
}
)";
      const Compiled c = compileText(text.c_str());
      jit::CompileStats st;
      {
        Rig rig;
        jit::CompileOptions o;
        o.maxBlockFrames = 64;
        o.maxVoiceGroups = 1;
        o.resources = &rig.res;
        REQUIRE(compiler().compile(c.sched, o, &st).ok());
      }
      CHECK(st.wavetablesInline >= 1);
      constexpr uint32_t kBlock = 64, kBlocks = 60;
      std::vector<float> mix[2];
      uint64_t violations = 0;
      for (int backend = 0; backend < 2; ++backend) {
        CAPTURE(backend);
        Rig rig;
        auto img = buildImage(backend, c.sched, rig.res);
        REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
        eng::VoiceEngine ve;
        eng::VoiceConfig cfg;
        cfg.maxVoices = 8;
        REQUIRE(ve.prepare(img->get(), cfg).ok());
        eng::EventBuffer buf(64);
        for (uint32_t b = 0; b < kBlocks; ++b) {
          if (b == 40) rig.swap(true);
          if (b == 12) rig.s1->tap()->addReader();
          if (b == 52) rig.s1->tap()->removeReader();
          buf.clear();
          if (b == 0) buf.push(eng::noteOn(0, 1, 110.0f, 0.7f));  // one voice
          if (b == 10)
            for (uint32_t v = 2; v <= 3; ++v) buf.push(eng::noteOn(7, v, 110.0f + 71.0f * v, 0.6f));  // three
          if (b == 20)
            for (uint32_t v = 4; v <= 8; ++v) buf.push(eng::noteOn(3, v, 90.0f + 53.0f * v, 0.5f));  // eight
          if (b == 30)
            for (uint32_t v = 3; v <= 8; ++v) buf.push(eng::noteOff(5, v));  // two left
          eng::ProcessContext ctx;
          ctx.frames = kBlock;
          ctx.sampleRate = 48000.0;
          ctx.sampleTime = static_cast<int64_t>(b) * kBlock;
          ctx.events = &buf.list();
          // pos, dr, bi: moved now and then (the params' ramps move: every ramped input a block for that block)
          const float d0 = std::stof(drive);
          const float params[3] = {b < 15 ? 0.3f : 0.55f, b >= 25 && b < 35 ? 0.3f - d0 * 0.5f : d0, b < 45 ? 0.25f : -0.4f};
          ctx.params = params;
          violations += pq::alloc_trap::countRtViolations([&] {
            pq::DenormalGuard dg;
            ve.process(ctx);
          });
          rig.rec.quiescent(rig.reader);
          mix[backend].insert(mix[backend].end(), ve.mix(0), ve.mix(0) + kBlock);
        }
        if (backend == 1) CHECK(rig.s1->tap()->written(0) == 40u);  // 64 / 8 samples a block: a record each
      }
      CHECK(violations == 0);
      REQUIRE(mix[0].size() == mix[1].size());
      size_t firstDiff = mix[0].size();
      for (size_t n = 0; n < mix[0].size() && firstDiff == mix[0].size(); ++n)
        if (std::memcmp(&mix[0][n], &mix[1][n], sizeof(float)) != 0) firstDiff = n;
      CAPTURE(firstDiff);
      CHECK(firstDiff == mix[0].size());
      double peak = 0;
      for (const float v : mix[1]) peak = std::max(peak, std::fabs(static_cast<double>(v)));
      CHECK(peak > 0.05);
      CHECK(std::isfinite(peak));
    }
}

// SW.J5: the same loop with up to 24 voices — two occupied groups run through the stage's PAIR function, whose generated
// frame is one 16-lane frame of both groups when they agree on the shapers' flags and moving ramps, else each group's
// own frame or step. Voices: 9 (a group with a lone voice beside a full one), 16, releases (sparse groups with lanes
// that ran and are free), velocities that switch the drive on in one group only (the per-group fallback), a param
// ramp moving, a table swap; every warp mode with and without corrections; Pairs256 and Pairs512 (= Pairs256 without
// AVX-512): interpreter == JIT bit for bit, nothing allocates, and the stage got its pair function.
TEST_CASE("wavetable_live in a per-sample voice loop: a voice pair's generated frame == the interpreter's kernel (SW.J5)") {
  for (const jit::VoiceCode vc : {jit::VoiceCode::Pairs256, jit::VoiceCode::Pairs512})
    for (const char* modes : {"0, 0", "0, 1", "1, 1", "2, 0", "2, 1"}) {
      CAPTURE(static_cast<int>(vc));
      CAPTURE(std::string(modes));
      const std::string text = std::string(R"(
patch VP {
  param pos = 0.3 [0..1]
  param bi = 0.25 [-1..1]
  out y : audio voice
  ph = phasor(voice.hz)
  oversample(4, phase: ph) {
    w = wavetable_live(ph, pos, 0.2 + z1(w) * 0.3, z1(w) * 0.2 + 0.2, 0.1, z1(w) * 0.6, max(voice.velocity - 0.6, 0) * 2, bi, 1, )") + modes + R"()
    y = w * gate_to_real(voice.gate)
  }
}
)";
      const Compiled c = compileText(text.c_str());
      constexpr uint32_t kGroups = 4;
      auto image = [&](int backend, const eng::Resources& res) -> pq::Result<std::unique_ptr<eng::ProgramImage>> {
        if (backend == 0) {
          eng::InterpretOptions io;
          io.maxBlockFrames = 64;
          io.maxVoiceGroups = kGroups;
          io.resources = &res;
          return eng::buildInterpreted(c.sched, io);
        }
        jit::CompileOptions o;
        o.maxBlockFrames = 64;
        o.maxVoiceGroups = kGroups;
        o.resources = &res;
        o.voiceCode = vc;
        return compiler().compile(c.sched, o);
      };
      jit::CompileStats st;
      {
        Rig rig;
        jit::CompileOptions o;
        o.maxBlockFrames = 64;
        o.maxVoiceGroups = kGroups;
        o.resources = &rig.res;
        o.voiceCode = vc;
        REQUIRE(compiler().compile(c.sched, o, &st).ok());
      }
      CHECK(st.pairedStages >= 1);
      CHECK(st.wavetablesInline >= 2);  // (the group function's frame and the pair's)
      constexpr uint32_t kBlock = 64, kBlocks = 70;
      std::vector<float> mix[2];
      uint64_t violations = 0;
      for (int backend = 0; backend < 2; ++backend) {
        CAPTURE(backend);
        Rig rig;
        auto img = image(backend, rig.res);
        REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
        eng::VoiceEngine ve;
        eng::VoiceConfig cfg;
        cfg.maxVoices = 24;
        REQUIRE(ve.prepare(img->get(), cfg).ok());
        eng::EventBuffer buf(64);
        for (uint32_t b = 0; b < kBlocks; ++b) {
          if (b == 50) rig.swap(true);
          if (b == 12) rig.s1->tap()->addReader();  // AQ.2 (both groups of a pair sampled)
          if (b == 62) rig.s1->tap()->removeReader();
          buf.clear();
          if (b == 0)
            for (uint32_t v = 1; v <= 8; ++v) buf.push(eng::noteOn(0, v, 100.0f + 37.0f * v, 0.5f));  // a full group, drive off
          if (b == 8) buf.push(eng::noteOn(5, 9, 523.0f, 0.5f));  // nine: a lone voice in the second group
          if (b == 16)
            for (uint32_t v = 10; v <= 16; ++v) buf.push(eng::noteOn(9, v, 80.0f + 61.0f * v, 0.5f));  // sixteen
          if (b == 26)
            for (uint32_t v = 2; v <= 14; v += 3) buf.push(eng::noteOff(3, v));  // sparse groups, lanes free
          if (b == 34)
            for (uint32_t v = 17; v <= 22; ++v) buf.push(eng::noteOn(11, v, 70.0f + 45.0f * v, 0.9f));  // drive on in some
          if (b == 44)
            for (uint32_t v = 1; v <= 22; v += 2) buf.push(eng::noteOff(7, v));
          eng::ProcessContext ctx;
          ctx.frames = kBlock;
          ctx.sampleRate = 48000.0;
          ctx.sampleTime = static_cast<int64_t>(b) * kBlock;
          ctx.events = &buf.list();
          const float params[2] = {b < 20 ? 0.3f : 0.55f, b < 40 ? 0.25f : -0.4f};  // (ramps move at 20 and 40)
          ctx.params = params;
          violations += pq::alloc_trap::countRtViolations([&] {
            pq::DenormalGuard dg;
            ve.process(ctx);
          });
          rig.rec.quiescent(rig.reader);
          mix[backend].insert(mix[backend].end(), ve.mix(0), ve.mix(0) + kBlock);
        }
      }
      CHECK(violations == 0);
      REQUIRE(mix[0].size() == mix[1].size());
      size_t firstDiff = mix[0].size();
      for (size_t n = 0; n < mix[0].size() && firstDiff == mix[0].size(); ++n)
        if (std::memcmp(&mix[0][n], &mix[1][n], sizeof(float)) != 0) firstDiff = n;
      CAPTURE(firstDiff);
      CHECK(firstDiff == mix[0].size());
      double peak = 0;
      for (const float v : mix[1]) peak = std::max(peak, std::fabs(static_cast<double>(v)));
      CHECK(peak > 0.05);
      CHECK(std::isfinite(peak));
    }
}
