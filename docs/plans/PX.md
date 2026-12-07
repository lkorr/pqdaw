# PX · whole-app performance pass ("4× on everything", user 2026-12-07)

User 2026-12-07: "the cpu meter display doesn't seem to actually display the cpu usage in the top right corner. Then
go through the codebase and optimize everything … load faster, use less cpu when running audio, use less gpu and cpu
for rendering visuals … I want a 4x improvement on everything overall … don't stop until you reach that."

Method: OP's (docs/plans/OP.md §1 harnesses, §5 "already good — do not re-audit", §6 gaps). Every change ships with a
before / after number from the scorecard below; a change that does not move a number is reverted. Audio bits may move
if quality checks hold (no bit-exactness requirement). Quality, realtime safety and the honesty rule are not traded.

## Scorecard (PX.0 fills "baseline"; every later task appends its row to §Results)

| # | Metric | How | Target |
|---|---|---|---|
| S1 | Cold start: process start → first presented frame, new project (warm JIT cache / cold cache) | ship pqdaw.exe, own instance, `PQ_NO_AUDIO_DEVICE=1`, scratch settings dir; median of 5 | ÷ 4 |
| S2 | Project open: 30-track fixture → playable (warm / cold JIT cache) | `pq_bench_jit_cache` + the app | ÷ 4 |
| S3 | Playing session, whole process CPU (UI + audio + other threads), arrangement view | `--idle-check` with Space script, OP §1 | ÷ 4 |
| S4 | Playing, Device view with faces + analysers: UI thread ms / s, GPU ms / frame | `--idle-check` + GPU timestamp queries (new if missing) | ÷ 4 |
| S5 | Engine: `pq_bench_scenarios` session/* and synth/* ns per frame at cadence | `PQ_BENCH_CADENCE=1` | ÷ 4 where not already at the memory / SIMD floor (say which) |
| S6 | Edit → audible, JIT of the edited unit | `pq_bench_project` | ÷ 4 |
| S7 | Idle (stopped, window open) | `--idle-check` | stays ≈ 0 (no regression) |

"4× overall" = the geometric mean of S1–S6 ratios ≥ 4. Rows that measurably sit at a floor (already-vectorised
kernels at memory bandwidth, the display's present) are reported with the evidence, not padded.

## PX.0 · baseline + ranked findings (measure only; harness additions allowed)
Run the scorecard on current main (ship). Add what is missing: S1 timing (start → first present, with a stage split:
process init, fonts / atlas, Vulkan device + swapchain, document load, JIT seed / cache, first layout + paint), S4 GPU
time (timestamp queries around the frame's command buffer, read back off the hot path, F12 / `--idle-check` print),
whole-process CPU split by thread. Profile each metric (`pq_sample_process`, `PQ_BENCH_SAMPLE`) and write §Baseline
and §Findings here: each finding = where, measured share, proposed fix, expected gain on which S-row, size, risk.
Re-check OP F2 (animation rate), F10, F11 and OP.7 / OP.8 against today's code; check whether MT (multithreading)
costs CPU (wake-ups, spinning) that a single-core-budget user would see.

## PX.1 · CPU meter
The control-bar meter (`CpuMeter`, `control_bar.cpp`; `AudioDeviceManager::cpuLoad`) reportedly doesn't show the CPU
use. Reproduce in an own instance first. Known design gaps: it polls only while the transport plays (live playing
while stopped reads the frozen / zero value); it is the callback's wall-time share (Live's meaning) and excludes UI and
worker-thread time beyond the callback; the Audio prefs panel's `cpuLoad()` read shares the delta state. Choice
(reversible, user not yet answered): the meter = audio-engine load, polled at 2 Hz whenever the stream is running
(no timer while the stream is suspended / engine asleep → idle stays at zero frames), per-reader delta state, and the
hover info adds whole-process CPU %. If the reproduction shows a different defect, fix that and say so.

## Later rounds (PX.2+)
Filed from PX.0's ranking, two workers at a time, largest measured win first; re-run the scorecard after each merge.

## Baseline

## Findings

## Results
