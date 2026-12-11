// MO.1 (docs/plans/MO.md): every program of the Math corpus (bench/math_corpus/math_corpus.h) — filters typed in the
// Math language — on the interpreter and the JIT against its hand-written C++ twin, in every regime (knobs at rest, a
// knob moving every block, an audio-rate input), global and with 8 voices. The twin is the same algorithm in float32,
// so the outputs agree to float rounding (different transcendental implementations, operation order): each program's
// tolerance is relative to max(1, peak). The regression guard of the MO passes: an optimisation that changes what a
// program computes beyond that fails here.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <optional>
#include <cmath>
#include <string>
#include <vector>

#include "../../bench/math_corpus/math_corpus.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/math_expr.h"
#include "pq/engine/interpreter.h"
#include "pq/jit/compiler.h"

using namespace pq;

namespace {

jit::Compiler& compiler() {
  static std::unique_ptr<jit::Compiler> c;  // lint-static-ok: test thread
  if (!c) c = std::move(jit::Compiler::create({}).value());
  return *c;
}

constexpr uint32_t kBlocks = 150;  // 9600 frames: 0.2 s

double relErr(const std::vector<float>& a, const std::vector<float>& ref) {
  double peak = 0.0, err = 0.0;
  for (size_t i = 0; i < ref.size(); ++i) {
    peak = std::max(peak, static_cast<double>(std::fabs(ref[i])));
    const double d = std::fabs(static_cast<double>(a[i]) - static_cast<double>(ref[i]));
    err = std::isfinite(d) ? std::max(err, d) : 1e30;
  }
  return err / std::max(1.0, peak);
}

// The program's value in double (the document's own simulator, MathScriptSimulator: the reference of the Math
// language), global, fed what the Feed feeds.
std::vector<float> reference(const mo::Program& p, mo::Regime r) {
  const std::optional<doc::MathScript> s = doc::parseMathScript(p.text);
  REQUIRE(s);
  doc::MathScriptSimulator sim(*s);
  mo::Feed f(p, r, 0, kBlocks);
  std::vector<float> out;
  std::array<double, doc::kMathLetters> v{};
  for (uint32_t b = 0; b < kBlocks; ++b) {
    const float* kn = f.knobs(b);
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) v[l] = kn[l];
    for (uint32_t i = 0; i < mo::kBlock; ++i) {
      v[0] = f.x(b)[i];
      if (r == mo::Regime::Audio) v[static_cast<size_t>(p.moving - 'A')] = f.moving(b)[i];
      out.push_back(static_cast<float>(sim.step(v, doc::kMathDefaultTolerance)));
    }
  }
  return out;
}

}  // namespace

TEST_CASE("MO.1 Math corpus: every program on both backends equals its C++ twin, every regime, global and 8 voices") {
  DenormalGuard dg;
  for (const mo::Program& p : mo::corpus())
    for (const mo::Regime r : {mo::Regime::Const, mo::Regime::Moving, mo::Regime::Audio})
      for (const uint32_t voices : {0u, 8u}) {
        CAPTURE(p.name);
        const std::string regime = mo::regimeName(r);
        CAPTURE(regime);
        CAPTURE(voices);
        const graph::Schedule s = mo::scheduleOf(mo::patchText(p, r, voices != 0));
        std::vector<float> twin, interp, jit;
        {
          mo::Feed f(p, r, voices, kBlocks);
          auto t = p.twin(voices, r, p.moving);
          for (uint32_t b = 0; b < kBlocks; ++b) f.run(*t, &twin);
        }
        engine::InterpretOptions eo;
        eo.maxBlockFrames = mo::kBlock;
        eo.maxVoiceGroups = 1;
        auto ii = engine::buildInterpreted(s, eo);
        REQUIRE(ii);
        {
          mo::Feed f(p, r, voices, kBlocks);
          for (uint32_t b = 0; b < kBlocks; ++b) f.run(**ii, &interp);
        }
        jit::CompileOptions jo;
        jo.maxBlockFrames = mo::kBlock;
        jo.maxVoiceGroups = 1;
        auto ji = compiler().compile(s, jo);
        REQUIRE(ji);
        {
          mo::Feed f(p, r, voices, kBlocks);
          for (uint32_t b = 0; b < kBlocks; ++b) f.run(**ji, &jit);
        }
        double peak = 0.0;
        for (const float v : twin) peak = std::max(peak, static_cast<double>(std::fabs(v)));
        CHECK(peak > 1e-3);  // the program does something
        const double tol = r == mo::Regime::Moving ? p.moveTolerance : p.tolerance;
        const double ei = relErr(interp, twin), ej = relErr(jit, twin);
        CAPTURE(ei);
        CAPTURE(ej);
        CHECK(ei <= tol);
        CHECK(ej <= tol);
        if (r != mo::Regime::Moving && voices == 0) {  // against the double reference (no ramps there)
          const double ed = relErr(jit, reference(p, r));
          CAPTURE(ed);
          CHECK(ed <= p.tolerance);
          MESSAGE(p.name << " " << regime << ": |jit - double| / max(1, peak) = " << ed);
        }
      }
}

// MO.2a (optimise.h "Recurrences"): the rewritten programs are as stable as the written ones at the ends of their knobs'
// ranges — each knob at its low end and at its high end in turn, the others at rest: the output with the passes on is
// finite exactly when the unoptimised program's is, and where both are bounded they agree.
TEST_CASE("MO.2a Math corpus: every program at its knobs' edges is as stable optimised as written") {
  DenormalGuard dg;
  graph::OptimiseOptions off;
  off.reassociateLoops = false;
  off.mergeDelays = false;
  off.approximateLoops = false;
  off.approximateAudio = false;  // JF.1
  auto run = [&](const mo::Program& p, const graph::OptimiseOptions& oo) {
    const graph::Schedule s = mo::scheduleOf(mo::patchText(p, mo::Regime::Const, false), oo);
    jit::CompileOptions jo;
    jo.maxBlockFrames = mo::kBlock;
    auto img = compiler().compile(s, jo);
    REQUIRE(img);
    mo::Feed f(p, mo::Regime::Const, 0, kBlocks);
    std::vector<float> out;
    for (uint32_t b = 0; b < kBlocks; ++b) f.run(**img, &out);
    return out;
  };
  for (const mo::Program& base : mo::corpus())
    for (size_t k = 0; k < base.knobs.size(); ++k)
      for (const bool high : {false, true}) {
        mo::Program p = base;
        p.knobs[k].value = high ? p.knobs[k].hi : p.knobs[k].lo;
        CAPTURE(p.name);
        CAPTURE(p.knobs[k].letter);
        CAPTURE(p.knobs[k].value);
        const std::vector<float> on = run(p, {}), ref = run(p, off);
        auto bounded = [](const std::vector<float>& v) {
          for (const float x : v)
            if (!std::isfinite(x) || std::fabs(x) > 1e6f) return false;
          return true;
        };
        const bool bOn = bounded(on), bRef = bounded(ref);
        CHECK(bOn == bRef);
        if (bOn && bRef) {
          const double e = relErr(on, ref);
          CAPTURE(e);
          CHECK(e <= 1e-3);
        }
      }
}
