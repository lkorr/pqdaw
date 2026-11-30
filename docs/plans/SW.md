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

## SW.4 Input, text fields and undo (SW-A-02, -03, -08, -09, -15, -16, -21, -22, -23, -26, -27)
Focused text fields own their keys (no Ctrl+Z / Ctrl+D / arrows leaking to the view); wheel undo grouping ends on the
next gesture or Ctrl+Z; Esc cancels wire / node / range drags; the locator-drag Ctrl+Z crash; Shift+Backspace / Delete;
Shift+Tab; a document change doesn't drop an in-progress clip drag; Alt mid-drag copies at once; one undo step per
multi-device drop; face type-ins get UTF-8-safe editing with a caret. Tests through real window events.
Verification: the touched views' test exes, default tier.

## SW.5 Patch view and lane tabs (SW-A-04, -05, -06, -07, -10, -24, -31)
Name / colour / panel-stretch edits don't re-lower the project (or re-lower only what changed; measure the 64-track
rename, 108 ms now); lane tab selection drops when its lane goes; tabs and the Spread column take only their own hits;
they work inside group panels and free racks; the morph survives a document change; Alt-pan keeps the lane page.
Verification: pq_tests_views default tier (+ -Affected if lowering is touched).

## SW.6 UI CPU and small UI bugs (SW-A-01, -17, -18, -19, -20, -28, -29, -30, -32, -33, -34, -36)
The mixer-strip layout loop that keeps an idle project with an audio track redrawing forever (and an idle test on a
project with an audio track so it can't come back); then the rest, each measured before / after; arp last-step and
timer after Stop; browser rename by id + sanitised; menus that scroll; --idle-check ignores readout timers.
Verification: the touched views' test exes; the perf suite in release for SW-A-20.

## SW.7 UX consistency (SW-A-11, -12, -13, -14)
One wheel rule on every time ruler; a held key for snap bypass everywhere (the sample display's hard-coded 1/16 goes);
piano-roll row zoom proportional and touchpad-friendly; double-click = reset on every continuous control (other actions
move to a modifier or menu). Decide sensibly (Live parity is loose); state choices in PROGRESS. Verification: views tier.

Not built: SW-A-25 (S-resize undo) is the user's call (question). SW-A-35 (startup SIGSEGV under load, unconfirmed)
goes to SW.6 only if a dump appears.

## SW.8 Startup crash / hang before the first frame (SW-A-35)
SW.6 reproduced it: 3 of 15 launches crashed (0xC0000005) or hung before the first frame, on the empty and the audio
fixtures. Reproduce under load and quiet, get a dump (WER LocalDumps or procdump on its own process; symbolize as in
the crash-dump memory: relink release with /DEBUG + llvm-symbolizer), find the race, fix it, and add a test that
launches it many times. Verification: the module's test exe + pqdaw_idle_shell repeated.
