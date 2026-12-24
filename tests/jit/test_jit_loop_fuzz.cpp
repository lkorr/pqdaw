// Random feedback loops through live Wavetables, smoothed gains and curves: the JIT (with and without loop slices,
// codegen.cpp "Loop slices") and the interpreter give the same bits. Every patch is its seed, so a failure names it.
// PQ_FUZZ_FIRST / PQ_FUZZ_COUNT: other seeds; PQ_FUZZ_HASH=1 prints one hash per seed (to compare two
// builds); PQ_FUZZ_DUMP=<file>: the patch's text and the interpreter's samples; PQ_FUZZ_STALL=<block>: the first JIT
// render sleeps 0.6 s before that block (does the output depend on the wall clock?).
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../dsp/frame_table_fixtures.h"
#include "../engine/interp_harness.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/note_events.h"
#include "pq/engine/voices.h"
#include "pq/jit/compiler.h"

using namespace interp_test;
namespace jit = pq::jit;
namespace dsp = pq::dsp;

namespace {

using TablePtr = std::shared_ptr<const dsp::FrameTable>;

TablePtr table(std::vector<ftfix::Cycle> cycles) {
  dsp::FrameTableBuilder b;
  ftfix::SpecHolder s(std::move(cycles), 48000, 16);
  auto t = b.build(s.spec);
  REQUIRE(t.ok());
  return std::make_shared<const dsp::FrameTable>(std::move(t.value()));
}

struct Tables {
  TablePtr a = table({ftfix::basic(dsp::BasicCycle::Saw), ftfix::basic(dsp::BasicCycle::Square)});
  TablePtr b = table(ftfix::drawnFixture(4));
};
const Tables& tables() {
  static const Tables t;
  return t;
}

dsp::Curve curveForm(uint32_t k) {
  dsp::Curve c = dsp::curvePreset(k % 3 == 0 ? dsp::CurvePreset::Linear : dsp::CurvePreset::Exp0, k % 3 == 2 ? 0.0 : -0.8, 0.9, 3.0);
  if (k % 4 == 1) c.mode = dsp::CurveMode::Wrap;
  if (k % 4 == 2) {  // several segments: the kernel's call
    c = dsp::curvePreset(dsp::CurvePreset::Linear, -0.7, 0.8);
    c.preset = dsp::CurvePreset::Custom;
    c.segments = 6;
    for (uint32_t i = 0; i <= 6; ++i) c.points[i] = {i / 6.0, 0.5 + 0.45 * std::sin(i * 1.7)};
    for (uint32_t i = 0; i < 6; ++i) c.shapes[i] = {static_cast<dsp::CurveShape>(i % 5), -2.0 + 0.7 * i};
  }
  return c;
}

struct Slots {
  pq::EpochReclaimer rec{1};
  pq::EpochReclaimer::ReaderId reader{};
  dsp::FrameTableSlot wave{tables().a};
  dsp::CurveSlot curve;
  std::vector<const dsp::FrameTableSlot*> waves{nullptr, &wave};
  std::vector<const dsp::CurveSlot*> curves{nullptr, &curve};
  eng::Resources res;
  explicit Slots(uint32_t form) : curve(dsp::compileCurve(curveForm(form))) {
    reader = *rec.registerReader();
    res.frameTables = waves;
    res.curves = curves;
  }
  ~Slots() { rec.unregisterReader(reader); }
};

using Rng = std::mt19937;
uint32_t upTo(Rng& r, uint32_t n) { return static_cast<uint32_t>(r() % n); }
template <size_t N>
const char* one(Rng& r, const char* const (&x)[N]) {
  return x[r() % N];
}

// A patch: signals v0 … vn of which each reads earlier ones and z1 of any (later ones too: the feedback).
std::string patchText(Rng& r) {
  const uint32_t factor = 1u << upTo(r, 5);
  const uint32_t n = 3 + upTo(r, 7);
  const uint32_t waveAt = upTo(r, n), wave2 = upTo(r, 3) == 0 ? upTo(r, n) : waveAt;
  const bool corr = upTo(r, 6) != 0, around = upTo(r, 4) != 0;  // around: every z1 reads a Wavetable's output
  uint32_t self = 0;
  auto signal = [&]() -> std::string {
    const uint32_t k = upTo(r, 10);
    if (k < 5 || self == 0) {
      const std::string of = "v" + std::to_string(around ? (upTo(r, 2) ? waveAt : wave2) : upTo(r, n));
      return "z1(" + of + ")";
    }
    if (k < 9) return "v" + std::to_string(upTo(r, self));
    return one(r, {"p1", "0.37", "voice.velocity"});
  };
  static constexpr const char* kDepth[] = {"0", "p0", "p1", "0.15", "p2 * 0.5"};
  auto control = [&]() -> std::string {
    switch (upTo(r, 4)) {
      case 0: return one(r, kDepth);
      case 1: return signal() + " * " + one(r, {"0.3", "p1", "0.8", "1.7"});
      case 2: return "abs(" + signal() + ")";
      default: return upTo(r, 2) ? "0" : one(r, kDepth);
    }
  };
  std::string t = "patch FZ {\n  param p0 = 0.3 [0..1]\n  param p1 = 0.6 [0..1]\n  param p2 = 0 [-1..1]\n  out y : audio voice\n";
  if (factor > 1) t += "  oversample(" + std::to_string(factor) + ") {\n";
  std::string reset;
  if (const uint32_t k = upTo(r, 6); k < 2) {
    reset = signal() + " > 0.45";
    reset = k == 0 ? ", rise(" + reset + ")" : ", " + reset;
  }
  t += std::string("    ph = phasor(voice.hz * (1 + ") + signal() + " * " + one(r, {"0", "0.2", "0.7", "2.5"}) + ")" +
       reset + ")\n";
  for (self = 0; self < n; ++self) {
    std::string e;
    if (self == waveAt || self == wave2) {
      e = std::string("wavetable_live(") + one(r, {"ph", "ph", "ph * 2", "0 - ph"}) + ", " + control();
      for (int c = 0; c < 6; ++c) e += ", " + control();
      e += ", 1, " + std::to_string(upTo(r, 3)) + (corr ? ", 1)" : ", 0)");
    } else {
      const std::string a = signal(), b = signal();
      switch (upTo(r, 22)) {
        case 0: e = a + " + " + b; break;
        case 1: e = a + " * " + b; break;
        case 2: e = "tanh(" + a + " * 2 - " + b + ")"; break;
        case 3: e = "gain(" + a + ", " + one(r, {"p0", "p1", "p2", "0.5"}) + ", " + one(r, {"0.0005", "0.004", "0.02"}) + ")"; break;
        case 4: e = "gain_add(" + a + ", " + b + ", " + one(r, {"p0", "p1", "p2", "voice.velocity"}) + ", 0.002)"; break;
        case 5: e = "curve(" + a + ", " + one(r, {"0", "1"}) + ", 1)"; break;
        case 6: e = "select(" + a + " > " + b + ", " + b + ", 0.2)"; break;
        case 7: e = "clip(" + a + ", -0.6, " + "abs(" + b + "))"; break;
        case 8: e = "sin(" + a + " * 3)"; break;
        case 9: e = "exp(min(" + a + ", 1)) - 1"; break;
        case 10: e = "log(max(abs(" + a + "), 0.001)) * 0.1"; break;
        case 11: e = "pow(abs(" + a + ") + 0.01, 1.3)"; break;
        case 12: e = "frac(" + a + " * 1.7 + " + b + ") - 0.5"; break;
        case 13: e = "sine_hz(voice.hz * (0.5 + " + a + "))"; break;
        case 14: e = "sine(ph + " + a + " * 0.3)"; break;
        case 15: e = "atan2(" + a + ", " + b + " + 0.1) * 0.3"; break;
        case 16: e = "fast_tanh(" + a + ") - fast_sin(" + b + ")"; break;
        case 17: e = a + " / (abs(" + b + ") + 0.3)"; break;
        case 18: e = "floor(" + a + " * 8) / 8"; break;
        case 19: e = "sqrt(abs(" + a + ")) * sign(" + b + ")"; break;
        case 20: e = "cents_to_hz(" + a + " * 1200, 440) * 0.001"; break;
        default: e = "muladd(" + a + ", 0.5, " + b + ")"; break;
      }
      e = "clip(" + e + ", -4, 4)";
    }
    t += "    v" + std::to_string(self) + " = " + e + "\n";
  }
  t += "    y = (v" + std::to_string(waveAt) + " + v" + std::to_string(n - 1) + " * 0.3) * gate_to_real(voice.gate)\n";
  if (factor > 1) t += "  }\n";
  return t + "}\n";
}

jit::Compiler& compiler(int k) {  // (PQ_JIT_LOOP_SLICES is not in the cache's key: one compiler per setting)
  static std::unique_ptr<jit::Compiler> c[2];
  if (!c[k]) {
    auto r = jit::Compiler::create();
    REQUIRE(r.ok());
    c[k] = std::move(r.value());
  }
  return *c[k];
}

struct Tally {
  uint32_t patches = 0, sliced = 0, notFinite = 0, silent = 0;
};

uint32_t fromEnv(const char* name, uint32_t otherwise) {
  const char* e = std::getenv(name);
  return e != nullptr && *e != '\0' ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : otherwise;
}

// What a render did in each block, for the message of a failure (`ms`: wall time since its first block).
struct BlockNote {
  size_t at = 0;
  uint32_t frames = 0;
  double ms = 0.0;
  std::string what;
};
using Notes = std::vector<BlockNote>;

// The first difference at sample `at`: its size, the values around it, its block and what was published up to it.
std::string describe(const std::vector<float>& want, const std::vector<float>& got, size_t at, const Notes& a, const Notes& b) {
  if (at >= want.size()) return {};
  char line[200];
  double peak = 0.0, worst = 0.0;
  size_t worstAt = at;
  for (size_t i = 0; i < want.size(); ++i) {
    peak = std::max(peak, std::fabs(static_cast<double>(want[i])));
    if (const double d = std::fabs(static_cast<double>(got[i]) - want[i]); d > worst) worst = d, worstAt = i;
  }
  const auto db = [](double x) { return 20.0 * std::log10(std::max(x, 1e-30)); };
  std::snprintf(line, sizeof line, "\n  first difference %.1f dBFS, largest %.1f dBFS at %zu, peak of the render %.1f dBFS\n",
                db(std::fabs(static_cast<double>(got[at]) - want[at])), db(worst), worstAt, db(peak));
  std::string s = line;
  for (size_t i = at < 4 ? 0 : at - 4; i < std::min(at + 8, want.size()); ++i) {
    std::snprintf(line, sizeof line, "  %zu: interpreter %.9g, JIT %.9g\n", i, static_cast<double>(want[i]), static_cast<double>(got[i]));
    s += line;
  }
  for (size_t k = 0; k < a.size() && a[k].at <= at; ++k) {
    const bool here = at < a[k].at + a[k].frames;
    if (!here && a[k].what.find("publish") == std::string::npos) continue;
    std::snprintf(line, sizeof line, "  block %zu: samples %zu + %u, %.1f ms into the interpreter's render, %.1f ms into the JIT's:", k,
                  a[k].at, a[k].frames, a[k].ms, b[k].ms);
    s += line + (a[k].what.empty() ? std::string(" nothing") : a[k].what) + (here ? "  <- the difference\n" : "\n");
  }
  return s;
}

// The patch of `seed` on backend 0 (interpreter), 1 (JIT), 2 (JIT, frame by frame): notes that start, stop, are stolen
// and move between groups, params that jump, tables and curves published, blocks of any length.
std::vector<float> render(const Compiled& c, uint32_t seed, int backend, [[maybe_unused]] Tally& tally, Notes& notes) {
  Rng r(seed * 7919u + 13u);
  constexpr uint32_t kGroups = 3;
  Slots slots(seed);
  pq::Result<std::unique_ptr<eng::ProgramImage>> img = [&]() -> pq::Result<std::unique_ptr<eng::ProgramImage>> {
    if (backend == 0) {
      eng::InterpretOptions io;
      io.maxBlockFrames = 64;
      io.maxVoiceGroups = kGroups;
      io.resources = &slots.res;
      return eng::buildInterpreted(c.sched, io);
    }
    _putenv_s("PQ_JIT_LOOP_SLICES", backend == 2 ? "0" : "");
    jit::CompileOptions o;
    o.maxBlockFrames = 64;
    o.maxVoiceGroups = kGroups;
    o.resources = &slots.res;
    jit::CompileStats st;
    auto made = compiler(backend - 1).compile(c.sched, o, &st);
    _putenv_s("PQ_JIT_LOOP_SLICES", "");
#ifndef PQ_FUZZ_OLD
    if (backend == 1) tally.sliced += st.slicedLoops != 0 ? 1u : 0u;
#endif
    return made;
  }();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  eng::VoiceEngine ve;
  eng::VoiceConfig cfg;
  cfg.maxVoices = seed % 3 == 0 ? 1 : seed % 3 == 1 ? 6 : 16;
  REQUIRE(ve.prepare(img->get(), cfg).ok());
  eng::EventBuffer buf(64);
  std::vector<float> out;
  float params[3] = {0.3f, 0.6f, 0.0f};
  uint32_t id = 0;
  int64_t time = 0;
  notes.clear();
  const uint32_t stall = backend == 1 ? fromEnv("PQ_FUZZ_STALL", ~0u) : ~0u;
  const auto begin = std::chrono::steady_clock::now();
  for (uint32_t b = 0; b < 70; ++b) {
    if (b == stall) std::this_thread::sleep_for(std::chrono::milliseconds(600));
    BlockNote note;
    note.at = out.size();
    note.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    buf.clear();
    const uint32_t frames = upTo(r, 3) != 0 ? 64 : 1 + upTo(r, 64);
    uint32_t at = 0;
    auto start = [&] {
      const float hz = 40.0f * std::pow(2.0f, static_cast<float>(upTo(r, 700)) / 100.0f);
      buf.push(eng::noteOn(at, ++id, hz, 0.2f + 0.1f * static_cast<float>(upTo(r, 8))));
      note.what += " on@" + std::to_string(at);
    };
    if (b == 0) start();
    if (b > 12 && upTo(r, 5) == 0) {
      for (uint32_t k = 1 + upTo(r, 6); k != 0; --k) {
        at = std::min(at + upTo(r, 9), frames - 1);
        start();
      }
    }
    if (upTo(r, 6) == 0 && id > 1) {
      for (uint32_t k = 1 + upTo(r, 5); k != 0; --k) {
        at = std::min(at + upTo(r, 9), frames - 1);
        buf.push(eng::noteOff(at, 1 + upTo(r, id)));
        note.what += " off@" + std::to_string(at);
      }
    }
    if (upTo(r, 9) == 0) params[upTo(r, 3)] = static_cast<float>(upTo(r, 3)) * 0.45f;
    if (upTo(r, 12) == 0) {
      const bool a = upTo(r, 2) != 0;
      // (The song's own clock: how long an old table stays is wall time, and a render held up for half a second lost the
      // one it was still fading from.)
      slots.wave.publish(a ? tables().a : tables().b, slots.rec,
                         std::chrono::steady_clock::time_point(std::chrono::microseconds(time * 1000000 / 48000)));
      note.what += a ? " publish table a" : " publish table b";
    }
    if (upTo(r, 15) == 0) {
      slots.curve.publish(*std::make_unique<dsp::CurveData>(dsp::compileCurve(curveForm(upTo(r, 12)))), slots.rec);
      note.what += " publish curve";
    }
    note.frames = frames;
    notes.push_back(std::move(note));
    eng::ProcessContext ctx;
    ctx.frames = frames;
    ctx.sampleRate = 48000.0;
    ctx.sampleTime = time;
    ctx.events = &buf.list();
    ctx.params = params;
    {
      pq::DenormalGuard dg;
      ve.process(ctx);
    }
    slots.rec.quiescent(slots.reader);
    slots.rec.collect();
    out.insert(out.end(), ve.mix(0), ve.mix(0) + frames);
    time += frames;
  }
  return out;
}

// Freed table entries, kept until the end and made unusable: rows of NaN, a chain that never ends, no generation.
std::vector<dsp::FrameTableSlot::Entry*> gFreed;
std::vector<float> gNan;
void poisonEntry(void* p) noexcept {
  auto* e = static_cast<dsp::FrameTableSlot::Entry*>(p);
  e->view.data = gNan.data();
  e->prev.store(e);
  e->generation = ~uint64_t{0};
  gFreed.push_back(e);
}

// One note over table a; b published at block 4, a again at block 10, 384 frames into the fade of 1200: `later` after b.
std::vector<float> renderSwaps(const Compiled& c, int backend, std::chrono::milliseconds later, size_t& freed) {
  for (const TablePtr& t : {tables().a, tables().b})
    gNan.resize(std::max(gNan.size(), static_cast<size_t>(t->view().frames) * t->view().frameStride + 8), std::numeric_limits<float>::quiet_NaN());
  std::vector<float> out;
  {
    Slots slots(0);
    slots.wave.setEntryDeleter(&poisonEntry);
    pq::Result<std::unique_ptr<eng::ProgramImage>> img = [&]() -> pq::Result<std::unique_ptr<eng::ProgramImage>> {
      if (backend == 0) {
        eng::InterpretOptions io;
        io.maxBlockFrames = 64;
        io.maxVoiceGroups = 1;
        io.resources = &slots.res;
        return eng::buildInterpreted(c.sched, io);
      }
      jit::CompileOptions o;
      o.maxBlockFrames = 64;
      o.maxVoiceGroups = 1;
      o.resources = &slots.res;
      _putenv_s("PQ_JIT_LOOP_SLICES", backend == 2 ? "0" : "");
      auto made = compiler(backend - 1).compile(c.sched, o);
      _putenv_s("PQ_JIT_LOOP_SLICES", "");
      return made;
    }();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    eng::VoiceEngine ve;
    eng::VoiceConfig cfg;
    cfg.maxVoices = 1;
    REQUIRE(ve.prepare(img->get(), cfg).ok());
    eng::EventBuffer buf(4);
    const float params[1] = {0.0f};
    const std::chrono::steady_clock::time_point start{std::chrono::seconds(1)};
    for (uint32_t b = 0; b < 60; ++b) {
      buf.clear();
      if (b == 0) buf.push(eng::noteOn(0, 1, 440.0f, 0.8f));
      if (b == 4) slots.wave.publish(tables().b, slots.rec, start);
      if (b == 10) slots.wave.publish(tables().a, slots.rec, start + later);
      eng::ProcessContext ctx;
      ctx.frames = 64;
      ctx.sampleRate = 48000.0;
      ctx.sampleTime = static_cast<int64_t>(b) * 64;
      ctx.events = &buf.list();
      ctx.params = params;
      {
        pq::DenormalGuard dg;
        ve.process(ctx);
      }
      slots.rec.quiescent(slots.reader);
      slots.rec.collect();
      out.insert(out.end(), ve.mix(0), ve.mix(0) + 64);
    }
    freed = gFreed.size();
  }
  for (dsp::FrameTableSlot::Entry* e : gFreed) delete e;
  gFreed.clear();
  return out;
}

}  // namespace

TEST_CASE("jit: a table that expires while it still fades out is dropped, never read again; the JIT == the interpreter") {
  for (const char* hz : {"voice.hz * (1 + z1(v0) * 0.2)", "voice.hz"}) {  // in a feedback loop (a frame a call), and by the block
    CAPTURE(hz);
    const Compiled c = compileText(std::string("patch FE {\n  out y : audio voice\n    ph = phasor(") + hz +
                                   ")\n    v0 = wavetable_live(ph, 0.3, 0.4, 0, 0, 0, 0, 0, 1, 0, 1)\n"
                                   "    y = v0 * gate_to_real(voice.gate)\n}\n");
    size_t freed = 0;
    const std::vector<float> kept = renderSwaps(c, 0, std::chrono::milliseconds(8), freed);
    CHECK(freed == 0);
    const std::vector<float> want = renderSwaps(c, 0, std::chrono::milliseconds(1000), freed);
    CHECK(freed == 1);
    CHECK(std::all_of(want.begin(), want.end(), [](float v) { return std::isfinite(v); }));
    CHECK(std::memcmp(want.data(), kept.data(), 640 * sizeof(float)) == 0);
    CHECK(std::memcmp(want.data(), kept.data(), want.size() * sizeof(float)) != 0);  // (it was still fading)
    for (int backend = 1; backend < 3; ++backend) {
      CAPTURE(backend);
      const std::vector<float> got = renderSwaps(c, backend, std::chrono::milliseconds(1000), freed);
      CHECK(freed == 1);
      REQUIRE(got.size() == want.size());
      CHECK(std::memcmp(want.data(), got.data(), want.size() * sizeof(float)) == 0);
    }
  }
}

TEST_CASE("jit: random feedback loops through live Wavetables, gains and curves == the interpreter" * doctest::test_suite("slow")) {
  const uint32_t first = fromEnv("PQ_FUZZ_FIRST", 1), count = fromEnv("PQ_FUZZ_COUNT", 60);
  const bool hash = fromEnv("PQ_FUZZ_HASH", 0) != 0;
  Tally tally;
  for (uint32_t seed = first; seed < first + count; ++seed) {
    CAPTURE(seed);
    Rng r(seed);
    const std::string text = patchText(r);
    CAPTURE(text);
    const Compiled c = compileText(text);
    Notes wantNotes, gotNotes;
    const std::vector<float> want = render(c, seed, 0, tally, wantNotes);
    ++tally.patches;
    double peak = 0.0;
    bool finite = true;
    for (const float v : want) {
      finite = finite && std::isfinite(v);
      peak = std::max(peak, std::fabs(static_cast<double>(v)));
    }
    tally.notFinite += finite ? 0u : 1u;
    tally.silent += peak < 1e-4 ? 1u : 0u;
#ifdef PQ_FUZZ_OLD
    constexpr int kBackends = 2;
#else
    constexpr int kBackends = 3;
#endif
    for (int backend = 1; backend < kBackends; ++backend) {
      CAPTURE(backend);
      const std::vector<float> got = render(c, seed, backend, tally, gotNotes);
      REQUIRE(got.size() == want.size());
      size_t at = 0;  // the first difference (a NaN is a NaN)
      while (at < want.size() && (std::memcmp(&want[at], &got[at], sizeof(float)) == 0 || (std::isnan(want[at]) && std::isnan(got[at])))) ++at;
      CAPTURE(at);
      const std::string how = describe(want, got, at, wantNotes, gotNotes);
      CAPTURE(how);
      CHECK(at == want.size());
    }
    if (const char* to = std::getenv("PQ_FUZZ_DUMP"); to != nullptr && *to != '\0') {
      std::printf("%s\n", text.c_str());
      if (FILE* f = std::fopen(to, "wb")) {
        std::fwrite(want.data(), sizeof(float), want.size(), f);
        std::fclose(f);
      }
    }
    if (hash) {
      uint64_t h = 1469598103934665603ull;
      for (const float v : want) {
        uint32_t u = 0;
        std::memcpy(&u, &v, 4);
        h = (h ^ (std::isnan(v) ? 0x7FC00000u : u)) * 1099511628211ull;
      }
      std::printf("H %u %016llx\n", seed, static_cast<unsigned long long>(h));
    }
  }
  MESSAGE(tally.patches << " patches, " << tally.sliced << " with slices, " << tally.notFinite << " not finite, " << tally.silent << " silent");
  CHECK(tally.silent * 4 < tally.patches);
#ifndef PQ_FUZZ_OLD
  CHECK(tally.sliced * 4 > tally.patches);
#endif
}
