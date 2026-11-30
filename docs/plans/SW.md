# SW: whole-app bug + optimisation sweep (user 2026-11-29, run while they are away)
"Once everything is done … run a bug and optimization sweep on the entire app; ui and user experience as well as the jit
compiler and engine." Audits: docs/reviews/SW-A.md (UI / UX), docs/reviews/SW-B.md (engine / JIT / DSP). Each task
below fixes the named findings; read only those sections of the review. Core-structure findings are not built: they
become questions for the user.

## SW.1 Plugin hosting fixes (SW-B-01, SW-B-02, SW-B-10)
Plugin lifetime held by the images that reference it (as other resources are), not a 30 s timer; VST3 song position
from the transport (locate / loop reset), as CLAP does; the `plugin 16 fx` bench measures a real effect again.
Tests: an image outliving a removed plugin (failed next compile, a stopped device with a swap queued) under RtScope;
VST3 position after locate / loop. Verification: -Affected -Slow.

## SW.2 Engine / DSP hot paths (SW-B-03, -04, -05, -13, -12, -11)
ClipPlayer::renderRest touches only live slots (the fixed per-block cost back to the RESULTS.md numbers); EQ SVF sections
interleaved in one loop (OP.7); vectorised split-delay reads in feedback loops; block-invariant delay work hoisted; the
signal-tap lane sum and clip fade transcendentals if they measure. Bench before / after (ship) for each; quality checks
hold (bit-exactness not required). Verification: -Affected -Slow + ship pq_bench_dsp link; bench/RESULTS.md rows.

## SW.3 Lowering / JIT recompiles (SW-B-06, -07, -08, -09, -14, -15)
Cable amounts and value-block values stay runtime params (no default baked in); the JIT cache key leaves out what the
code never reads; "quick first" skipped when it can't be quicker; spread shape / seed as param writes if cheap; the
try_lock and dead paths. Tests: a knob move then a structural edit recompiles only the edited unit; cache hits across
default-only changes. Verification: -Affected -Slow + ship link.
