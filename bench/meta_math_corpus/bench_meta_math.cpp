// JF.1: meta modules of Math modules vs the stock blocks they re-implement (meta_math_corpus.h), through the playback
// path. Per pair, regime and voice count three rigs — none (the instrument alone), stock, meta — measured in
// INTERLEAVED rounds (the machine is shared: each round times every rig back to back, the minimum per rig is kept), so
// load drifts hit all three alike. Cost = rig − none, ns per frame (all voices). Prints the gap table rows:
//   JF <pair> <regime> v<voices>  stock <ns>  meta <ns>  ratio <meta / stock>  (modules, compile ms)
// --filter REGEX on "<pair>/<regime>/v<voices>"; PQ_JF_ROUNDS (default 15), PQ_JF_BLOCKS per round (default 150).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <regex>
#include <string>

#include "meta_math_corpus.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"

using namespace pq;
using namespace pq::jf;

namespace {

// PQ_BENCH_DUMP=1: every unit schedule compiled, printed (regions, ops with their operands).
Result<std::unique_ptr<engine::ProgramImage>> dumping(void*, const graph::Schedule& s, uint32_t maxBlockFrames, uint32_t maxVoiceGroups,
                                                      const engine::Resources* resources) {
  static const engine::UnitBackend inner = compile::jitUnitBackend(false);  // lint-static-ok: a bench
  auto operand = [](const graph::Operand& o) {
    const char k = o.kind == graph::Operand::Kind::Buffer ? 'b' : o.kind == graph::Operand::Kind::Param ? 'p' :
                   o.kind == graph::Operand::Kind::Const ? 'c' : o.kind == graph::Operand::Kind::External ? 'x' : '-';
    return std::string(1, k) + std::to_string(o.index);
  };
  std::string out = "SCHEDULE: " + std::to_string(s.ops.size()) + " ops\n";
  for (const graph::Region& r : s.regions) {
    char head[160];
    std::snprintf(head, sizeof head, "  region stage %u %s %s sub %u: %u ops\n", r.stage,
                  r.kind == graph::RegionKind::Control ? "CONTROL" : r.kind == graph::RegionKind::Block ? "BLOCK" : "LOOP",
                  r.poly == graph::Poly::Voice ? "voice" : "global", r.subBlock, r.numOps);
    out += head;
    for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i) {
      const graph::Op& op = s.ops[i];
      out += "    ";
      out += op.kind == graph::OpKind::Kernel ? dsp::kernelInfo(op.kernel).name : "<other>";
      out += " (";
      for (uint32_t j = 0; j < op.numIn; ++j) out += (j ? " " : "") + operand(s.operands[op.firstOperand + j]);
      out += ") -> (";
      for (uint32_t j = 0; j < op.numOut; ++j) out += (j ? " " : "") + operand(s.operands[op.firstOperand + op.numIn + j]);
      out += ")\n";
    }
  }
  std::fputs(out.c_str(), stdout);
  return inner.fn(inner.user, s, maxBlockFrames, maxVoiceGroups, resources);
}

int envInt(const char* name, int fallback) {
  const char* e = std::getenv(name);
  return e != nullptr && *e != 0 ? std::atoi(e) : fallback;
}

void warm(Rig& r) {
  for (int i = 0; i < 400000 && !r.jitReady(); ++i) r.run();
  for (int i = 0; i < 300; ++i) r.run();
}

}  // namespace

int main(int argc, char** argv) {
  DenormalGuard dg;
  std::string filter = ".*";
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string(argv[i]) == "--filter") filter = argv[i + 1];
  const std::regex re(filter);
  if (envInt("PQ_BENCH_DUMP", 0) != 0) setBackend(engine::UnitBackend{&dumping, nullptr, nullptr});
  const int rounds = envInt("PQ_JF_ROUNDS", 15), blocks = envInt("PQ_JF_BLOCKS", 150);
  std::printf("JF.1 meta-of-Math vs stock, ns / frame (all voices; cost = rig - instrument alone), min of %d interleaved rounds of %d blocks\n",
              rounds, blocks);
  for (const Pair& p : corpus())
    for (const Regime reg : p.regimes)
      for (const uint32_t voices : {1u, 8u, 16u}) {
        const std::string name = p.name + "/" + regimeName(reg) + "/v" + std::to_string(voices);
        if (!std::regex_search(name, re)) continue;
        Rig none(p, Side::None, reg, voices), stock(p, Side::Stock, reg, voices);
        const auto t0 = std::chrono::steady_clock::now();
        Rig meta(p, Side::Meta, reg, voices);
        warm(meta);
        const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        warm(none);
        warm(stock);
        Rig* rigs[3] = {&none, &stock, &meta};
        double best[3] = {1e30, 1e30, 1e30};
        for (int round = 0; round < rounds; ++round)
          for (int k = 0; k < 3; ++k) {
            double ns = 0.0;  // the audio only: a Moving rig's knob edit (the UI thread's work) is not timed
            for (int b = 0; b < blocks; ++b) {
              rigs[k]->move();
              const auto a = std::chrono::steady_clock::now();
              rigs[k]->process();
              ns += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - a).count();
            }
            best[k] = std::min(best[k], ns / (static_cast<double>(blocks) * kBlock));
          }
        const double s = best[1] - best[0], m = best[2] - best[0];
        std::printf("JF %-10s %-6s v%-2u  none %7.2f  stock %7.2f  meta %7.2f  ratio %5.2f  (%u modules, build+warm %.0f ms%s)\n",
                    p.name.c_str(), regimeName(reg), voices, best[0], s, m, s > 0.05 ? m / s : 0.0, meta.modules(), buildMs,
                    meta.jitErrors() + stock.jitErrors() != 0 ? ", JIT ERRORS" : "");
        std::fflush(stdout);
      }
  return 0;
}
