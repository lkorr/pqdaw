# MO · Math modules as fast as hand-written C++ (user 2026-12-09)

User: "optimize the shit out of it. build a bunch of different filters using known dsp equations and optimize the hell
out of the jit compiler; i want these math modules to consume no more cpu than well written cpp code … iir, multiple
filters in series inside a single math node via written code … it needs to be done in the general case; no hard written
rules for 'if you match a biquad exactly use the optimized biquad' — an intelligent, fully fledged SOTA JIT compiler."

Runs after MX.23 / MX.24 (it uses their language: `name =` lines, `y =`, `2pi`, `sr`).

## Hard rules
- **No idiom matching.** No pass may recognise a filter (biquad, SVF, ladder …) and swap in a stock kernel or atom.
  Every gain must come from a general transformation that would also help a program nobody has written yet. Review
  test: rename / reorder / re-associate a corpus program by hand: the speed must hold.
- **Same answer.** Each optimisation keeps the program's meaning up to a documented float tolerance (state it per pass;
  reassociation and approximations get a measured error budget against a double-precision reference). Stability of the
  IIR corpus at its edge settings must not change. Bit exactness is not required.
- RT rules unchanged: compiled code allocates nothing, no calls into the runtime per sample, denormals flushed.

## MO.1 Corpus + C++ twins + the gap table (measure before changing anything)
- `bench/math_corpus/`: each program as Math text (the language the user types), plus a C++ twin written the way a
  good DSP engineer writes it (per-voice state struct, coefficients recomputed only when their inputs change, /O2
  /arch:AVX2, `ship`), same algorithm, same float32. Corpus at least: one-pole LP / HP, DC blocker; RBJ biquads
  (LP, HP, BP, notch, peak, low / high shelf) with coefficients computed IN THE PROGRAM from cutoff / Q / gain inputs
  (cos, sin, tan of 2pi f / sr); TPT / ZDF SVF (Simper); Chamberlin SVF; 4-pole ladder linear and with tanh
  (Huovilainen-style); 8th-order Butterworth as four biquads in series in ONE program; Linkwitz-Riley LR4 split;
  6-stage allpass phaser with feedback; Schroeder comb + allpass (longer delays); envelope follower (attack / release
  one-pole on |x|); a waveshaper chain (tanh, polynomial, hard clip). Each in three input regimes: inputs constant,
  inputs moving at block / knob rate, an input at audio rate (modulated cutoff).
- Measure ns / frame per voice at 1, 8 and 16 voices, Math (interp + JIT) vs twin, ship preset. Correctness: every
  program's output vs its twin within tolerance (a test in the default tier, not only the bench).
- Write the gap table into `bench/RESULTS.md` and profile the worst rows: dump the IR / LLVM IR / asm of each and say
  WHERE the time goes (per-module call overhead, state loads / stores through memory each sample, coefficient math
  recomputed per sample, ring buffers for short delays, lanes not vectorised, transcendental calls, serial dependency
  chains, …). This diagnosis picks MO.2's passes.

## MO.2… General compiler work, in the order the gap table says
Candidate directions (the diagnosis decides; each lands with its own before / after rows):
- **Rate inference**: every value is constant, block-rate (depends only on inputs that changed this block / knob
  values) or sample-rate. Constant → folded at compile time; block-rate → hoisted out of the sample loop and computed
  once per block (or once per change); only sample-rate code stays in the loop. Run-time constant tracking for audio
  inputs that do not move (PF.9's open ≈ 10 ns / frame).
- **One function per Math module, whole-program**: a program's line children / nested Math circuits inlined into one
  loop body; no per-child dispatch, buffers between children become SSA values.
- **State in registers**: z⁻¹ state loaded before the block loop and stored after it; short delays as register
  shifts; ring indices strength-reduced.
- **GVN / CSE, DCE, algebraic simplification** (fast-math under the tolerance budget), and reassociation that
  SHORTENS the loop-carried dependency chain through `y[-1]` / state (the throughput limit of an IIR): move everything
  that does not depend on the state off the critical path.
- **Voice-lane SIMD**: polyphonic voices of one module as AVX2 lanes (8 × float), struct-of-arrays state; AVX-512 when
  the runtime CPU has it (JIT only).
- **Transcendentals**: vectorised approximations with accuracy tiers chosen by where the value goes (sample-rate
  audio path vs block-rate coefficient); `tan(pi f / sr)` at block rate may stay exact.
- **Compile latency** stays acceptable for live typing (measure; target: no audible gap, image swap as today).

## Done means
Every corpus row ≤ 1.1× its C++ twin at 1 voice and ≤ 1.0× at 8 / 16 voices (lanes), or the row is listed in
`bench/RESULTS.md` with the measured reason it cannot get there and what it would take. No row may be worse than
before MO.1. The corpus + correctness test stay in the tree as the regression guard (`perf` label for timings).
