# RD · Stereo Imager in poly groups, Reset to default (user 2026-12-10; lane B)

## SI.4 Stereo Imager gains level with several notes inside a polyphonic group (bug)
User: "the stereo imager seems to add gain even when doing nothing" — then: "the increase is just when playing multiple
notes that go into it when it's inside a polyphonic group; my concern is it's misbehaving when it comes to polyphony."
- Reproduce: a poly group (Basic Synth or any instrument group with voices) holding a Stereo Imager at defaults, play
  1, 2, 4, 8 notes; compare the output to the same patch with the Imager removed (per-note level and the sum). Neutral
  must be transparent at every voice count.
- Likely causes to check (find the real one, don't guess-fix): state shared between voice instances (one band-split /
  smoothing / correlation state written by every voice: SL.5 per-lane records or ConvKernelCache-style sharing applied
  to voices), the Imager lifted out of the voice path and fed the voice SUM with a per-voice gain, per-voice lane
  handling (SL.1–SL.5) treating voices as lanes, MT parallel units sharing scratch.
- Regression tests through the real engine on the 2-thread chaos pool (pq/core/parallel_test.h): 1 vs 8 voices with the
  Imager at defaults = Imager removed within 0.01 dB; non-default width also per-voice-correct (each voice imaged as if
  alone, then summed). Add a scenario to tests/engine/test_parallel.cpp if not covered.
- Also check the other per-voice-stateful meta engines the same fix could apply to (one quick test each), and say which.
- Verification: DSP / engine / meta → `-Affected -Slow` + ship pq_bench_dsp link if a kernel changes.

## RD.1 Right-click → "Reset to default" on every module ("init")
- Every module's right-click menu (canvas node, panel / face header, embeds: wherever the module menu opens) gets
  "Reset to default": every param, setting and data record of that module back to what a freshly placed module of that
  kind has (a group-made module: its definition's defaults, inner values included; Wavetable: its default table; Math:
  its default equation), cables kept, one undo step, at most one compile. General: derived from the module's definition
  / factory, no per-type code (name any module without a factory default).
- Plugins: only if the host can restore the plugin's default state cheaply; otherwise the item is absent — say which.
- Tests through real dispatch: the item on a stock module, a meta engine, a Math module; values back, cables intact,
  one undo.
- Verification: document + views → `-Affected`.
