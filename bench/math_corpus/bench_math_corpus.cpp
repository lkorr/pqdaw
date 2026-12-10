// MO.1 (docs/plans/MO.md): the Math corpus (math_corpus.h) — every program, every regime, at 1, 8 and 16 voices:
// ns per frame per voice of the Math program on the interpreter and the JIT against its C++ twin, block 64, 48 kHz.
// 1 voice is the global form (an effect on a track: `in x : audio`); 8 / 16 voices the voice form (`in x : audio voice`,
// one or two voice groups). The gap = JIT / twin. bench/RESULTS.md "MO" holds the table.
//   pq_bench_math_corpus [filter]   only rows whose "name/regime/vN" contains filter
// PQ_JIT_DUMP=<prefix> dumps each compiled image's IR and assembly (pq/jit/compiler.h).
#include <cstdio>
#include <cstdlib>
#include <string>

#include "math_corpus.h"
#include "pq/core/denormal_guard.h"
#include "pq/engine/interpreter.h"
#include "pq/jit/compiler.h"
#include "pq_bench.h"

using namespace pq;

namespace {

jit::Compiler& compiler() {
  static std::unique_ptr<jit::Compiler> c;  // lint-static-ok: bench main thread
  if (!c) {
    auto r = jit::Compiler::create({});
    if (!r) std::exit(6);
    c = std::move(r.value());
  }
  return *c;
}

constexpr uint32_t kCycle = 16;

struct Row {
  double interp = 0, jit = 0, twin = 0, compileMs = 0;
  size_t ops = 0;
};

Row run(const mo::Program& p, mo::Regime r, uint32_t voices) {
  Row row;
  const bool voice = voices != 0;
  const graph::Schedule s = mo::scheduleOf(mo::patchText(p, r, voice));
  row.ops = s.ops.size();
  const uint32_t groups = voice ? (voices + 7) / 8 : 1;
  engine::InterpretOptions eo;
  eo.maxBlockFrames = mo::kBlock;
  eo.maxVoiceGroups = groups;
  auto interp = engine::buildInterpreted(s, eo);
  if (!interp) std::exit(5);
  jit::CompileOptions jo;
  jo.maxBlockFrames = mo::kBlock;
  jo.maxVoiceGroups = groups;
  jit::CompileStats cs;
  auto img = compiler().compile(s, jo, &cs);
  if (!img) {
    std::fprintf(stderr, "%s: %s\n", p.name.c_str(), img.error().message.c_str());
    std::exit(7);
  }
  row.compileMs = cs.totalMs;
  const double per = static_cast<double>(mo::kBlock) * (voice ? voices : 1);
  DenormalGuard dg;
  {
    mo::Feed f(p, r, voices, kCycle);
    row.interp = bench::measure([&] { f.run(**interp, nullptr); }, 1).medianNs / per;
  }
  {
    mo::Feed f(p, r, voices, kCycle);
    row.jit = bench::measure([&] { f.run(**img, nullptr); }, 1).medianNs / per;
  }
  {
    mo::Feed f(p, r, voices, kCycle);
    auto twin = p.twin(voices, r, p.moving);
    row.twin = bench::measure([&] { f.run(*twin, nullptr); }, 1).medianNs / per;
  }
  return row;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string filter = argc > 1 ? argv[1] : "";
  std::printf("MO.1 Math corpus: ns / frame / voice, block %u, 48 kHz, %s preset, JIT target %s\n", mo::kBlock, bench::presetName(),
              compiler().hostCpu().c_str());
  std::printf("%-16s %-6s %3s %9s %9s %9s %7s %6s %9s\n", "program", "regime", "v", "interp", "jit", "twin", "jit/twin", "ops",
              "compile");
  for (const mo::Program& p : mo::corpus())
    for (const mo::Regime r : {mo::Regime::Const, mo::Regime::Moving, mo::Regime::Audio})
      for (const uint32_t v : {0u, 8u, 16u}) {
        const std::string key = p.name + "/" + mo::regimeName(r) + "/v" + std::to_string(v ? v : 1);
        if (!filter.empty() && key.find(filter) == std::string::npos) continue;
        const Row row = run(p, r, v);
        std::printf("%-16s %-6s %3u %9.3f %9.3f %9.3f %7.2fx %6zu %7.1fms\n", p.name.c_str(), mo::regimeName(r), v ? v : 1, row.interp,
                    row.jit, row.twin, row.jit / row.twin, row.ops, row.compileMs);
        std::fflush(stdout);
      }
  return 0;
}
