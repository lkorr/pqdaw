// TMM.8: the Wavetable's live path and Shape mode (pq/dsp/wave_live.h), 48 kHz, 64-frame blocks, 8 voices (L8), through
// findKernel as the interpreter calls them; ns per BASE-rate frame of 8 voices (divide by 8 for one voice):
//   wavelive/region os N (pw + sync + fold)  the whole live region at ×N: the phase up (oversample_phase), wavetable_live
//                                            at N·64 frames (Pulse width, warp / sync / fold modulated per sample,
//                                            corrections on), oversample_down — what a modulated Wavetable pays
//   wavelive/atom os 4 (bend only, no corr)  the phase up and the kernel at ×4 frames (no decimation): warp modulated,
//                                            no sync, no corrections
//   wavelive/atom os 4 (fold only)           the same with fold modulated (two sines per sample)
//   wavelive/atom os 8 (fold 1)              bug-wavetable: fold held at 1 (the knob's top) at ×8 (auto for fold)
//   wavelive/region os 16 (ticket CP.2, k of 8) CP.2: the 12-16_16-37-20 Basic Synth's Wavetable (Bend 0.88 and bias 0.41
//                                            held, pd and fold per sample, corrections on, its auto ×16) with k of the
//                                            group's 8 lanes occupied (KernelArgs::laneMask: k ≤ 6 runs per lane)
//   wavelive/region os 16 (ticket CP.2, 1 of 8, per frame) CP.3 (ticket 2026-12-17_23-52-58): the same region entered
//                                            once per BASE frame (os frames a call), as a feedback loop through the
//                                            region runs it — the per-call cost of the three kernels; "per region
//                                            frame": the live kernel one ×16 frame a call (a loop run inside the region)
//   wavelive/shape region os 2 (ADAA)        Shape mode's region at ×2: oversample_up, wavetable_shape, oversample_down
//   wavelive/shape atom (ADAA)               wavetable_shape alone at the base rate
//   wavelive/shaper atom (plain, no ADAA)    the plain `shaper` atom at the base rate (a 1025-point curve), for scale
#include <cmath>
#include <memory>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/dsp/tables.h"
#include "pq_bench.h"

namespace {

constexpr uint32_t kFrames = 64;
constexpr double kRate = 48000.0;
using pq::dsp::Atom;

std::shared_ptr<const pq::dsp::FrameTable> table(bool antiderivative) {
  pq::dsp::FrameTableBuilder b;
  const auto saw = pq::dsp::basicCycle(pq::dsp::BasicCycle::Saw);
  const auto sq = pq::dsp::basicCycle(pq::dsp::BasicCycle::Square);
  const pq::dsp::Keyframe keys[] = {{0.0f, saw.span()}, {1.0f, sq.span()}};
  pq::dsp::FrameTableSpec spec;
  spec.keyframes = keys;
  spec.sampleRate = kRate;
  spec.antiderivative = antiderivative;
  return std::make_shared<const pq::dsp::FrameTable>(b.build(spec).value());
}

struct Kernel {
  Atom atom;
  pq::AlignedBuffer<float> state;
  pq::dsp::KernelFn fn;
  Kernel(Atom a, uint32_t mask, double sr)
      : atom(a), state(std::max<size_t>(pq::dsp::kernelInfo(a).stateSize / 4, 8)), fn(pq::dsp::findKernel(a, 8, mask)) {
    pq::dsp::StateInit si;
    si.lanes = 8;
    si.sampleRate = sr;
    pq::dsp::initState(a, state.data(), si);
  }
};

}  // namespace

void addWaveLiveBenches(pq::bench::Runner& runner) {
  static pq::dsp::FrameTableSlot* phaseSlot = new pq::dsp::FrameTableSlot(table(false));
  static pq::dsp::FrameTableSlot* shapeSlot = new pq::dsp::FrameTableSlot(table(true));
  // Base-rate inputs, a ring of 16 blocks: 8 voices 10 % apart from 220 Hz, a modulator per voice.
  constexpr uint32_t kBlocks = 16;
  auto phases = [] {
    std::vector<float> ph(kBlocks * kFrames * 8);
    double acc[8] = {};
    for (uint32_t n = 0; n < kBlocks * kFrames; ++n)
      for (uint32_t l = 0; l < 8; ++l) {
        acc[l] += 220.0 * (1.0 + 0.1 * l) / kRate;
        acc[l] -= std::floor(acc[l]);
        ph[n * 8 + l] = static_cast<float>(acc[l]);
      }
    return ph;
  };
  auto region = [phases](uint32_t os, int what, uint32_t laneMask = 0xFFu, bool perFrame = false, bool oneByOne = false) {
    return [os, what, laneMask, phases, perFrame, oneByOne](pq::bench::Context& c) {
      const std::vector<float> ph = phases();
      const uint32_t m = kFrames * os;
      // Controls at the oversampled rate (per sample, per voice).
      pq::AlignedBuffer<float> w(m * 8), f(m * 8), s(m * 8), up(m * 8), y(m * 8), out(kFrames * 8);
      pq::AlignedBuffer<float> pd(m * 8), dr(m * 8), bi(m * 8);  // WT.3 (what 4)
      for (uint32_t i = 0; i < m; ++i)
        for (uint32_t l = 0; l < 8; ++l) {
          const double t = static_cast<double>(i) / os / kRate;
          w[i * 8 + l] = static_cast<float>(std::sin(2.0 * 3.14159265 * 2000.0 * t + l));
          f[i * 8 + l] = static_cast<float>(what == 3 ? 1.0 : what == 2 ? 0.5 + 0.5 * std::sin(2.0 * 3.14159265 * 1500.0 * t + l) : 0.2);
          s[i * 8 + l] = static_cast<float>(0.3 + 0.3 * std::sin(2.0 * 3.14159265 * 900.0 * t + l));
          pd[i * 8 + l] = static_cast<float>(0.6 * std::sin(2.0 * 3.14159265 * 700.0 * t + l));
          dr[i * 8 + l] = static_cast<float>(0.3 + 0.2 * std::sin(2.0 * 3.14159265 * 1100.0 * t + l));
          bi[i * 8 + l] = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265 * 500.0 * t + l));
        }
      alignas(32) float factor[8], zero[8] = {}, modeV[8], corrV[8], pos[8], warpT[8], biasT[8];
      for (uint32_t l = 0; l < 8; ++l) {
        factor[l] = static_cast<float>(os);
        modeV[l] = what == 0 ? 2.0f : 0.0f;  // Pulse width; Bend
        corrV[l] = what == 0 || what == 5 ? 1.0f : 0.0f;
        pos[l] = 0.13f + 0.097f * l;
        warpT[l] = 0.88f;  // CP.2 (what 5): the ticket's held warp and bias
        biasT[l] = 0.41f;
      }
      Kernel phUp(Atom::OversamplePhase, 2u, kRate), down(Atom::OversampleDown, 2u, kRate);
      // what 0: warp + sync + fold per sample (Spl mask: position, mode, corr); 1: warp only; 2: fold only; 3: fold at 1;
      // WT.3, 4: pd + fold + drive + bias per sample. pd / drive / bias are a Spl 0 (off) except in 4.
      // (Kernel inputs: phase, position, warp, fold, sync, pd, drive, bias, mode, corr.)
      // CP.2, 5: the ticket's Wavetable (warp, sync, drive, bias Spl; fold, pd per sample).
      const uint32_t mask = what == 5 ? (1u << 1) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9)
                                      : (1u << 1) | (1u << 8) | (1u << 9) | (what == 1 ? (1u << 3) | (1u << 4) : 0u) |
                                            (what >= 2 ? (1u << 2) | (1u << 4) : 0u) |
                                            (what == 4 ? 0u : (1u << 5) | (1u << 6) | (1u << 7));
      Kernel live(Atom::WavetableLive, mask, kRate * os);
      const bool full = what == 0 || what == 5;
      uint32_t blk = 0;
      // CP.3: one base frame per call (the region's inputs and outputs at that frame's offset).
      auto frame = [&](const float* p, uint32_t at) {
        const size_t o = static_cast<size_t>(at) * os * 8;
        const float* ui[2] = {p + static_cast<size_t>(at) * 8, factor};
        float* uo[1] = {up.data() + o};
        phUp.fn(pq::dsp::KernelArgs{ui, uo, phUp.state.data(), nullptr, os, 2, 1, 2u});
        const float* li[10] = {up.data() + o, pos, warpT, f.data() + o, zero, pd.data() + o, zero, biasT, modeV, corrV};
        float* lo[1] = {y.data() + o};
        if (oneByOne) {  // the live kernel one region frame a call (a loop run at the region's rate)
          for (uint32_t k = 0; k < os; ++k) {
            const size_t q = o + static_cast<size_t>(k) * 8;
            const float* lk[10] = {up.data() + q, pos, warpT, f.data() + q, zero, pd.data() + q, zero, biasT, modeV, corrV};
            float* lok[1] = {y.data() + q};
            pq::dsp::KernelArgs lk1{lk, lok, live.state.data(), phaseSlot, 1, 10, 1, mask};
            lk1.laneMask = laneMask;
            live.fn(lk1);
          }
        } else {
          pq::dsp::KernelArgs la{li, lo, live.state.data(), phaseSlot, os, 10, 1, mask};
          la.laneMask = laneMask;
          live.fn(la);
        }
        const float* di[2] = {y.data() + o, factor};
        float* dout[1] = {out.data() + static_cast<size_t>(at) * 8};
        down.fn(pq::dsp::KernelArgs{di, dout, down.state.data(), nullptr, os, 2, 1, 2u});
      };
      c.measure(
          [&] {
            const float* p = ph.data() + static_cast<size_t>(blk) * kFrames * 8;
            if (perFrame) {
              for (uint32_t fr = 0; fr < kFrames; ++fr) frame(p, fr);
              blk = (blk + 1) % kBlocks;
              pq::bench::doNotOptimize(out[0]);
              return;
            }
            {
              const float* ui[2] = {p, factor};
              float* uo[1] = {up.data()};
              phUp.fn(pq::dsp::KernelArgs{ui, uo, phUp.state.data(), nullptr, m, 2, 1, 2u});
            }
            const float* li[10] = {up.data(), pos, what == 5 ? warpT : what >= 2 ? zero : w.data(),
                                   what == 1 ? zero : f.data(), what == 0 ? s.data() : zero,
                                   what >= 4 ? pd.data() : zero, what == 4 ? dr.data() : zero,
                                   what == 4 ? bi.data() : what == 5 ? biasT : zero, modeV, corrV};
            float* lo[1] = {y.data()};
            pq::dsp::KernelArgs la{li, lo, live.state.data(), phaseSlot, m, 10, 1, mask};
            la.laneMask = laneMask;
            live.fn(la);
            if (full) {
              const float* di[2] = {y.data(), factor};
              float* dout[1] = {out.data()};
              down.fn(pq::dsp::KernelArgs{di, dout, down.state.data(), nullptr, m, 2, 1, 2u});
            }
            blk = (blk + 1) % kBlocks;
            pq::bench::doNotOptimize(y[0]);
          },
          kFrames, "ns/frame(8 voices)");
    };
  };
  runner.add("wavelive/region os 2 (pw + sync + fold)", region(2, 0));
  runner.add("wavelive/region os 4 (pw + sync + fold)", region(4, 0));
  runner.add("wavelive/region os 8 (pw + sync + fold)", region(8, 0));
  runner.add("wavelive/region os 16 (pw + sync + fold)", region(16, 0));
  runner.add("wavelive/atom os 4 (bend only, no corr)", region(4, 1));
  runner.add("wavelive/atom os 4 (fold only)", region(4, 2));
  runner.add("wavelive/atom os 8 (fold 1)", region(8, 3));
  runner.add("wavelive/atom os 8 (pd + fold + drive + bias, WT.3)", region(8, 4));
  runner.add("wavelive/region os 16 (ticket CP.2, 8 of 8)", region(16, 5));
  runner.add("wavelive/region os 16 (ticket CP.2, 3 of 8)", region(16, 5, 0x25u));
  runner.add("wavelive/region os 16 (ticket CP.2, 1 of 8)", region(16, 5, 0x01u));
  runner.add("wavelive/region os 16 (ticket CP.2, 1 of 8, per frame)", region(16, 5, 0x01u, true));
  runner.add("wavelive/region os 16 (ticket CP.2, 1 of 8, per region frame)", region(16, 5, 0x01u, true, true));

  auto shape = [](int what) {
    return [what](pq::bench::Context& c) {
      constexpr uint32_t os = 2;
      const uint32_t m = kFrames * os;
      pq::AlignedBuffer<float> x(kBlocks * kFrames * 8), up(m * 8), y(m * 8), out(kFrames * 8);
      for (uint32_t n = 0; n < kBlocks * kFrames; ++n)
        for (uint32_t l = 0; l < 8; ++l)
          x[n * 8 + l] = static_cast<float>(0.9 * std::sin(2.0 * 3.14159265 * 300.0 * (1.0 + 0.1 * l) * n / kRate));
      alignas(32) float factor[8], pos[8];
      for (uint32_t l = 0; l < 8; ++l) {
        factor[l] = static_cast<float>(os);
        pos[l] = 0.13f + 0.097f * l;
      }
      std::vector<float> pts(1025);
      for (size_t i = 0; i < pts.size(); ++i) pts[i] = static_cast<float>(std::tanh(-3.0 + 6.0 * i / 1024.0));
      static const pq::dsp::ShaperTable sh = pq::dsp::ShaperTable::build(pts, -1.0f, 1.0f).value();
      Kernel xUp(Atom::OversampleUp, 2u, kRate), down(Atom::OversampleDown, 2u, kRate);
      Kernel sk(Atom::WavetableShape, 2u, what == 0 ? kRate * os : kRate);
      const pq::dsp::KernelFn shaper = pq::dsp::findKernel(Atom::Shaper, 8, 0u);
      uint32_t blk = 0;
      c.measure(
          [&] {
            const float* p = x.data() + static_cast<size_t>(blk) * kFrames * 8;
            if (what == 0) {
              const float* ui[2] = {p, factor};
              float* uo[1] = {up.data()};
              xUp.fn(pq::dsp::KernelArgs{ui, uo, xUp.state.data(), nullptr, m, 2, 1, 2u});
              const float* si[2] = {up.data(), pos};
              float* so[1] = {y.data()};
              sk.fn(pq::dsp::KernelArgs{si, so, sk.state.data(), shapeSlot, m, 2, 1, 2u});
              const float* di[2] = {y.data(), factor};
              float* dout[1] = {out.data()};
              down.fn(pq::dsp::KernelArgs{di, dout, down.state.data(), nullptr, m, 2, 1, 2u});
            } else if (what == 1) {
              const float* si[2] = {p, pos};
              float* so[1] = {y.data()};
              sk.fn(pq::dsp::KernelArgs{si, so, sk.state.data(), shapeSlot, kFrames, 2, 1, 2u});
            } else {
              const float* si[1] = {p};
              float* so[1] = {y.data()};
              shaper(pq::dsp::KernelArgs{si, so, nullptr, &sh.view(), kFrames, 1, 1, 0u});
            }
            blk = (blk + 1) % kBlocks;
            pq::bench::doNotOptimize(y[0]);
          },
          kFrames, "ns/frame(8 voices)");
    };
  };
  // WS.1: wavetable_shape alone at the ×2 region rate (128 frames per base block, 8 voices, x a 0.9 sine at 300 Hz +
  // 10 % per voice) over one-keyframe Shape-mode tables: the basic cycles (exact curves since WS.1) and a drawn cycle
  // (a smoothed random walk: the table path).
  auto shapeOf = [](int which) {
    return [which](pq::bench::Context& c) {
      constexpr uint32_t os = 2;
      const uint32_t m = kFrames * os;
      std::vector<float> cyc(pq::dsp::kKeyframeCycle);
      if (which < 4) {
        static constexpr pq::dsp::BasicCycle kShapes[] = {pq::dsp::BasicCycle::Saw, pq::dsp::BasicCycle::Triangle,
                                                          pq::dsp::BasicCycle::Square, pq::dsp::BasicCycle::Sine};
        const auto b = pq::dsp::basicCycle(kShapes[which]);
        cyc.assign(b.begin(), b.end());
      } else {
        uint64_t z = 12345;
        double acc = 0, peak = 0;
        std::vector<double> w(cyc.size());
        for (double& v : w) {
          z = z * 6364136223846793005ull + 1442695040888963407ull;
          v = acc += static_cast<double>(z >> 11) / 9007199254740992.0 - 0.5;
        }
        const double drift = (w.back() - w.front()) / static_cast<double>(w.size() - 1);
        for (size_t i = 0; i < w.size(); ++i) peak = std::max(peak, std::fabs(w[i] -= drift * static_cast<double>(i)));
        for (size_t i = 0; i < w.size(); ++i) cyc[i] = static_cast<float>(w[i] / peak);
      }
      pq::dsp::FrameTableBuilder b;
      const pq::dsp::Keyframe keys[] = {{0.0f, cyc}};
      pq::dsp::FrameTableSpec spec;
      spec.keyframes = keys;
      spec.denseFrames = 1;
      spec.sampleRate = kRate;
      spec.antiderivative = true;
      // Leaked, as the slots above (a slot outlives every kernel call that reads it).
      auto* slot = new pq::dsp::FrameTableSlot(std::make_shared<const pq::dsp::FrameTable>(b.build(spec).value()));
      pq::AlignedBuffer<float> x(kBlocks * m * 8), y(m * 8);
      for (uint32_t n = 0; n < kBlocks * m; ++n)
        for (uint32_t l = 0; l < 8; ++l)
          x[n * 8 + l] = static_cast<float>(0.9 * std::sin(2.0 * 3.14159265 * 300.0 * (1.0 + 0.1 * l) * n / (kRate * os)));
      alignas(32) float pos[8] = {};
      Kernel sk(Atom::WavetableShape, 2u, kRate * os);
      uint32_t blk = 0;
      c.measure(
          [&] {
            const float* si[2] = {x.data() + static_cast<size_t>(blk) * m * 8, pos};
            float* so[1] = {y.data()};
            sk.fn(pq::dsp::KernelArgs{si, so, sk.state.data(), slot, m, 2, 1, 2u});
            blk = (blk + 1) % kBlocks;
            pq::bench::doNotOptimize(y[0]);
          },
          kFrames, "ns/frame(8 voices)");
    };
  };
  runner.add("wavetable_shape/saw", shapeOf(0));
  runner.add("wavetable_shape/triangle", shapeOf(1));
  runner.add("wavetable_shape/square", shapeOf(2));
  runner.add("wavetable_shape/sine", shapeOf(3));
  runner.add("wavetable_shape/drawn", shapeOf(4));
  runner.add("wavelive/shape region os 2 (ADAA)", shape(0));
  runner.add("wavelive/shape atom (ADAA)", shape(1));
  runner.add("wavelive/shaper atom (plain, no ADAA)", shape(2));
}
