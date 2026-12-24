// TMM.11: the Envelope meta module — its expansion (forms, the voice's end as `done`, fixed ids, the text form parses
// back), bit-identity with stdlib msenv (mode None) when every curve is 0 on both backends, the curves' shapes against
// the continuous-time law the face draws (attack / decay / release reach their goals at their times; concave and convex
// sides of a straight line), clicks-free early releases with curves, `in` as a VCA, amount, and the tap's encoding.
// TD.1: Mode Trigger — a one-sample gate plays the whole shape (released at the sustain level), retriggers rise from the
// current level, a voice plays a one-shot.
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "pq/compile/compile.h"
#include "pq/engine/offline_render.h"
#include "pq/graph/parse.h"
#include "pq/graph/patch_file.h"
#include "pq/meta/envelope.h"
#include "pq/meta/registry.h"
#include "pq/pqc/pqc.h"

using namespace pq;
using namespace pq::meta;

namespace {

namespace fs = std::filesystem;

fs::path writeTemp(const std::string& name, const std::string& text) {
  const fs::path p = fs::temp_directory_path() / ("pq_test_env_" + name);
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

std::vector<float> render(const fs::path& file, const std::string& notes, double seconds,
                          std::vector<std::pair<std::string, float>> params = {},
                          pqc::Backend backend = pqc::Backend::Interpreter, const std::string& patch = {},
                          double sampleRate = 48000.0) {
  pqc::RenderOptions o;
  o.compile.sampleRate = sampleRate;
  o.patch = patch;
  o.notes = notes;
  o.seconds = seconds;
  o.params = std::move(params);
  o.backend = backend;
  engine::BufferSink sink;
  auto r = pqc::renderFile(file, o, sink);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  REQUIRE(sink.channels.size() == 1);
  return sink.channels[0];
}

Expansion mustExpand(const ExpandContext& c) {
  auto e = expand(envelopeType(), c, "x");
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  return std::move(e.value());
}

const char* kEnv = R"(patch Env {
  out out : audio voice mono
  env1 = meta_envelope()
  out = env1
}
)";

std::string refText() {
  const std::string msenv = (fs::path(PQ_TEST_DATA_DIR) / ".." / "stdlib" / "envelopes" / "msenv.pqp").generic_string();
  return "import \"" + msenv + R"("
patch Ref {
  param a   = 5ms   [0ms..60s] @unit(s)
  param d   = 400ms [0ms..60s] @unit(s)
  param r   = 250ms [0ms..60s] @unit(s)
  param sus = 0.6   [0..1]
  out out : audio voice mono
  out = msenv(voice.gate, a: a, d: d, r: r, sus: sus)
}
)";
}

constexpr double kSr = 48000.0;

// A sink that keeps nothing (timings).
class Discard final : public engine::AudioSink {
public:
  Status begin(uint32_t, uint32_t, uint64_t) override { return Ok{}; }
  Status write(const float* const*, uint32_t) override { return Ok{}; }
  Status end() override { return Ok{}; }
};
size_t at(double seconds) { return static_cast<size_t>(std::llround(seconds * kSr)); }

}  // namespace

TEST_CASE("envelope: expansion — forms, done, ids, the text form parses back, the tap") {
  const Type& t = envelopeType();
  CHECK(findType("envelope") == &t);
  CHECK(t.voiceEnd);
  CHECK(t.chainInput == t.inputIndex("in"));  // TMM.10-fix1: the chain feeds `in`, in every form
  ExpandContext c;
  const Expansion a = mustExpand(c), b = mustExpand(c);
  CHECK(a.patch == b.patch);
  CHECK(a.key == b.key);
  REQUIRE(a.resources.size() == 1);
  CHECK(a.resources[0].kind == ResourceKind::VoiceTap);
  // Nested: inputs in (1) and gate (voice.gate), outputs out and done.
  REQUIRE(a.patch.findByName("in"));
  REQUIRE(a.patch.findByName("gate"));
  REQUIRE(a.patch.findByName("done"));
  CHECK(a.patch.node(*a.patch.findByName("done")).id.value == kOutputIdBase + 1);
  CHECK(a.patch.node(*a.patch.findByName("attack")).id.value == kParamIdBase);
  const std::string text = graph::print(a.patch);
  CAPTURE(text);
  auto parsed = graph::parse(text, "expansion.pqp");
  REQUIRE_MESSAGE(parsed.ok(), (parsed.ok() ? std::string() : parsed.error().message));
  REQUIRE(parsed->patches.size() == 1);
  CHECK(parsed->patches[0] == a.patch);
  // The chain voice form: `in` is the run's voice signal, done an output.
  ExpandContext v;
  v.form = Form::ChainVoice;
  const Expansion cv = mustExpand(v);
  CHECK(cv.patch.findByName("done").has_value());
  CHECK_FALSE(cv.patch.findByName("gate").has_value());  // reads its default (voice.gate)
  // TMM.10-fix1: at the note source too (no exclusion): `in` has no note signal (Reads::Signal) and reads its default
  // 1 — the envelope per note —, the gate is the voice's, `done` its own end.
  ExpandContext ins;
  ins.form = Form::ChainNotes;
  const Expansion cn = mustExpand(ins);
  CHECK_FALSE(cn.patch.findByName("in").has_value());
  REQUIRE(cn.patch.findByName("done").has_value());
  // The prelude has every form.
  const auto pre = prelude();
  const Prelude::Entry* e = pre->find("envelope");
  REQUIRE(e != nullptr);
  CHECK(e->voice.has_value());
  CHECK(e->notes.has_value());
  CHECK(e->audio.has_value());
  // The tap's encoding.
  for (const double lvl : {0.0, 0.25, 0.6, 1.0})
    for (const bool rel : {false, true}) {
      const EnvelopeTap d = decodeEnvelopeTap(static_cast<float>(encodeEnvelopeTap(lvl, rel)));
      CHECK(d.released == rel);
      CHECK(d.level == doctest::Approx(lvl).epsilon(1e-6));
    }
}

TEST_CASE("envelope: every curve 0 renders bit-identical to msenv (mode None) on both backends") {
  const fs::path env = writeTemp("env.pqp", kEnv), ref = writeTemp("ref.pqp", refText());
  struct Set {
    float a, d, sus, r;
  };
  // Released inside the attack, inside the decay, after sustaining; overlapping voices; an instant attack.
  const std::string notes = "57@0:0.02 60@0.05:0.15 64@0.1:0.6 69@0.3:0.25 72@0.45:0.05";
  for (const Set s : {Set{0.05f, 0.2f, 0.5f, 0.1f}, Set{0.0f, 0.03f, 0.0f, 0.4f}, Set{0.3f, 1.5f, 1.0f, 0.002f}, Set{0.0f, 0.0f, 0.5f, 0.0f}}) {
    for (const pqc::Backend b : {pqc::Backend::Interpreter, pqc::Backend::Jit}) {
      CAPTURE(compile::backendLabel(b));
      CAPTURE(s.a);
      const std::vector<float> y = render(env, notes, 1.2,
                                          {{"env1__attack", s.a}, {"env1__decay", s.d}, {"env1__sustain", s.sus},
                                           {"env1__release", s.r}},
                                          b);
      const std::vector<float> x = render(ref, notes, 1.2, {{"a", s.a}, {"d", s.d}, {"sus", s.sus}, {"r", s.r}}, b);
      REQUIRE(y.size() == x.size());
      size_t diff = 0, nonzero = 0, first = y.size();
      for (size_t i = 0; i < y.size(); ++i) {
        if (y[i] != x[i] && first == y.size()) first = i;
        diff += y[i] != x[i] ? 1u : 0u;
        nonzero += y[i] != 0.0f ? 1u : 0u;
      }
      CAPTURE(first);
      CHECK(diff == 0);
      CHECK(nonzero > y.size() / 4);
    }
  }
  fs::remove(env);
  fs::remove(ref);
}

TEST_CASE("envelope: every time starts at 0 s: each goal at the next sample, finite on every curve, both backends") {
  for (const uint32_t i : {kEnvAttack, kEnvDecay, kEnvRelease}) {
    const ParamSpec& s = envelopeType().params[i];
    CAPTURE(std::string(s.name));
    CHECK(travelToValue(s, 0.0) == 0.0);
    CHECK(travelToValue(s, valueToTravel(s, s.def)) == doctest::Approx(s.def));
  }
  CHECK(envelopeType().params[kEnvDecay].def == 0.4);
  CHECK(envelopeType().params[kEnvRelease].def == 0.25);
  const fs::path env = writeTemp("envz.pqp", kEnv);
  for (const float c : {-1.0f, 0.0f, 1.0f})
    for (const pqc::Backend b : {pqc::Backend::Interpreter, pqc::Backend::Jit}) {
      CAPTURE(c);
      CAPTURE(compile::backendLabel(b));
      const std::vector<float> y = render(env, "69@0.1:0.2", 0.5,
                                          {{"env1__attack", 0.0f}, {"env1__decay", 0.0f}, {"env1__sustain", 0.5f}, {"env1__release", 0.0f},
                                           {"env1__acurve", c}, {"env1__dcurve", c}, {"env1__rcurve", c}}, b);
      for (const float v : y) REQUIRE((std::isfinite(v) && v >= 0.0f && v <= 1.0f));
      const auto on = static_cast<size_t>(std::find_if(y.begin(), y.end(), [](float v) { return v > 0.0f; }) - y.begin());
      REQUIRE(on + 2 < y.size());
      CHECK(y[on] == doctest::Approx(1.0).epsilon(1e-3));  // (a bent attack may take its last rounding on the next sample)
      for (size_t i = on + 2; i < at(0.3) - 2; ++i) REQUIRE(y[i] == doctest::Approx(0.5).epsilon(1e-3));
      for (size_t i = at(0.3) + 3; i < y.size(); ++i) REQUIRE(y[i] <= 1e-4f);
      CHECK(y.back() == 0.0f);
    }
  fs::remove(env);
}

TEST_CASE("envelope: curves follow the law the face draws; goals reached at their times") {
  const fs::path env = writeTemp("envc.pqp", kEnv);
  const double a = 0.1, d = 0.2, sus = 0.4, r = 0.15;
  for (const double c : {-0.8, -0.3, 0.3, 0.8}) {
    CAPTURE(c);
    const std::vector<float> y =
        render(env, "69@0:0.5", 0.8,
               {{"env1__attack", float(a)}, {"env1__decay", float(d)}, {"env1__sustain", float(sus)},
                {"env1__release", float(r)}, {"env1__acurve", float(c)}, {"env1__dcurve", float(c)},
                {"env1__rcurve", float(c)}});
    const EnvSegmentLaw al = envAttackLaw(c), fl = envFallLaw(c);
    // Attack: on the law (within float rounding of the recursion), concave above the line for c > 0, convex below.
    for (const double u : {0.1, 0.25, 0.5, 0.75, 0.9}) {
      const double want = envAttackLevel(al, u), got = y[at(u * a)];
      CHECK(got == doctest::Approx(want).epsilon(2e-3).scale(1.0));
      if (c > 0) CHECK(got > u);
      else CHECK(got < u);
    }
    // The peak is reached at time a (within a sample; the decay starts on the next one).
    float peak = 0.0f;
    for (size_t i = at(a) - 2; i <= at(a) + 1; ++i) peak = std::max(peak, y[i]);
    CHECK(peak == 1.0f);
    CHECK(y[at(a) - 3] < 1.0f);
    // Decay toward the sustain, from 1 at time a.
    for (const double u : {0.2, 0.5, 0.8}) {
      const double want = envFallLevel(fl, 1.0, sus, 1.0 - sus, u), got = y[at(a + u * d)];
      CHECK(got == doctest::Approx(want).epsilon(3e-3).scale(1.0));
    }
    // With c > 0 the sustain is reached at time d (an overshoot; within float32's grid near the level, whose rounding
    // of the last per-sample steps delays the very end by a few dozen samples), then held exactly.
    if (c > 0) {
      CHECK(std::abs(y[at(a + d)] - sus) <= 1e-4);
      CHECK(y[at(a + d + 0.01)] == static_cast<float>(sus));
    }
    // Release from the sustain at 0.5 s (span 1: the full scale).
    for (const double u : {0.1, 0.3}) {
      const double want = envFallLevel(fl, sus, 0.0, 1.0, u), got = y[at(0.5 + u * r)];
      CHECK(got == doctest::Approx(want).epsilon(3e-3).scale(1.0));
    }
    CHECK(y[at(0.5 + r) + 2] <= 1.5e-4);
    CHECK(y.back() == 0.0f);
  }
  fs::remove(env);
}

TEST_CASE("envelope: cost per voice-sample against msenv (JIT, 16 held voices)" * doctest::test_suite("perf")) {
  // The JIT's code does not depend on the host build's preset (LLVM generates it), so this measures the kernel the
  // engine runs; wall-clock, so load-sensitive (perf label).
  const fs::path env = writeTemp("envb.pqp", kEnv), ref = writeTemp("refb.pqp", refText());
  const fs::path gate = writeTemp("gateb.pqp", "patch G {\n  out out : audio voice mono\n  out = gate_to_real(voice.gate)\n}\n");
  std::string notes;
  for (int k = 0; k < 16; ++k) notes += std::to_string(40 + 3 * k) + "@0:30 ";
  auto best = [&](const fs::path& f, std::vector<std::pair<std::string, float>> params, uint32_t& ops) {
    double t = 1e30;
    for (int i = 0; i < 3; ++i) {
      pqc::RenderOptions o;
      o.notes = notes;
      o.seconds = 20.0;
      o.params = params;
      o.backend = pqc::Backend::Jit;
      Discard sink;
      auto r = pqc::renderFile(f, o, sink);
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
      ops = r->ops;
      t = std::min(t, r->stats.wallSeconds);
    }
    return t * 1e9 / (20.0 * kSr * 16.0);  // ns per voice-sample
  };
  uint32_t opsE = 0, opsC = 0, opsR = 0, opsG = 0;
  const double e = best(env, {}, opsE);
  const double c = best(env, {{"env1__acurve", 0.5f}, {"env1__dcurve", -0.5f}, {"env1__rcurve", 0.5f}}, opsC);
  const double r = best(ref, {}, opsR);
  const double g = best(gate, {}, opsG);
  MESSAGE("ns/voice-sample: meta_envelope " << e << " (" << opsE << " ops), with curves " << c << ", msenv " << r << " ("
                                            << opsR << " ops), gate alone " << g << " (" << opsG << " ops)");
  CHECK(e > 0.0);
  fs::remove(env);
  fs::remove(ref);
  fs::remove(gate);
}

TEST_CASE("envelope: early releases, retriggers and curve drags never click; in is a VCA; amount scales") {
  const fs::path env = writeTemp("envr.pqp", kEnv);
  // Released halfway up a curved attack and halfway down a curved decay: the largest step stays a few per mille.
  for (const double c : {-1.0, -0.5, 0.0, 0.5, 1.0}) {
    CAPTURE(c);
    const std::vector<float> y = render(env, "69@0:0.05 72@0.3:0.17", 0.8,
                                        {{"env1__attack", 0.1f}, {"env1__decay", 0.2f}, {"env1__sustain", 0.3f},
                                         {"env1__release", 0.1f}, {"env1__acurve", float(c)}, {"env1__dcurve", float(c)},
                                         {"env1__rcurve", float(c)}});
    float worst = 0.0f;
    for (size_t i = 1; i < y.size(); ++i) worst = std::max(worst, std::abs(y[i] - y[i - 1]));
    CHECK(worst < 0.01f);
  }
  // amount scales; a wired `in` multiplies (a VCA).
  const fs::path vca = writeTemp("vca.pqp", R"(patch Vca {
  out out : audio voice mono
  env1 = meta_envelope(0.5, amount: 0.5)
  out = env1
}
)");
  const std::vector<float> base = render(env, "69@0:0.3", 0.5), half = render(vca, "69@0:0.3", 0.5);
  REQUIRE(base.size() == half.size());
  for (size_t i = 0; i < base.size(); i += 97) CHECK(half[i] == doctest::Approx(base[i] * 0.25f).epsilon(1e-6));
  fs::remove(env);
  fs::remove(vca);
}

// ---- TD.1: Mode Trigger --------------------------------------------------------------------------------------------

namespace {

// The expansion (Mode `mode`; voice context or not) as a subcircuit `e`, called by `root`.
std::string envWith(double mode, bool voiced, const std::string& root) {
  ExpandContext c;
  c.voice = voiced;
  const std::vector<double> settings{mode};
  c.settings = settings;
  auto e = expand(envelopeType(), c, "e");
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  return graph::print(e->patch) + "\n" + root;
}

// A global envelope whose gate is a one-sample pulse every 1 / hz seconds (the first at sample 0).
std::string pulsedRoot(double hz) {
  return "patch R {\n  out out : audio\n  env1 = e(1, rise(phasor(" + std::to_string(hz) + ") < 0.5))\n  out = env1\n}\n";
}

}  // namespace

TEST_CASE("TD.1 envelope Trigger: a one-sample gate plays attack → decay → release (the face's law); Gate releases at once") {
  const double a = 0.01, d = 0.05, sus = 0.5, r = 0.1;
  const std::vector<std::pair<std::string, float>> params = {{"env1__attack", static_cast<float>(a)}, {"env1__decay", static_cast<float>(d)},
                                                             {"env1__sustain", static_cast<float>(sus)}, {"env1__release", static_cast<float>(r)}};
  const fs::path trig = writeTemp("trig.pqp", envWith(1.0, false, pulsedRoot(1.0)));
  const fs::path gate = writeTemp("gate1.pqp", envWith(0.0, false, pulsedRoot(1.0)));
  for (const pqc::Backend b : {pqc::Backend::Interpreter, pqc::Backend::Jit}) {
    CAPTURE(compile::backendLabel(b));
    const std::vector<float> y = render(trig, "", 0.5, params, b, "R");
    const EnvSegmentLaw al = envAttackLaw(0.0), dl = envFallLaw(0.0), rl = envFallLaw(0.0);
    // Attack: linear 0 → 1 over a; the peak at a.
    CHECK(y[at(a / 2)] == doctest::Approx(envAttackLevel(al, 0.5)).epsilon(0.01));
    CHECK(y[at(a)] == doctest::Approx(1.0).epsilon(0.005));
    // Decay toward the sustain level as in Gate mode (held): half-way through the decay.
    CHECK(y[at(a + d / 2)] == doctest::Approx(envFallLevel(dl, 1.0, sus, 1.0 - sus, 0.5)).epsilon(0.01));
    // It arrives (−80 dB of the span) at a + d; the release starts there from the sustain level.
    const double rel0 = a + d;
    CHECK(y[at(rel0 + r / 2)] == doctest::Approx(envFallLevel(rl, sus, 0.0, 1.0, 0.5)).epsilon(0.03));
    CHECK(y[at(rel0 + r)] < 1e-3f * 1.2f);
    CHECK(y[at(0.45)] < 1e-5f);
    // Gate mode with the same one-sample gate: released after one sample, never above the attack's first steps.
    const std::vector<float> g = render(gate, "", 0.5, params, b, "R");
    CHECK(*std::max_element(g.begin(), g.end()) < 0.01f);
  }
  // Sustain 0: released at the decay's end; sustain 1: released at the attack's peak.
  {
    const std::vector<float> y = render(trig, "", 0.5, {{"env1__attack", 0.01f}, {"env1__decay", 0.05f}, {"env1__sustain", 0.0f}, {"env1__release", 0.1f}}, pqc::Backend::Interpreter, "R");
    CHECK(y[at(0.035)] == doctest::Approx(envFallLevel(envFallLaw(0.0), 1.0, 0.0, 1.0, 0.5)).epsilon(0.01));
    CHECK(y[at(0.07)] < 2e-4f);
  }
  {
    const std::vector<float> y = render(trig, "", 0.5, {{"env1__attack", 0.01f}, {"env1__decay", 0.05f}, {"env1__sustain", 1.0f}, {"env1__release", 0.1f}}, pqc::Backend::Interpreter, "R");
    CHECK(y[at(0.01 + 0.05)] == doctest::Approx(envFallLevel(envFallLaw(0.0), 1.0, 0.0, 1.0, 0.5)).epsilon(0.03));
  }
  fs::remove(trig);
  fs::remove(gate);
}

TEST_CASE("AQ.13 envelope Trigger: a slow decay above zero ends at its time (it droned for good); a retrigger inside it times anew") {
  // The decay's float level stops moving 6.2e-5 above a sustain of 0.6 while "arrived" wants 4e-5: with the default
  // knobs (0.4 s, 0.6), any slower decay and any higher rate the note never released.
  const fs::path trig = writeTemp("trigslow.pqp", envWith(1.0, false, pulsedRoot(0.05)));
  struct Case {
    double decay, sustain, rate;
  };
  for (const Case& c : {Case{0.4, 0.6, 48000.0}, Case{0.4, 0.6, 96000.0}, Case{0.4, 0.97, 48000.0}, Case{3.0, 0.6, 48000.0}}) {
    CAPTURE(c.decay);
    CAPTURE(c.sustain);
    CAPTURE(c.rate);
    const double a = 0.01, r = 0.1;
    const std::vector<float> y =
        render(trig, "", a + c.decay + 2 * r, {{"env1__attack", static_cast<float>(a)}, {"env1__decay", static_cast<float>(c.decay)},
                                               {"env1__sustain", static_cast<float>(c.sustain)}, {"env1__release", static_cast<float>(r)}},
               pqc::Backend::Jit, "R", c.rate);
    auto when = [&](double t) { return static_cast<size_t>(std::llround(t * c.rate)); };
    CHECK(y[when(a + c.decay * 0.98)] >= 0.999f * static_cast<float>(c.sustain));  // not released early
    CHECK(y[when(a + c.decay + r / 2)] == doctest::Approx(envFallLevel(envFallLaw(0.0), c.sustain, 0.0, 1.0, 0.5)).epsilon(0.03));
    CHECK(y[when(a + c.decay + 1.5 * r)] < 1e-3f);
  }
  fs::remove(trig);
  // Pulses 0.25 s apart, a decay of 0.4 s and an attack of one sample: each restarts the decay, so the level is never
  // released (below the sustain) while they come.
  const fs::path again = writeTemp("trigagain.pqp", envWith(1.0, false, pulsedRoot(4.0)));
  for (const pqc::Backend b : {pqc::Backend::Interpreter, pqc::Backend::Jit}) {
    CAPTURE(compile::backendLabel(b));
    const std::vector<float> y = render(again, "", 1.0, {{"env1__attack", 0.0f}, {"env1__decay", 0.4f}, {"env1__sustain", 0.6f}, {"env1__release", 0.02f}}, b, "R");
    CHECK(*std::min_element(y.begin() + 16, y.end()) >= 0.599f);
  }
  fs::remove(again);
}

TEST_CASE("TD.1 envelope Trigger: a Decay of 0 s releases from the sustain level, not from the peak") {
  const fs::path trig = writeTemp("trigz.pqp", envWith(1.0, false, pulsedRoot(1.0)));
  for (const pqc::Backend b : {pqc::Backend::Interpreter, pqc::Backend::Jit}) {
    CAPTURE(compile::backendLabel(b));
    const std::vector<float> y = render(trig, "", 0.3, {{"env1__attack", 0.0f}, {"env1__decay", 0.0f}, {"env1__sustain", 0.5f}, {"env1__release", 0.1f}}, b, "R");
    CHECK(y[0] == 1.0f);
    CHECK(y[1] == doctest::Approx(0.5).epsilon(1e-3));
    CHECK(y[at(0.05)] == doctest::Approx(envFallLevel(envFallLaw(0.0), 0.5, 0.0, 1.0, 0.5)).epsilon(0.03));
    CHECK(y[at(0.25)] < 1e-5f);
  }
  fs::remove(trig);
}

TEST_CASE("TD.1 envelope Trigger: a retrigger restarts the attack from the current level (no step); voices play one-shots") {
  // Pulses every 125 ms into a 1 s release: each retrigger lands mid-release and rises from there.
  const fs::path trig = writeTemp("trigr.pqp", envWith(1.0, false, pulsedRoot(8.0)));
  for (const pqc::Backend b : {pqc::Backend::Interpreter, pqc::Backend::Jit}) {
    CAPTURE(compile::backendLabel(b));
    const std::vector<float> y = render(trig, "", 0.6, {{"env1__attack", 0.02f}, {"env1__decay", 0.03f}, {"env1__sustain", 0.4f}, {"env1__release", 1.0f}}, b, "R");
    // No step larger than the shape's own: the attack's 1 / (a·sr), the decay's first (1 − sus)·ln(10⁴) / (d·sr).
    const float attackStep = 1.0f / (0.02f * 48000.0f);
    const float bound = std::max(attackStep, 0.6f * 9.2103404f / (0.03f * 48000.0f)) * 1.01f;
    float jump = 0.0f;
    for (size_t i = 1; i < y.size(); ++i) jump = std::max(jump, std::fabs(y[i] - y[i - 1]));
    CHECK(jump <= bound);
    // At each retrigger (125, 250, 375 ms: mid-release) the level rises from where it was by at most an attack step.
    for (const double t : {0.125, 0.25, 0.375}) {
      const size_t p = at(t);
      CAPTURE(t);
      CHECK(y[p - 1] > 0.1f);
      CHECK(y[p - 1] < 0.4f);
      CHECK(y[p + 1] > y[p - 1]);
      CHECK(y[p + 1] - y[p - 1] <= 2.0f * attackStep * 1.01f);
    }
  }
  fs::remove(trig);
  // In voices (the gate the voice's): a held note plays the one-shot and is silent while still held.
  const fs::path voiced = writeTemp("trigv.pqp", envWith(1.0, true, "patch R {\n  out out : audio voice mono\n  env1 = e()\n  out = env1\n}\n"));
  const std::vector<float> y = render(voiced, "60@0.05:0.6", 0.8, {{"env1__attack", 0.01f}, {"env1__decay", 0.05f}, {"env1__sustain", 0.5f}, {"env1__release", 0.1f}}, pqc::Backend::Interpreter, "R");
  CHECK(*std::max_element(y.begin(), y.end()) == doctest::Approx(1.0).epsilon(0.01));
  CHECK(y[at(0.05 + 0.01 + 0.05 + 0.25)] < 1e-4f);  // released at the decay's end, the note still held (until 0.65 s)
  fs::remove(voiced);
}
