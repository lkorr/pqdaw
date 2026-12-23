#pragma once

// The optimiser (T1.4, SPEC §7.4 step 3): TypedPatch → TypedPatch, semantics preserved, run on the compiler thread
// between inference (infer.h) and scheduling (T1.5). Not RT-safe.
//
// Passes (a fixpoint driver repeats the sweep until nothing changes, at most OptimiseOptions::maxPasses times):
//   0. Durations (once, first): every registry input that kernel_map.h marks InputSeconds (delay `time`, timer `dur`,
//      pulse `period`) gets `· sr` inserted in front of it, so after optimise() those inputs carry SAMPLES
//      (TypedPatch::durationsInSamples). The product has the rate of the duration, so a const duration folds and a
//      param one is computed once per block; kernels never convert per sample. A literal written in `smp` that
//      feeds such an input directly is already in samples and is wired as is (QUESTIONS Q30.6). With a known sample
//      rate, an `smp` literal into a delay's `max` becomes seconds (n / sr; the builder's ceil(max · sr) can then
//      only round up by one frame). A value computed from an `smp` literal (`5smp * 2`, `c ? 5smp : 9smp`) that
//      reaches a duration input is an error: the unit is lost in arithmetic, so it would be read as seconds. (A
//      param can never be in `smp`: the parser and Patch::validate reject it.)
//   1. Sweep, in topological order (feedback edges into delayed inputs ignored; nodes on other cycles last):
//      - constant folding: a pure kernel atom whose inputs are all literals is evaluated by ITS OWN dsp kernel, in the
//        variant the program runs it with (const/param values run in Control regions on the 8-lane kernels: lane 0,
//        1 frame, FTZ/DAZ on), so the folded value is bit-identical to the same expression on a param at runtime.
//        `sr` folds when the sample rate is known. Params, inputs, stateful and side-effecting atoms are never folded.
//      - algebraic simplification, value-exact in float32 (no nnan/ninf/nsz, see optimise.cpp for the list): x·1,
//        x/1, x+(−0), x−(+0), x+(+0) and x−(−0) when x cannot be −0, x·(±0) when x is provably finite and ≥ +0 (so the
//        sign of the zero is known), x/2^k → x·2^−k, x·(−1) → −x, −(−x), !!x, bool identities, MX.9: x + (−y) →
//        x − y, x − (−y) → x + y, (−x)·(−y) → x·y, a gate read as a number and tested again (gate_to_real(b) > 0 → b,
//        ≤ 0 → !b, min / max of two such > 0 → and / or), a comparison a known lower bound decides (|y| + 1 < 1e-9 is
//        false), max(c, x) of an x never below the literal c — what a circuit of single-operation Math modules leaves between two operations —, select/mux with a
//        literal selector, MO.2c: mux(gate_to_real(b), x, y) → select(b, y, x) (Math's if(c, x, y)), channel of a mono value or of a pack, a voice reducer of a global value; pow(x, 2) → x·x
//        is the one approximate-function (afn) rewrite.
//      - select sinking: f(…, select(c, a, b), …) → select(c, f(…, a, …), f(…, b, …)), also through mux and nested
//        selects (≤ 16 copies), when f is a pure stateless element-wise kernel at audio rate and every copy's inputs
//        are below audio rate: the copies run once per block, only the select per sample (adsr's coefficient
//        `1 − exp(−1/max(time·sr, 1))` with `time = attacking ? a : gate ? d : r`). Exact: f's value is the same
//        whichever arm is picked; evaluating it on every arm has no effect. Mono values only.
//      - equal channels: f(…, pack(x, x), …) → pack(y, y), y = f(…, x, …), for a pure stateless kernel f whose other
//        inputs are mono or such packs: one op instead of one per channel (a stereo control both of whose channels are
//        moved by the same signal: the Auto Filter at Stereo Phase 0). Exact; the value keeps its width.
//      - PF.9: a `delay_whole` with a literal time of 1 … kSmallDelayChain whole samples and no `max` (a Math module's
//        `X[-2]`, MX.15) is that many `z1` in series (new stateful nodes, their keys derived from the delay's): the
//        same samples, scalar state instead of a ring (a ring in a feedback loop costs a kernel call per sub-block of n
//        frames). Needs the time in samples: an `smp` literal, or durations lowered at a known sample rate.
//      - common subexpression elimination: pure atoms with the same atom and inputs (commutative inputs sorted,
//        except min/max whose NaN behaviour is order-dependent) and equal literals of the same unit are merged.
//        Stateful atoms, params and inputs are never merged (MO.2a: except z1s of the same input and init, pass 2b).
//      - dead-node elimination: nodes that reach no `out`, `export` or side effect (send) are removed. Params and
//        root inputs are kept (they are the program's interface); a solve block lives or dies as a whole.
//   2. Rate refinement (hoisting): the rate of every pure atom is recomputed as the max of its inputs' rates, so
//      an expression whose audio-rate input was simplified away drops to param (once per block) or const. Inference
//      already types `tan(π·cutoff/sr)` param when `cutoff` is unmodulated; this keeps that true after rewrites.
//      Reassociation (`(x·a)·b` → `x·(a·b)`) would hoist more but is not exact in float32, so it is not done.
//   2b. MO.2a, RECURRENCES (OptimiseOptions::reassociateLoops; NOT value-exact): the throughput of a feedback loop that
//      runs per sample is its loop-carried chain — the latency from a state read (z1, a cut delay) through the ops that
//      lead back to its write — not its op count. In every feedback SCC (every edge counted, delayed ones too) each
//      value gets an arrival time in an iteration (latency units: an arithmetic op 4, neg 1, a z1 0, anything else 12;
//      a delayed input's output arrives one iteration period T before its input — T from a first pass with those at
//      0 — so y[-2] is earlier than y[-1]; values from outside the SCC are early). Every maximal LINEAR tree inside the
//      SCC (add, sub, neg, mul and muladd with an early factor; a node is part of its consumer's tree when that is its
//      only use and a linear op of the same SCC) is expanded to Σ ±(Π early factors)·leaf and rebuilt as
//          early part  (every early leaf with its factors: outside the loop)
//          + c₁·l₁ + c₂·l₂ + …   (one muladd per late leaf, in arrival order; each coefficient cᵢ the sum of that
//                                 leaf's factor products: outside the loop, rate refinement puts it in the Control
//                                 region for knobs, a vectorised Block region for audio-rate inputs)
//      when that arrives earlier than the tree did (else the tree stays as written). A one-pole
//      y[-1] + g·(x − y[-1]) becomes (1 − g)·y[-1] + g·x (one muladd on the chain instead of sub + muladd); a direct-
//      form biquad's (ff − a1·y[-1]) − a2·y[-2] becomes ff' + (−a2)·y[-2] + (−a1)·y[-1] (one muladd after y[-1]
//      instead of mul + sub + sub); a ladder or SVF stage the same. Nothing is matched by shape: any program, any
//      names, any order of terms gives the same canonical form. Tolerance: the operations are reassociated and
//      distributed (c·(a − b) → c·a − c·b), so each step's result differs from the written one by a few ulp of the
//      terms; tests/jit/test_math_corpus.cpp measures the corpus against the double-precision reference
//      (doc::MathScriptSimulator) and the stability of each program at its knobs' edges against the unoptimised form.
//      Both backends run the rewritten graph (the interpreter and the JIT stay bit-identical).
//      MO.2a also merges z1 nodes of the same input and init (OptimiseOptions::mergeDelays, exact): they hold the
//      same sample at every frame (a Math program's y[-1] and its y[-2] = z1(z1(y))).
//   2c. MO.2c / JF.2, TRANSCENDENTAL TIERS (OptimiseOptions::approximateTranscendentals; NOT value-exact): where a value
//      goes decides its tier. An exact transcendental of an AUDIO-rate value is computed every frame: an SVML call per 8
//      frames globally, per FRAME in a voice group (where the call also clobbers every vector register of the fused
//      voice loop: a Math-module saturator inside an instrument ran 1.6 – 2.4× the stock one). So:
//        tanh (audio rate)  → fast_tanh: 4e-7 absolute / 5.5e-7 relative over all reals (pq/core/fast_math.h)
//        sin(x) (audio rate) → sine(x / 2π): the oscillators' sine (exact phase reduction for any x, sinPi: 1.5e-7
//                             absolute); a literal factor of x read only here is divided by 2π instead (one rounding
//                             of k / 2π in double: sin(2π·A) is sine(A·1)), else a multiply by 1 / 2π is inserted
//        exp inside a feedback SCC that holds a z1 (a per-sample loop, on its chain) → fast_exp: 2e-7 relative plus the
//                             rounding of x·log2 e, total (flushes below e^-88, saturates above); elsewhere exp is
//                             exact (a Block region vectorises it over time)
//      Param- and const-rate values stay exact (Control regions: once per block); tan / log stay exact everywhere.
//      Budget (tests/core/test_fast_math.cpp "transcendental tier budget"): every error is below −127 dB of full
//      scale — the tanh of a full-scale 1 kHz sine driven ×4 differs from the double reference by < −125 dBFS peak
//      and its error energy is < −135 dB relative, far below float32's own rounding of the same signal path and below
//      audibility; tests/jit/test_math_corpus.cpp measures the corpus against the double reference.
//   2d. JF.2, PHASE WRAPS (OptimiseOptions::wrapPhases; value-exact when the increment is in [0, 1)): frac(x) is
//      min(x − floor(x), 0.99999994), so every frac is in [0, 1). A value is UNIT (in [0, 1) at every frame) when it is a
//      frac, a literal in [0, 1), a select of unit values or a z1 of a unit value with a unit init — the greatest
//      fixpoint, so a phase accumulator's loop qualifies by induction. frac(a + b) with a unit `a` becomes
//      select(x ≥ 1, x − 1, x), x = a + frac(b) (< 2, x − 1 exact: bit for bit frac(x)); frac(b) is b itself for
//      b ∈ [0, 1) and off the loop's chain (hoisted at param rate). The loop-carried chain of `frac(y[−1] + inc)` loses
//      its floor (≈ 8 cycles) and min. Nothing is matched by shape: any frac of a sum with a bounded operand.
//   3. Fusion (contract): add(mul(a, b), c) → muladd(a, b, c) when the mul has no other consumer and the same rate,
//      poly and width as the add (a param-rate mul feeding an audio add stays hoisted); MX.10: sub(c, mul(x, K)) →
//      muladd(x, −K, c) for a literal K, the same conditions (a Math circuit's `c − K·x` across two modules: what the
//      one-module compile places).
//
// Invariants kept (T1.5/T1.7 rely on them): no Subcircuit nodes; `types` parallel to the port array and concrete;
// every input's type is its driver's output type (unconnected: const, global, mono); `stateKey`/`origin` per node,
// and every stateful node keeps its stateKey, atom, inputs' meaning and output types (state transfer by key; PF.9's
// small delay is replaced by new z1 nodes with new keys, never rewritten in place); a
// replacement never changes a value's kind, width or poly (a voice value is never replaced by a global one: the
// voice reducers treat them differently), and never raises a rate.

#include <cstdint>
#include <span>
#include <vector>

#include "pq/core/result.h"
#include "pq/graph/infer.h"

namespace pq::graph {

// PF.9: the longest constant whole-sample delay optimise() writes as a chain of z1 (measured, bench/RESULTS.md "PF.9":
// JIT ns / sample, chain vs delay line — in a feedback loop 0.87 vs 7.0 at 2, 0.76 vs 4.1 at 4, 0.71 vs 1.75 at 8;
// feed-forward 0.72 vs 1.05 at 2, 0.96 vs 1.03 at 4, 1.27 vs 0.78 at 8: 4 is where the feed-forward forms meet).
inline constexpr uint32_t kSmallDelayChain = 4;

struct OptimiseOptions {
  double sampleRate = 0.0;      // > 0: the program is specialised for this rate and `sr` folds; 0: unknown
  bool lowerDurations = true;   // pass 0 (TypedPatch::durationsInSamples)
  bool fuseMulAdd = true;       // pass 3 (one rounding instead of two: the JIT's `contract` policy)
  bool sinkSelects = true;      // select sinking in the sweep (off: for comparisons and benchmarks)
  bool smallDelayChains = true; // PF.9: a constant delay_whole of ≤ kSmallDelayChain samples → z1s (off: A/B, benchmarks)
  bool mergeDelays = true;      // MO.2a: z1 nodes of the same input and init merged (exact)
  bool reassociateLoops = true; // MO.2a: pass 2b, recurrences (NOT value-exact: "Recurrences" above)
  // MO.2c / JF.2: pass 2c, audio-rate tanh → fast_tanh, sin → sine, exp of per-sample loops → fast_exp (NOT value-exact:
  // "Transcendental tiers")
  bool approximateTranscendentals = true;
  bool wrapPhases = true;  // JF.2: pass 2d, frac(a + b) of a provably [0, 1) `a` as compare / subtract / blend ("Phase wraps")
  uint32_t maxPasses = 16;      // cap of the sweep fixpoint
  // AQ.8: call nodes of the root patch (NodeIds) whose instances write no displays (ProjectTrack::shadow): their display
  // taps (kernel_map.h displayTap) are dead code, and so is what only feeds them.
  std::span<const NodeId> untapped;
  // T4.5 (out, optional; pq/graph/inspect.h): per flat port of the INPUT patch, the flat output port of the result that
  // carries the same value (kNone: an input port, or the value has no node any more: dead, or fused into another op).
  // Filling it changes nothing about the optimisation.
  std::vector<uint32_t>* valueMap = nullptr;
};

struct OptimiseStats {
  uint32_t nodesBefore = 0, nodesAfter = 0;
  uint32_t passes = 0;          // sweeps run
  bool converged = false;       // the last sweep changed nothing (false: stopped by maxPasses)
  uint32_t folded = 0;          // nodes replaced by literals
  uint32_t simplified = 0;      // algebraic rewrites
  uint32_t merged = 0;          // CSE merges
  uint32_t removed = 0;         // dead nodes removed
  uint32_t ratesLowered = 0;    // outputs whose rate dropped in rate refinement
  uint32_t fused = 0;           // muladd fusions
  uint32_t reassociated = 0;    // MO.2a: linear trees of feedback loops rewritten (pass 2b)
  uint32_t approximated = 0;    // MO.2c / JF.1: exact transcendentals made fast_ / sine (passes 2c, 2d)
  uint32_t sunk = 0;            // ops sunk below a select/mux (select sinking) or a pack of equal channels
  uint32_t durations = 0;       // `· sr` conversions inserted (or smp literals wired through)
};

// Errors: a channel index that is a constant expression (folded here) but not a channel of the signal it selects
// from (ErrorCode::Type; literal indices are already checked by infer()); a value computed from an `smp` literal at
// a duration input (ErrorCode::InvalidArgument, pass 0).
Result<TypedPatch> optimise(TypedPatch patch, const OptimiseOptions& options = {}, OptimiseStats* stats = nullptr);

}  // namespace pq::graph
