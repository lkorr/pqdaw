# NT · Overnight optimisation / audit run (user 2026-12-11)

User: "optimizing code for cpu usage, auditing code, refactoring and simplifying/reducing the codebase when applicable,
and compress / reduce the size of the resulting exe. optimization is a priority, only behind sound quality. deeply
audit and investigate for any bugs and improve the jit compiler; if someone creates a meta module entirely out of math
modules it should run just as fast as our in built module code."

Priorities: sound quality > CPU > everything else. Bit exactness not required (quality checks must hold). MO's hard
rules apply to all JIT work: no idiom matching (no pass may recognise "this is an SVF" and swap in the stock kernel);
every gain is a general transformation.

## JF.1 A meta module built from Math modules runs as fast as the stock module it reimplements
- Corpus `bench/meta_math_corpus/` (beside MO's `bench/math_corpus/`): meta modules (groups) whose insides are ONLY
  Math modules + cables, each a re-implementation of a stock module with the same algorithm: at least the stock SVF /
  filter, a one-pole / tone, VCA + mixer, a saturator / shaper, a delay with feedback, an envelope follower, an LFO /
  oscillator if the stock one is a plain formula, and one bigger patch (filter → shaper → VCA with modulation) spread
  over 5–10 Math modules, some with a single op each (the worst case: many tiny modules and many cables).
- Measure ns / frame (1, 8, 16 voices; constant / knob-rate / audio-rate modulation) meta-of-Math vs the stock module,
  `ship` for recorded numbers. Correctness: each pair's outputs within a stated tolerance, default tier test.
- Diagnose where the gap is (IR / LLVM IR / asm): per-module boundaries in the lowered graph, buffers / memory
  round-trips on internal cables, per-module state not in registers, rate inference failing across module boundaries,
  voice lanes broken at boundaries, feedback cycles across modules forcing per-sample scheduling, etc.
- Fix with general passes: whole-meta (whole-unit) fusion so cables between Math modules become SSA values, rate
  inference / hoisting across module boundaries, state promotion across fused modules, cross-module CSE / DCE,
  scheduling of multi-module feedback loops as one fused per-sample loop.
- Done: every pair ≤ 1.1× stock at 1 voice, ≤ 1.0× at 8 / 16, or the row is in `bench/RESULTS.md` with the measured
  reason and what it would take. No MO corpus row gets worse. Compile latency stays acceptable for live editing
  (measure a 10-module meta).
- Also audit the JIT for bugs while in there (codegen edge cases, NaN / denormal handling, stale-image / cache-key
  correctness, state transfer across recompiles); fix what you find with a test each.

## SZ.1 Smaller pqdaw.exe (release ≈ 64.6 MB at e4be676c)
- Measure first: linker map (`/MAP`) / `dumpbin` / a size tool — bytes per library / object (LLVM, fonts, embedded
  assets, plugin SDKs, our modules). Report the top contributors.
- Then general reductions that cost no runtime speed on hot paths: `/Gy /Gw` + `/OPT:REF /OPT:ICF` everywhere, only
  the LLVM components the JIT actually uses (target / passes), dead dependencies dropped, embedded assets compressed if
  they decode once at load (fonts, factory data) with no visible startup cost, no duplicate copies of large tables,
  template bloat in hot-path-free code. Measure ship and release before / after; startup time must not get worse.
- No executable packers (UPX etc.: antivirus false positives, slower start).

## AU.n Audit fixes
Read-only auditors write findings per subsystem; each finding is vetted (does it really happen? which input?) before
it becomes a fix. Fixes land in AU.1, AU.2 … with a test each (a test that fails before the fix). Simplification /
dead-code removal lands with the same rule as any refactor: behaviour unchanged, targeted tests green.
