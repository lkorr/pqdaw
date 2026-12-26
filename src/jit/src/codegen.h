#pragma once

// Schedule → LLVM IR (T1b.1). One function per stage:
//
//   void @<prefix>_stage<k>[_pair](ptr noalias buf, ptr noalias readonly aux, ptr noalias gstate, ptr noalias vstate,
//                                  ptr noalias vstate1, ptr noalias readonly ext, ptr noalias readonly tab,
//                                  i32 frames, i32 group, i32 group1, i32 lane, i32 ramp, ptr noalias readonly rec)
//
// called by JitImage::process once per block (global stage) or once per voice group (voice stage). The function
// does everything the interpreter's records do for that stage, with every op either GENERATED INLINE or CALLED.
//
// Voice stages (T1b.2): a voice value is one vector across voice lanes, <8 x float> for the 8 voices of a group.
// A `_pair` function runs TWO groups (group, group1; their state blocks vstate, vstate1) as <16 x float>: on one
// 512-bit register per value where the host has AVX-512 (GenOptions::pairsZmm), else on two 256-bit halves. Lanes
// 0–7 are the first group, 8–15 the second; a per-group buffer is read and written per half (two 256-bit memory
// accesses per value), a value of this stage that is not per-group lives in its buffer for the first group and in
// a second copy (HostLayout::altOff) for the second, reducers call the host's kernel once per half with the
// second group's record (HostLayout::opInfoB), and every kernel call is made once per half. Every lane computes
// exactly the operations of the 8-lane code (exact transcendentals: one 8-wide SVML call per half), so pairs are
// bit-identical to groups. The scalar baseline (GenOptions::scalarLanes) runs one lane: scalar code at lane `lane`
// of every 8-lane buffer, pattern and state array.
//   Regions of a voice stage whose ops are all inline and that run frame by frame (Block regions of inline ops,
// including the simple stateful atoms since T1b.2, and per-sample Loop regions) are FUSED into one loop over
// frames ("chains"): a per-sample feedback loop is latency-bound, and the oscillators feeding it fill its idle
// issue slots; values cross the regions in registers. T1b.x-perf (QUESTIONS Q122): global stages get chains too —
// from the first to the last of two or more per-sample loops, cheap Block regions between them run scalar per frame,
// one sleep segment per chain, and a cap on the values held across the loop (codegen.cpp kMaxGlobalChainLive) — so
// one feedback loop after another (filter cascades, crossovers, L/R and M/S channels) overlap instead of adding up.
//   OP.5: the scheduler puts a stage's inline items next to each other (schedule.h "Order"), so a voice's
// independent recursions (the Operator's four envelopes) are one chain. A voice chain also takes the inline ops at
// the end of the Block region before it and at the start of the one after it (regions that hold kernel calls, so
// not members; ops under a taken uniform branch stay), and a per-sample loop without a chainable neighbour becomes
// a chain for them: what leads into a loop and what reads it (the oscillator's phase next to the envelope) runs in
// its loop over frames. A chain is throughput-bound once its recursions overlap, so nothing is gained past that:
// a stage that could run voice pairs but for a chain above the pair cap (kMaxPairChainCost) is cut into chains
// below it, and the ops joined at the edges stay within the cap too. GenResult::chainedOps counts a chain's ops.
//   In one evaluation (a frame of a loop, a chunk of a run) a block is loaded once, engine blocks (voice.gate, an
// input) included, and a buffer the host reads after the stage (an output, a probe) is stored only with the value
// its group leaves in it: the scheduler reuses buffers, so an output's buffer also held a chain's transients.
//
//   Block regions and sub-blocked Loop regions ("slices" of frames):
//     - runs of consecutive stateless element-wise ops (math, logic, mux/demux, select, sine, fast_ functions,
//       exact transcendentals) are FUSED into one loop over the slice: for 1-lane (global) ops 8 frames per
//       iteration (<8 x float>, vectorised over time) plus a scalar tail loop, for 8-lane (voice) ops one frame
//       (one <8 x float>, the 8 voices) per iteration. Values flow in registers between the ops of a run; a buffer
//       is stored only when something outside the run reads it (store elimination below).
//     - stateful atoms and table atoms are one direct call of the dsp kernel for the whole slice (those kernels
//       are already vectorised per block; the call costs ~nothing per sample), except the simple stateful atoms
//       of VOICE runs (T1b.2): one frame of voices per chunk, so they are inline like in a per-sample loop, their
//       state carried in registers through the run's loop; and (MO.2b) a GLOBAL z1: a lane shift of its input chunk,
//       [state, x0 … x6], the state the chunk's last existing frame (a run holding one is not interleaved).
//       MO.2c: a global delay line's split write and its whole-sample reads (delay_whole, its split read) of a block-
//       constant time (a pattern operand, not ramped) are inline too: one vector store / load per chunk at the frame's
//       ring position (the run's first frame + the chunk offset; a scatter / gather where the chunk wraps), the write
//       position moved on by the run's frames after it. Such regions join no per-frame chain and no run-time bounded
//       loop (those address frames per frame / ask the read op's kernel). The same bits as the kernels.
//   Run-time bounded loops (FD.1b, graph::Region::numBounds; schedule.h "Run-time bounds"): a global Loop region whose
//   sub-block is asked of its cut delay lines while it runs (a call of dsp::findDelayAge per line with the read op's
//   own arguments, at most 16 times a block beyond once per 64 frames). The region is generated in BOTH forms — as
//   slices (above: fused runs, block-wise kernel calls) and frame by frame (below: every op inline or a one-frame call,
//   values in registers) — each with its own analysis of what is inline and what reaches memory; per stretch of frames
//   the slices run when the bound is at least kMinBoundSlice (2: the delay lines' calls are paid once per slice), else
//   the per-frame form. Such a region joins no chain. The output is the same bits either way.
//   Memo Control regions (T1b.x-perf, QUESTIONS Q126): a global Control region that computes only from params,
//   constants, curves and the tempo (graph::memoOp, memoExternal) into buffers nothing else writes (the interpreter's memo rule) is behind one branch on a flag word
//   (HostLayout::memoOff) that JitImage::process sets when the block's params equal the previous block's
//   (ImageHost::paramsChanged): a settled
//   mixer's dB / pan math (exact transcendentals: SVML calls) then costs nothing, as in the interpreter. TX.vca-knob2:
//   in a block whose params changed, a memo region whose ops read different params (graph::Schedule::memoMask) runs
//   only its runs of ops (consecutive, one param mask) that read a changed param, each behind a test of the changed-
//   param mask (HostLayout::memoOff + 2, from ImageHost::paramsChangedMask): a VCA's knob automated every block no
//   longer re-places its markers.
//   Uniform branches (TX.uniform-branch, graph::Schedule::branches): in a Block region that is not chained, a branch
//   whose guarded side costs at least kMinBranchCost is taken: at the region's start one test per branch of its
//   condition's lanes (all / none true), the ops of each taken guard behind one branch (they are runs of their own),
//   the select as the chosen input or, when mixed, as itself. Every other op as before.
//   Control regions and per-sample Loop regions ("per frame"):
//     - every op is generated inline for one frame (scalar for 1-lane ops, <8 x float> for 8-lane and Control
//       ops), including the simple stateful atoms (z1 and its split read/write, rise/fall/change, sr/d/t
//       flip-flops, schmitt, samplehold, latch, counter, clockdiv, pulse, timer, phasor, sine_hz), whose state is
//       loaded and stored per frame so LLVM can keep it in registers across the loop.
//     - the rest (delay lines, wavetable, noise, shaper, sample_*) is a call of the dsp kernel for one frame.
//     - a voice loop whose cycles all pass a live Wavetable with corrections (its output is kLiveCorrHalf frames
//       late) runs slices of that many frames as one wide frame, and frame by frame only where a correction event or a
//       check asks for it (codegen.cpp "Loop slices").
//     - solve blocks: Newton exactly as the interpreter (pq/engine/newton.h, QUESTIONS Q53), the body generated
//       inline with its forward-mode tangents (one evaluation per iteration: newton::tangentOp instantiated on IR);
//       finite differences (1 + 2n evaluations) for bodies without tangent rules and, in a cold branch, for lanes
//       whose tangent Jacobian is not finite; the update for n = 1 inline, for n > 1 a call of newton::linearUpdate
//       (the interpreter's own).
//   Special ops (broadcast, voice reducers, sends): a call of the shared image host's kernels (pq/engine/image_host.h).
//
// Exact transcendentals call the same CRT (scalar) / SVML (8-wide) functions as the kernels; fast_ functions are
// generated from pq/core/fast_math.h's own templates (ir_ops.h). So JIT and interpreter agree bit for bit unless
// fast-math contraction (fmul + fadd → fma) is opted into with CompileOptions::contract (off by default).
//
// Store elimination: an op output inside a fused run / per-frame region is stored to its buffer only when a
// later op in another run (or a call, a special op, a solve, an output copy) reads that buffer before it is
// written again.
//
// Cost meters (T4.5): every region (or chain) is bracketed by a branch on the host's meter flag (aux, loaded once per
// call); while it is raised, llvm.readcyclecounter before and after, the difference added to the region's cycles in buf
// (HostLayout::meterOff) and its timing count incremented. The region code itself is the same with or without a meter.
//
// No relocations against process code: functions, resources and special-op records are reached through `tab`
// (PtrTable slots), buffers/params/state through the base pointers; PX.7: constants' patterns through table slots too
// (kAuxSlotTag: their aux offsets, resolved per image), loaded where a call passes them, so an index that moved (the
// constants are numbered in the patch's node order) does not change the code. Not RT code: runs on the compiler thread.
//
// Parts (PX.7): a global stage whose units (after its Control regions, ramp check and ramp prologue) cost more than
// GenOptions::partCost (≈ IR instructions) is cut, from its start with a fixed threshold, into part functions of about
// that cost, which the stage function calls in order (`ramp` = the block's ramp mode, `rec` = its relocation record
// in the image). Units hand values on through memory only, so a cut changes no value (bit-identical). Each part is a
// stage code of its own (compiler.cpp; its ramp-mode copies in the same code): the parts compile in parallel on an
// edit, and an edit recompiles only the parts it changed. A part addresses what moves when the layout changes past it
// relative to the record (sleep flags, meter flag and words, buf's tail scratch, the ramp buffers, its own table slots
// numbered from 0), so a change past a part (an op added at the end of the chain) keeps its code. SW.J6: every
// function addresses so (its relocation record `rec`: buffers, params, flags, scratch, external blocks and its own
// table slots relative to bases the record holds; codegen.cpp "Relocation record"), so an edit that only moves what a
// stage addresses (a device switched off before it: one param and one buffer fewer) keeps its code; state stays
// absolute (an unchanged node's state keeps its offset).

#include <llvm/IR/Module.h>

#include <cstdint>
#include <string>
#include <vector>

#include "jit_image.h"
#include "pq/core/result.h"
#include "pq/graph/schedule.h"

namespace pq::jit::detail {

struct GenOptions {
  bool contract = false;      // fast-math `contract` + `afn` on generated arithmetic (never nnan/ninf/nsz/reassoc)
  std::string cpu;            // "target-cpu" function attribute
  std::string features;       // "target-features" function attribute
  std::string prefix;         // function name prefix (unique per image)
  // Voice stages (T1b.2). scalarLanes: the benchmark baseline, voice stages run one voice lane per call with scalar
  // code (an error when a voice stage needs a kernel or special-op call). pairs: also generate a two-group function
  // (<16 x float>) for every voice stage that HostLayout::pairable allows; pairsZmm: on 512-bit registers
  // (prefer-vector-width 512, AVX-512 hosts only), else on two 256-bit halves.
  bool scalarLanes = false;
  bool pairs = false;
  bool pairsZmm = false;
  // PX.7: a global stage whose units cost more than this (codegen.cpp unitCost, ≈ IR instructions) is split into part
  // functions of about this cost each; 0: never split (tests, A/B).
  uint32_t partCost = kDefaultPartCost;
  static constexpr uint32_t kDefaultPartCost = 1200;
};

struct GenResult {
  std::vector<std::string> stageFunctions;  // per Schedule::stages entry
  std::vector<std::string> pairFunctions;   // per Schedule::stages entry: the two-group function, or empty
  // PX.7: the part functions of split global stages (each its own stage code: compiled in parallel, shared by key).
  std::vector<std::string> partFunctions;
  uint32_t inlinedOps = 0;   // ops generated inline
  uint32_t calledOps = 0;    // ops that call a dsp kernel or runtime helper
  uint32_t chainedOps = 0;   // ops of chains (regions fused into one loop over frames, with the ops joined at their edges)
  uint32_t steadyLoops = 0;  // DQ.1c: frame loops emitted with the steady-frames check (emitSteady)
  uint32_t framePairs = 0;   // CP.4: per-frame kernel calls emitted through a pair (emitFrameOp)
  uint32_t svfChains = 0;    // SW.2, AQ.5: dsp::svfChain calls emitted (emitSvfChain; a pair function's two halves: one)
  uint32_t curvesInline = 0;  // SW.J1: curve ops generated inline in per-sample loops (emitCurveInline)
  uint32_t slicedLoops = 0;       // per-sample loops that also have a form of several frames at once (emitSlicedLoop)
  uint32_t wavetablesInline = 0;  // SW.J2: live Wavetable frames generated inline in per-sample loops
  // SW.J6: the generated functions' relocation records (uint32 fields, one record after another) and per stage where
  // its stage function's / pair function's record starts (0 when it has none).
  std::vector<uint32_t> records;
  std::vector<uint32_t> stageRecords, pairRecords;
};

// PQ_JIT_LOOP_SLICES=0 runs every per-sample loop frame by frame (the tests compare the two; read once per compile). The
// image's cache key has it (cache.h KeyOptions::loopSlices).
bool loopSlicesOn();

Result<GenResult> generate(const graph::Schedule& s, const HostLayout& layout, PtrTable& tab, llvm::Module& m,
                           const GenOptions& options);

// T4.5 cost meters: per schedule region, the first region of the unit the generated code times it in (a fused chain
// of regions — voice stages, and global ones since T1b.x-perf — is one loop over frames, so one unit; every other
// region is its own). Not RT code.
std::vector<uint32_t> meterUnits(const graph::Schedule& s, const HostLayout& layout, const GenOptions& options);

// T1b.x-perf (Q111 C): per stage, whether generate() with these options would give it a pair function (the same
// analysis, no code generated).
std::vector<uint8_t> pairPlan(const graph::Schedule& s, const HostLayout& layout, const GenOptions& options);

}  // namespace pq::jit::detail
