// Live probes through the compiler (T4.5): pq/graph/inspect.h.

#include "pq/graph/inspect.h"

#include "pq/dsp/kernel.h"
#include "pq/graph/schedule.h"

namespace pq::graph {

std::vector<ProbePoint> probePoints(const Patch& optimised, std::span<const uint32_t> sources,
                                    std::span<const uint32_t> valueMap, std::span<const uint32_t> ids) {
  std::vector<ProbePoint> out(sources.size());
  for (size_t k = 0; k < sources.size(); ++k) {
    out[k].id = k < ids.size() ? ids[k] : static_cast<uint32_t>(k);
    const uint32_t src = sources[k];
    if (src == kNone || src >= valueMap.size()) continue;
    const uint32_t port = valueMap[src];
    if (port == kNone || port >= optimised.portCount() || optimised.nodeCount() == 0) continue;
    // The node whose port range holds `port`: ports are contiguous per node, in node order (binary search).
    NodeIndex lo = 0, hi = optimised.nodeCount();
    while (hi - lo > 1) {
      const NodeIndex mid = lo + (hi - lo) / 2;
      if (optimised.node(mid).firstPort <= port) lo = mid;
      else hi = mid;
    }
    const Node& nd = optimised.node(lo);
    const uint32_t first = nd.firstPort + nd.numInputs;
    if (port < first || port >= first + nd.numOutputs) continue;
    out[k].node = lo;
    out[k].output = static_cast<uint16_t>(port - first);
  }
  return out;
}

float opCostWeight(const Schedule& s, uint32_t op) noexcept {
  if (op >= s.ops.size()) return 1.0f;
  const Op& o = s.ops[op];
  switch (o.kind) {
    case OpKind::Broadcast: return 1.0f;
    case OpKind::Reduce: return 2.0f;
    case OpKind::Send: return 1.0f;
    case OpKind::Plugin: return 1.0f;  // VP.4: the slot's own share (the plugin's cost is its own)
    case OpKind::Kernel: break;
  }
  using dsp::Atom;
  switch (o.kernel) {
    case Atom::Div: case Atom::Sqrt: return 4.0f;
    case Atom::Mod: case Atom::Floor: case Atom::Frac: case Atom::Sign: case Atom::SqrtFast: case Atom::Gain:
    case Atom::GainAdd: return 2.0f;
    case Atom::ExpFast: case Atom::LogFast: case Atom::SinFast: case Atom::TanFast: case Atom::TanhFast:
    case Atom::DbToGainFast: case Atom::GainToDbFast: case Atom::CentsToHzFast: case Atom::HzToCentsFast:
    case Atom::SinePhase: case Atom::Shaper: return 8.0f;
    case Atom::PowFast: return 15.0f;
    case Atom::Atan2: return 8.0f;  // MX.2: 6 FMAs, a division, two blends (as fast_tan)
    case Atom::Exp: case Atom::Log: case Atom::Sin: case Atom::Tan: case Atom::Tanh: case Atom::DbToGain:
    case Atom::GainToDb: case Atom::CentsToHz: case Atom::HzToCents: case Atom::Pow: case Atom::TuningHz: return 20.0f;
    case Atom::Mux: case Atom::Demux: return static_cast<float>(o.numIn + o.numOut);
    case Atom::Schmitt: case Atom::Rise: case Atom::Fall: case Atom::Change: case Atom::SrFlipFlop:
    case Atom::DFlipFlop: case Atom::TFlipFlop: case Atom::Counter: case Atom::ClockDiv: case Atom::Pulse:
    case Atom::Timer: case Atom::Z1: case Atom::Z1Read: case Atom::Z1Write: case Atom::SampleHold: case Atom::Latch:
    case Atom::Phasor: return 3.0f;
    case Atom::Noise: return 4.0f;
    case Atom::VoiceTap: return 1.0f;      // one relaxed load unwatched
    case Atom::SignalTap: return 0.25f;    // TX.spectrum: one relaxed load per block unwatched
    case Atom::TraceTap: return 0.25f;     // MX.7a: the same
    case Atom::Curve: return 6.0f;         // GU.1: an expm1 / log1p (≈ 0.7 ns/sample per voice); linear: 1 (bench_atoms)
    case Atom::ParamRamp: return 0.001f;   // TX.smooth: a compare per block at rest (per sample only while a param moves)
    case Atom::WavetablePos: return 12.0f;  // TMM.1's read (≈ 2–3 ns/sample, a level gather + 6 points)
    case Atom::WavetableLive: return 40.0f;   // TMM.8: two reads per tap, the warp, the fold's sines
    case Atom::WavetableShape: return 40.0f;  // TMM.8: four antiderivative reads, the ADAA division
    case Atom::Svf: return 8.0f;              // EQ.1: one section at param rate (≈ 2 ns/sample); more stages cost more
    case Atom::NoiseStep: return 4.0f;        // NZ.1: a phase compare per frame; at audio rate the draw (= noise's)
    case Atom::Follow: return 4.0f;           // DY.1: a 5-cycle recursion per sample (≈ 1.3 ns, bench_atoms)
    case Atom::Window: return 4.0f;           // DY.1: max / min ≈ 2 compares per sample amortised, mean a double add
    case Atom::TruePeak: return 4.0f;         // DY.5: 38 vector ops per 8 samples (bench_atoms)
    case Atom::Transient: return 24.0f;       // TD.1: the stereo detector's recursion (bench transient_detector/stereo)
    case Atom::BandDynamics: return 14.0f;    // VS.11: ≈ 3.5 ns per stereo frame (build/drafts/vs11 speed)
    case Atom::SideBand: return 24.0f;        // SI.7: engaged; an estimate (4 SVF ticks in series, 2 beside them), off a copy (bench imager/side_band)
    case Atom::LevelGain: return 10.0f;       // MC.1: ≈ 2.5 ns per stereo frame (an estimate: bench multiband/level_gain)
    case Atom::Crossover: return 60.0f;       // MB.1: 3 bands 24 dB ≈ 15 ns/frame, 5 bands ≈ 2.5× (bench multiband/*)
    case Atom::DelayLinear: case Atom::DelayCubic: case Atom::DelayAllpass: case Atom::DelayReadLinear:
    case Atom::DelayWhole: case Atom::DelayReadWhole:
    case Atom::DelayReadCubic: case Atom::DelayReadAllpass: case Atom::DelayWrite: case Atom::SineHz:
    case Atom::DelayFade: case Atom::DelayReadFade:
    case Atom::Wavetable: case Atom::SampleReadLinear: case Atom::SampleReadCubic: case Atom::SamplePosLinear:
    case Atom::SamplePosCubic: return 10.0f;
    default: return 1.0f;
  }
}

}  // namespace pq::graph
