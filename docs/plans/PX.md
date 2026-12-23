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

PX.0, 2026-12-07, ship build of main 705398a7 + the PX.0 harness (off unless asked; nothing on a hot path changed).
i7-11700F, RTX 3060 Ti (driver 610.88), 100 Hz primary display, window 1280 × 800, own instances only:
`PQ_NO_AUDIO_DEVICE=1` (null device, 256 frames), `PQ_NO_MIDI=1` (also skips the plugin scan), scratch
`PQ_SETTINGS_DIR`, `PQ_BUG_REPORTS_DIR`, `LOCALAPPDATA` (pipeline cache), `PQ_JIT_CACHE_DIR`. A second worker built in
pqdaw-w1 throughout: system load is given per row; rows taken above 25 % were re-run when it fell.

Harness added by PX.0:
- `--idle-check` (and any run with `PQ_GPU_PROFILE=1`) times every frame on the GPU (timestamp queries, read back in
  `beginFrame` after the fence the loop waits for anyway: never a stall) and prints `GPU: N frames timed, X ms per
  frame (draw + copy), Y ms per s, fragments per frame`; it prints every thread's CPU with its % of a core (up to 12,
  UI thread first). The F12 report's context has a "GPU time" line (`PQ_GPU_PROFILE=1`). `Swapchain::gpuTotals()`.
- The null device's thread is named `pqdaw audio (null device)`, so `--idle-check` books it as the audio stream.
- `PQ_STARTUP_LOG=1` (existing) splits the link phase: attach / views wired / audio device manager / MIDI / previews.
- `pqdaw.map` is always written (`/MAP`; the binary is unchanged) for `pq_sample_process` + `symbolize_samples.py`.
  The /MAP hunk left `bench/support/op_profile.patch`; the rest of that patch no longer applies (engine.cpp and
  project_program.cpp moved with MT): the stage split of OP §2.2 needs it rebased first.

Commands (scripts in the worker's scratchpad, reproduced here):

```powershell
# S1 / S2-app: 5–9 starts, PQ_STARTUP_EXIT=1 PQ_STARTUP_LOG=1 (as tools/bench/startup.ps1, plus the env above)
pqdaw.exe --size 1280x800 --project tests/views/fixtures/empty            # median of the "first frame … after process creation"
# S3 / S4 / S7: the OP scenarios saved with PQ_BENCH_SAVE=<dir> (session, viz/5 analysers…, synth/operator 16 tracks)
$env:PQ_BUGREPORT_SCRIPT='wait;key:space;wait'; pqdaw.exe --project <dir>/session-12-midi---4-audio---master-limiter --size 1280x800 --idle-check 10
$env:PQ_BUGREPORT_SCRIPT='wait;click:1028,124;wait;click:1251,789;wait;key:space;wait'   # S4: track 1, Device view (checked with an F12 shot)
# settings.json "audio": { "audioThreads": 0 (Auto = 4 here) | 1 }; PQ_REFRESH_HZ=30|60 for the frame-rate sweep
$env:PQ_BENCH_CADENCE=1; pq_bench_scenarios.exe --filter "^(session/…|synth/…)$"         # S5
pq_bench_jit_cache.exe; pq_bench_project.exe                                              # S2, S6
pq_sample_process <pid> 8 s.txt; python tools/bench/symbolize_samples.py s.txt build/ship/src/app/pqdaw.map
```

### Scorecard baseline

| # | Metric | Baseline | Load |
|---|---|---|---|
| S1 | New project, process creation → first present | warm caches **257 – 265 ms** (medians of 7 / 9; min 249, max 307); cold JIT + pipeline cache 289 ms; OS file cache cold (first start after a link) 1054 ms (one start) | 5 – 31 % |
| S2 | 30-track fixture open → every unit on JIT (`pq_bench_jit_cache`) | no cache 1061 ms, **cold cache 1154 ms** (32 compiles, median 214 ms, 6.4 s of worker CPU), **warm 21 ms** | 25 % |
| S2 | App: session project → first present (playable: units start interpreted) | **310 ms** warm, 308 ms cold JIT (its compiles then run on in the background: the process takes ≈ 0.2 s longer to exit) | 0 – 2 % |
| S3 | Session playing, arrangement, whole process | **19.0 / 19.2 %** of a core (Auto threads = 4: UI 6.1 / 6.0, device thread 4.6 / 4.7, 3 workers 7.9 / 8.1); 1 thread: 13.4 / 13.5 % (UI 6.1, audio 7.1); 854 – 873 frames per 10 s; GPU 0.22 ms per frame, 18.6 – 19.0 ms per s | 2 – 23 % |
| S3b | Operator 16 tracks × 4 voices playing | Auto 15.3 % (audio 10.2: device 3.6 + workers 6.6), 1 thread 11.8 % (audio 6.4); 747 – 777 frames | 0 – 2 % |
| S4 | Device view (Basic Synth face, Spectrum, Oscilloscope, arp + 5 analysers) playing | UI thread **8.7 / 11.6 / 8.7 %** (whole 10.6 / 14.0 / 10.6 %), 999 – 1001 frames; **GPU 0.33 – 0.42 ms per frame (draw 0.19 – 0.32 + copy 0.10 – 0.14), 33 – 42 ms per s**, 0.37 – 0.47 M fragments per frame | 0 – 6 % |
| S5 | `pq_bench_scenarios`, at cadence (256 frames every 5.33 ms) / hot, ns per frame | session **1302 / 1101** (6.25 / 5.28 %) at cadence, 1059 / 1037 hot; table below | 20 – 25 % |
| S6 | `pq_bench_project` edit → audible / JIT of the edited unit (642 ops) | **4.76 ms** (front end 2.92, interpreter build 0.50) / **191 ms** (max 230); the edited unit interpreted meanwhile doubles the block (485 → 976 µs) | 52 % (indicative) |
| S7 | Idle, window open, stopped | new project: 0 frames, UI 0.18 ms per 10 s, whole 0.24 % (null device's stream 0.15 %, driver 0.08 %); session stopped: 0 frames, 0.19 % | 1 – 9 % |

S5 detail (ship, block 64, at cadence / hot, ns per frame): default 1 / 16 / 64 voices 100 / 133 / 169 vs 32 / 41 / 58;
Operator 1 / 16 / 64 v 169 / 242 / 260 vs 72 / 115 / 163; Wavetable 108 / 222 / 231 vs 53 / 78 / 116; Operator 16 tracks
× 4 v 1364 vs 1179; default 16 × 4 v 464; arp + 5 analysers watched 127 vs 45. Engine block @128 / @256 at cadence:
session 927 / 848 (−16 / −23 % against 1101 in the same run), default 16 × 4 v 359 @256 (−23 %), Operator 16 × 4 v
1049 @256 (−23 %); fx/none 53, fx/eq 70, fx/eq ×8 145.

S1 split (median start, 257 ms, load 5 – 10 %; ms after process creation):

| Mark | ms | + ms | |
|---|---|---|---|
| main() entered (exe load, 62 MB, + CRT and static init) | 22 | 22 | UI |
| SDL video init / window created | 36 / 81 | 13 / 45 | UI (window 24 ms when Vulkan is not starting beside it) |
| fonts + theme | 99 | 19 | worker |
| **Vulkan instance + device** (vkCreateInstance 113 – 128, vkCreateDevice 33 – 38) | 183 | 83 after the window | worker, the critical path |
| swapchain / renderer (pipeline cache hit) / scene textures | 188 / 190 / 191 | 5 / 3 / 1 | UI |
| playback engine (default project from the AOT seed) | 203 | 12 | UI |
| project loaded / views built | 205 / 206 | 2 / 1 | UI (session project: project loaded **+41 ms**, attach +19) |
| link: **audio device manager** (`AudioOutput` ctor → `tscFrequencyHz()` → `Sleep(20)`) | 239 | **32** | UI |
| shell ready / first layout + paint / presented | 243 / 256 / 257 | 4 / 13 / 1 | UI |

Frame-rate sweep (`PQ_REFRESH_HZ`, 1 audio thread, load ≤ 12 %): session arrangement 300 / 580 / 862 frames per 10 s →
UI 2.6 / 4.4 / 5.8 % ⇒ **0.57 ms of UI-thread CPU per presented frame**, ≈ 0.9 % with no frames. Device view: 300 /
600 / 999 frames → UI 5.4 / 5.6 / 8.7 %. Sampled (pq_sample_process): the arrangement's UI thread is kernel 4.4 %,
user 1.6 % while playing, and under 0.5 % of its samples are in pqdaw's code (the rest in the present / wait system
calls: win32u, ntdll); the Device view's UI thread is kernel 6.3 %, user 7.8 %: `RealFft::forward` +
`complexFft` 0.8 %, `memcpy` 0.2, `smoothPolyline` 0.2, NVIDIA user-mode 1.3, the rest under 0.1 % each. The F12 times
of a playing frame: wait + acquire 0.01 ms, build 0.08, submit + present 0.15 (wall).

Engine profile (`PQ_BENCH_SAMPLE`, session, 16 500 samples): JIT code 22.2 %, `sineL8` 8.3, `chainLoop<4>` 6.2 +
`chainLoopPairs<4>` 2.8 + `svfChain` 1.5 + `Svf::settle` 0.7 (EQ sections), `reduceKernel` 6.0, `tuningHz8` 3.3,
`signalTap1` 3.0, `runChain` 2.5, `VoiceEngine::process` 2.5, `Follow::run` 2.2, `curveKernel` 1.6, host housekeeping
per unit and block ≈ 20 % (`sleepReports` 3.7, `ImageHost::run` 2.3, `runUnit` 2.3, `levelOf` 2.3, `decideSleep`
2.1, `meter` 1.7, `begin` 1.4, `initReducers` 1.3, `copyGlobalOut` 1.3, `decideRamps` 1.3, `MtsTables::process` 1.3,
`runTask` 1.1, `resolveGlobal` 1.0). Operator 16 × 4 v: JIT code 46 %, `sineL8` 13.3, `reduceKernel` 9.4, `tuningHz8`
4.6, `ImageHost::run` 4.0, `runUnit` 3.0.

## Findings

Ranked by measured share × confidence ÷ effort. "Gain" is on the named S-row against the baseline above.

| # | Where | Measured | Change | Gain | Size | Risk |
|---|---|---|---|---|---|---|
| X1 | MT cost gate: `ProjectProgram` "parallel only when the work pays" (`project_program.cpp` ≈ 2214) + `parallel_gate.h` | the pool (Auto = 4) costs **+5.7 % of a core** on the session (audio 7.1 → 12.8 %, +80 %), +3.5 % on Operator 16 × 4 (6.4 → 10.2 %), two runs each; the gate opens on absolute block cost (≈ 50 µs) and a ≥ 10 % wall-time win, while the session's serial block is 6 % of its period | go parallel only when the serial path's load approaches the deadline (e.g. EWMA of serial block wall time > 40 – 50 % of the block's period, with hysteresis), so a light project never pays fork-join wake-ups; the existing trial stays | S3 19.2 → 13.5 % (**1.42×**), S3b 15.3 → 11.8 % | S | headroom under heavy load unchanged (the pool still engages there); the threshold is a choice: Q |
| X2 | Playhead at the display rate: `ArrangementView::schedulePlayhead` (`arrangement_view.cpp` 1266: one frame per device px, ≥ 1/144 s) and the other playheads | **0.57 ms UI CPU per presented frame**, ≈ 75 % kernel (present / acquire / waits); the playing arrangement presents 86 frames per s for the playhead alone; faces / meters already on OP.2's 30 Hz grid | the playhead on the readout grid (30 Hz default / 60 Hz setting, as OP.2), or steps of ≥ 3 px at 100 Hz | S3 UI 5.8 → 2.6 % (2.2×), whole 19.2 → ≈ 16 (with X1: 13.5 → 10.3); S4 UI 8.7 → 5.4 % (1.6×) | S | visible: a 30 Hz playhead moves in ~3 px steps at this zoom: user decision (Q) |
| X3 | Engine block 64 → 256 (OP F11, Q?-OP.0-b), `LinkConfig::blockFrames` | at cadence now **−23 %** for the session (1101 → 848), default 16 × 4 v and Operator 16 × 4 v (OP measured "noise" at cadence before OP.4 – OP.6 shrank the per-sample part; the per-block part is ≈ 20 % of the session today) | 256 (or min(256, device buffer)) when the device buffer is ≥ 256; 64 kept for small buffers | S5 1.3×, S3 audio −23 % | S – M | live vs 64-frame offline param stepping no longer identical (allowed: bit exactness not required), automation / block-rate modulation resolution 5.3 ms, latency through the adapter on buffers < 256: user decision (re-open Q?-OP.0-b) |
| X4 | Startup: `AudioOutput::AudioOutput` → `tscFrequencyHz()` → `calibrateTsc()` `Sleep(20)` (`callback_stats.cpp`) | **32 ms** on the UI thread's critical path (Sleep(20) rounds to the 15.6 ms tick) | calibrate on a thread started in `main()` (or from CPUID 0x15 where it reports the crystal), joined only by the first real reader | S1 −32 ms (12 %), S2-app −29 ms | S | none |
| X5 | Startup ordering (`openWindowApp`, `commands.cpp` ≈ 560 – 650; `ShellApp::create`) | after Vulkan is ready (183 ms) the UI thread still runs ≈ 70 ms serially (engine from the seed 12, link 34 incl. X4, views / shell 5, layout + paint 13); with a project + 41 ms load + 19 ms attach; the UI thread idles 100 ms waiting for Vulkan meanwhile | build the playback link, load the project, build the views (text metrics need only the fonts, done at ≈ 100 ms) while the Vulkan worker runs; only swapchain / renderer / first paint after the join | S1 ≈ 257 → ≈ 200 ms with X4; S2-app 310 → ≈ 210 | M | SW.8's startup race history: the views must not touch Vulkan before the join (Renderer-owned textures) |
| X6 | **Floor**: `GpuContext::create` | vkCreateInstance 113 – 128 ms + vkCreateDevice 33 – 38 ms (NVIDIA ICD); serial order 112 – 123 vs parallel 118 – 141 (contention small); implicit layers (OBS, RTSS, Steam) off via `VK_LOADER_LAYERS_DISABLE=~implicit~`: −7 ms (6 A/B pairs) | none proposed (turning off the user's overlay layers for 7 ms is not worth it) | S1 cannot go under ≈ 22 + 150 + 15 ms ≈ 190 ms: **S1 at most ≈ 1.35×** | — | — |
| X7 | JIT machine code (S2 cold, S6): `jit::Compiler` (PF.4: machine code ≈ 80 % of a unit's compile) | edited unit 191 ms; fixture cold 1154 ms wall / 6.4 s CPU for 32 units | an object cache per stage function (key = the function's IR hash + target), so an edit recompiles only the stages it changed and equal stages across units / tracks compile once; first step: measure how many stage functions repeat in the fixture and in an edit | S6 JIT 191 → 50 – 80 ms (est.), S2 cold 1.5 – 3× (unknown until the repeat count is measured) | L | cache-key correctness (the existing cache's rules); confidence medium-low |
| X8 | Per-unit per-block host work (`ImageHost` begin / resolve / sleep / ramps / reducers / copyGlobalOut, `runUnit`, `runTask`, `levelOf`, `meter`, `MtsTables::process`) | ≈ 20 % of the session's audio thread; `MtsTables::process` 1.3 % with no MTS-ESP client | skip `MtsTables` unless the master is enabled; per-unit sleep / ramp / meter bookkeeping only for units whose state changed; X3 amortises the same cost | S5 −5 – 10 % | M | low |
| X9 | Device-view frame cost at 30 Hz: analysers (`SpectrumPlot`, `ScopeFace::analyse`, `RealFft` — pq/dsp's own radix FFT), faces | UI 5.4 % at 300 frames (≈ 1.8 ms per face frame); GPU draw 1 ms per frame with 0.86 M fragments (the whole panel row repainted) | PFFFT for the analysers (CV.1 measured it faster than `pq/dsp/fft.h`), damage only the plot rectangles, cache the static parts of faces as a layer | S4 UI −20 – 30 %, GPU −30 – 50 % | M | goldens of faces move only if paint order changes |
| X10 | Kernels on an AVX-512 host: `sineL8` (8 – 13 %), `reduceKernel` (6 – 9 %), `tuningHz8` (3 – 5 %) | AVX2 loops, already vector; `sineL8` is a separate load / polynomial / store pass over a voice stage's phase | fuse the sine read into the JIT stage loop (no store / reload), zmm variants for voice pairs | S5 −5 – 10 % on synth-heavy projects | M | low; benefit uncertain (memory-bound passes) |
| X11 | OP.7 SVF interleave (EQ sections) | EQ code ≈ 10 – 11 % of the session (`chainLoop` 6.2, pairs 2.8, `svfChain` 1.5) | as OP.7 (prototype on `origin/task/OP.7-svf-interleave`) | S5 ≈ −5 % | M | low |
| X12 | Present mode (`window.cpp` 234: MAILBOX first) | ONE run each: FIFO UI 4.6 % vs MAILBOX 5.8 % at the same 870 frames; IMMEDIATE run spoiled by load | re-measure (interleaved ×3); switch only if it holds | S3 / S4 UI −0 – 20 % | S | input-latency / pacing behaviour (T0.7 chose MAILBOX) |
| X13 | GPU present copy (`Swapchain::endFrame`: persistent image → swapchain image, full surface) | 0.10 – 0.16 ms of 0.22 ms GPU per arrangement frame; GPU totals 19 – 42 ms per s = 2 – 4 % of a 3060 Ti at its idle clocks | none now: copying only damage needs preserved swapchain images (not guaranteed); X2 / X9 cut the frame count and the fragments instead | — | — | **floor-ish** |
| X14 | OP F10 (settled envelopes) | `curveKernel` 1.2 – 1.6 %; the envelope share inside JIT stages not measured | not now (L, core-structure change, small visible share) | — | L | — |
| X15 | exe load + CRT + static init: 21 – 25 ms (62 MB exe with LLVM linked statically) | not split | measure static-init time (a timestamp at the first dynamic initializer) before deciding (delay-load LLVM's registrations?) | S1 ≤ 10 ms | S to measure | — |

Also checked: OP F2 / OP.2 holds (faces, meters, analysers poll on the 30 Hz grid; the frames above 30 per s are the
playhead's: X2). OP.7 not started, OP.8 never run (this table replaces it). The S7 idle stays ≈ 0 (no regression).
The in-app serial audio thread (7.1 % for the session) is ≈ 1.8 % above the cadence bench (5.3 %): the null device's
256-frame callbacks through the block adapter, meters read by the UI; not separated. Not measured: a real WASAPI /
ASIO device, MIDI start-up, the plugin scan (both skipped by `PQ_NO_MIDI`), displays above 100 Hz (X2's saving grows
with the refresh rate), GPU time at load (the GPU idles at low clocks, which inflates its per-frame times).

**What "4×" looks like on this evidence** (all of X1 – X5, X7 – X11): S1 ≈ 1.35× (driver floor X6), S2 ≈ 1.5× app /
1.5 – 3× cold JIT (X7 unproven), S3 ≈ 2.4× (19.2 → ≈ 8 %), S4 ≈ 2× UI / 1.5× GPU, S5 ≈ 1.5×, S6 ≈ 1.5× edit →
audible / 2.5 – 4× JIT: geometric mean ≈ **1.7 – 2×**, not 4×. Rows 4× needs, and what blocks them: S1 (the
Vulkan driver's 150 ms), S5 (vectorised kernels and memory-bound host work; only a block-size or a structural change
like F10 moves it far), S3 / S4 (the per-present kernel cost: 4× needs ≤ 25 presents per second while playing).

Questions (Q?-PX.0-a … -c, for the user): X1's threshold (parallel only above ≈ 40 – 50 % serial load?); X2 the
playhead's rate (30 Hz with the readout grid, 60 Hz, or the display); X3 the engine block (256 when the device
buffer allows).

### X3 inventory (PX.8): what the engine evaluates once per block, at 64 and at 256 frames

User 2026-12-07 (Q?-PX.0-c): block 256 when the device buffer is ≥ 256 (64 below), provided nothing evaluated once per
block becomes audibly coarser. Every per-block decision found in the engine, the host and the app (code read:
`image_host`, `voices`, `timeline`, `automation`, `live_input`, `clip_player`, `note_stage` / `arp`, `plugin_slot`,
`project_program`, `audio_output`, `block_adapter`, `audio_workers`); "audible?" is measured where a measurement exists
(tests/app/test_block_size.cpp, renders at blocks 16 (reference) / 64 / 256 in 256-frame images), else argued.
**Sub-blocks** (`Timeline::subBlocksAhead` → `Engine::process`): a block in which an automation lane moves (a segment
between different values or a jump, from `AutomationImage::movesIn`'s merged intervals; PDC-shifted lanes included),
the arrangement loop wraps, or a count-in ends — and every block of a program that feeds a note device's param from a
cable — runs as 64-frame sub-blocks, each exactly as a 64-frame device block.
A block that applies a transport command (Play, Locate) is not foreseen (the command is taken inside the block).

| Item | Rate today (64) | At 256 | Audible? | Action |
|---|---|---|---|---|
| Note on / off, Pitch / Gain events (timeline, auditions, note stages) | sample-accurate: voice.gate / trigger / hz / cents and the lane gain per sample from the event's frame | same | no: one note at 4 off-grid starts: the same onset sample at 16 / 64 / 256 (0 samples); max \|256 − 64\| 3.1e-5 (16 against either: 4.6e-3 in a note's first frames, the note-on's param ramps, the same at 64) | none |
| Live MIDI / keyboard | stamp → engine time + one device period (+ the FIFO): frame-exact, drained once per block | same (latency = the device period, not the block) | no (0 samples) | none |
| Param-rate voice signals (velocity, release, ratio, key, …; pressure / timbre at the block's end) | per lane per block, read by audio-rate ops through the 20 ms param ramps | a retrigger / note-off's value applies to up to 255 earlier frames of that lane (was 63) | no: those frames are the old note's sustain / release under the 20 ms ramp; MPE expression is ramped like any param | none |
| Params (knobs, macros, mixer, wire amounts, control mappings) | value per block; every audio-rate read ramped linearly over 20 ms (TX.smooth) | targets every 5.3 ms (UI drags / MIDI CC arrive at 60 – 1000 Hz anyway) | no: the ramp, not the block, sets the smoothness | none |
| Automation lanes (`Timeline::writeAutomatedParams`: one value per lane per block) | the lane's value every 1.33 ms, then the 20 ms ramp | whole 256 blocks would step every 5.33 ms: measurably coarser | **kept at 64**: a block in which any lane moves runs as 64-frame sub-blocks; blocks where every lane holds run whole (nothing changes there) | sub-blocks (the lane is read at the (sub-)block's frame 0, as before) |
| Tuning-param automation (tuning node tap) | per sample | same | — | none |
| Unramped discrete inputs (mux / demux index, counts, follower times, delay_fade delay, noise_step design) under automation | a change applies at a 64-frame block: within the block | the same 64-frame granularity (the moving block runs as sub-blocks) | not coarser | sub-blocks |
| transport.beat / barPhase / playing (synced LFOs, MSEG sync) | per-frame ramp from frame 0's snapshot; a loop wrap or a count-in's end inside the block showed only from the next block (≤ 63 frames late) | would be ≤ 255 frames (5.3 ms) late: a synced LFO's reset off the loop's downbeat | **made frame-exact at every block**: `TransportSnapshot::jumpFrame` (the block's first jump); and such a block runs as 64-frame sub-blocks anyway (everything else per block in it as at 64) | fixed |
| Tempo within a block | bpm of frame 0, beat ramp linear in the block | error ½ · Δ(beats/frame) · N² at a block end: 2.1e-5 beats for 60 → 240 BPM over 2 s (1.3e-6 at 64) | no (a 1/16-beat LFO's phase off by 3e-4 cycles, re-anchored every block) | none |
| Voice reducers voice_highest / lowest / loudest, bool any / all | block lane mask: a lane starting at frame k counts its reset values from frame 0 (Q61's open gap) | from 255 frames before the onset (e.g. voice_lowest of an envelope drops 5.3 ms early) | yes in principle (a modulation edge early by up to a block) | **made per frame**: the lanes with gain ≠ 0, the block mask in a frame without one |
| Voice end, compaction, steal "Quietest" | at the block end (end: CPU only; compaction bit-exact; quietest from the last block's peak) | same, coarser by a block | no (nothing audible depends on when a free lane is reclaimed) | none |
| Deferred note start (headroom lanes exhausted: > polyphony + 8 voices at once) | at the first block after the victim's 3 ms fade: 144 – 207 frames late | 144 – 399 frames | overload path only (counted: VoiceStats::deferredStarts) | none (noted) |
| Note-stage (arp) params modulated by a cable (AP.2b: the bus's last sample, read at the next block) | value one block old at a step (≤ 2.7 ms) | ≤ 10.7 ms old | small, but a block-rate read: kept at 64 | **sub-blocks**: a program that publishes bus values (`ProjectProgram::busValuesNeedSubBlocks`) runs every large block as 64-frame sub-blocks (test_note_device_playback "PX.8": 256 = 64) |
| Clip player | RePitch on a fixed song-time grid (kRePitchGrid), stretch schedules in song time: block-independent | same | — | none |
| Modules added since (re-checked on main 49cf8121): Math (z^-1, X[-n], long delays, MO.2 inline rings), loops between tracks | per sample (z1 / delay lines; loops in sub-blocks ≤ their shortest tap) | same | — | none |
| Wavetable (WT.*) live controls, frame position | per sample; a param-rate control ramps across the block; a moving position gets the 20 ms ramp | smoother, not coarser | no | none |
| Convolution Reverb (CV) | internal 64-frame partition clock, independent of the call | 4 ticks per call | — | none |
| Multiband Split (MB.1) crossovers, Stereo Imager / Widen (SI.*), stereo lanes (SL.*), lane values (LV) | per sample / internal 64-frame chunks / param-rate ramped | same | — | none |
| Unramped knob reads (Transient Detector threshold / retrigger / focus, follower times, Sampler / granular start, loop, grain, delay_fade fade) | the knob's value per block | a knob move lands ≤ 5.3 ms later (automation of them: sub-blocks) | no (UI rate; detector / control side) | none |
| Tuning under a per-sample reference: voice.cents | per block (voice.hz per sample) | per 5.3 ms | no (a readout-rate signal) | none |
| Image swap / crossfade, transport commands (Play, Stop, Locate) | at the next block's frame 0 | ≤ 5.3 ms later after the UI event | no (UI latency; the positions themselves are exact) | none |
| Swap glide of an edited sounding note (bug-live-shape) | min(5 ms, rest of block) = ≤ 1.3 ms | up to the intended 5 ms | better | none |
| Meters, analysis taps, voice taps, playhead reports | per block (meters peak / ms; taps written per block; voice-tap stride block / 8; reports every block) | per 5.3 ms; read at ≤ 100 Hz | no (visual) | voice-tap stride fixed at 8 frames (the faces' glow density unchanged) |
| Sleep / idle-unit decisions, MT gate | per block, from the whole block's inputs (a waking source runs its whole block) | same | no (exact) | none |
| Plugins (VST3 / CLAP) | process per engine block; changed params as one point at offset 0 | block = 256 (setupProcessing max 64 → 256); automated params as at 64 (a moving lane's block runs as 64-frame sub-blocks, the plugin gets 64-frame calls there); knob / CC points every 5.3 ms | as every host at a 256 buffer; plugins smooth their own params | none |
| Plugin params driven by a cable (an LFO into a plugin knob: `pluginKernel`, no ramp; found re-checking main 2026-12-10) | one point per block at frame 0: sample-and-hold at 750 Hz | would be 188 Hz | yes for a plugin that does not smooth | **points every 64 frames** (`kPluginParamStride`, PluginParamPoint::offset; HostedPlugin merges them with the notes in time order): what 64-frame calls get; knobs (block constants) only at 0 |
| MT worker dispatch (MT.1) | one task-graph dispatch per block (≤ 2 wakes) | one per 256 block (four per split block); units still touch only their own memory | no (scheduling, not signal) | none |
| MTS-ESP tables (master) | per block | per 5.3 ms | no (clients read per their own block) | none |
| Block adapter / latency / PDC | 64 direct when it divides the buffer, else FIFO +64 | buffer < 256: 64 as before; ≥ 256: the largest divisor in [64, 256] (multiple of 16: 256, 240 for 480, 192 for 384) direct, else 64 as before: no added latency (Q?-PX.8-a); PDC is per unit, independent of the block | — | `engine::engineBlockFor`, chosen at every device (re)open; images 64 / 256 (`engineImageBlockFor`; a change of geometry rebuilds the engine as a rate change does) |
| Offline render (export, freeze, clip waves, note previews) | 64 | 256 (`LinkConfig::blockFrames`) | as a ≥ 256-buffer device plays it; a 64-buffer device differs only by the param stepping above (bit exactness not required) | 256: the speed (S5 row), and the common live case |

Measured (PX.8, tests/app/test_block_size.cpp, check build, against 16-frame blocks): Utility Gain 0 ↔ −24 dB every
62.5 ms: error −40.21 dB @64 / −40.22 dB @256 (gain max deviation 0.152 / 0.152 dB, stepping 0.0025 / 0.0025 dB rms);
Low Pass 200 Hz ↔ 10 kHz every 0.25 s: −51.42 / −51.42 dB; a gain jump off the block grid: 256 = 64 bit for bit, one
split block in 2 s; a synced LFO across a wrap at frame 128 of a 256 block: max |256 − 16| = 0; one note at four
off-grid starts: same onset sample at 16 / 64 / 256, max |256 − 64| 3.1e-5.
Gain (PX.8 re-measured 2026-12-10 on main 49cf8121 + PX.8, release, pq_bench_scenarios, ns per frame at 64 → 256,
2 – 3 runs on a shared machine): session (12 MIDI + 4 audio + limiter) 911 → 733, 888 → 721, 926 → 703, 904 → 693,
897 → 684 (**−19 … −24 %**; @128: −15 %); default 16 tracks × 4 v 378 → 288 (−24 %); heavy/default 64 tracks × 16 v
2234 → 1865, 2258 → 1865 (−17 %); default 16 v 36 → 28; Wavetable 16 v 66 → 57; fx/eq 57 → 37, compressor 46 → 28,
reverb Hall 16 lanes 179 → 108; audio 8 clips Beats 87 → 40; stereo imager on 8 stereo lanes 445 → 264. No gain where
per-voice work dominates: Operator 16 v 96 → 99, 104 → 100, 94 → 105 (±5 %, noise); Operator 16 tracks × 4 v 1040 → 930
(−11 %); audio 8 clips Complex 3013 → 3298, 2080 → 2034, 2432 → 3546 (noise: ±40 % between runs). **Worse** in the
extreme heavy/operator 64 tracks × 64 voices (4096 voices, ≈ 45 % of a core): 9729 → 12589, 9018 → 11866, 9716 → 10740,
10715 → 10842, 9041 → 12343 (+1 … +37 %, median ≈ +25 %; @128 ≈ +5 %): its voice-group buffers at 256 frames leave
the L2 (the per-block saving is small next to its per-sample work). In direct mode a 256 / 512 device buffer's callback
runs 1 / 2 blocks of 256 instead of 4 / 8 of 64, so its load moves by the same ratio. Blocks in which automation moves
(or every block of a program with a cable into a note device) run as 64-frame sub-blocks and cost what 64 costs.

## Results

PX.2 (2026-12-07, ship, same method as §Baseline: own instances, null device, PQ_NO_MIDI, scratch settings / caches,
1280 × 800, median of 9 warm starts after one warm-up). "Before" is PX.0's baseline (load 5 – 10 %); this worker's own
ship build of main 5faaf276 measured 296 / 396 ms at 26 – 34 % load (another worker building), so it is not the
reference.

| Metric | Before | After | Ratio |
|---|---|---|---|
| S1 new project → first present | 257 ms | **203 ms** (min 196, max 209; load 2 – 7 %) | 0.79 |
| S2-app session project → first present | 310 ms | **215 ms** (min 203, max 246; load 2 – 25 %) | 0.69 |
| UI thread work after the Vulkan join (S1) | 70 ms (183 → 257) | 25 ms (178 → 203: swapchain 5, renderer 3, layout + paint 15) | 0.36 |
| `link: audio device manager` | 32 ms (TSC calibration sleep) + 9 ms (tone tables) | 0.8 ms | 0.02 |
| Real audio device + MIDI (WinMM) on, session project | MIDI inputs 57 ms on the UI thread | 0.2 ms (opened after the first frame); 217 ms first present | — |
| X15 exe + DLL load + CRT start / static initialization (S1) | 22 ms not split | 10 ms / 11 – 13 ms | — |

What moved: X4 `engine::startTscCalibration()` in `main()` (a detached thread; `tscFrequencyHz()`'s magic static makes
any earlier reader wait, none is on the audio thread); X5 fonts on the UI thread, then `ShellApp::create` (link,
project, views, audio) before the Vulkan join, swapchain / renderer / scene textures after it; the tone preview's
band-limited tables read one exact sine period at (k·i) mod N instead of 2.6 M sin / cos calls (9 → 0.9 ms, found in the
link phase's leftover); the MIDI ports open in the first `onFramePresented`. The critical path is now the Vulkan worker
alone (vkCreateInstance 118 – 147 ms, vkCreateDevice 36 – 47 ms): the UI thread is done with the shell at 116 ms (S1) /
192 ms (S2-app, Vulkan at 185). X15: the user segment of static initialization (".CRT$XCU": LLVM's registrations, the
VST3 SDK's ≈ 70, ours) is all 11.8 ms; the CRT / STL library segment is < 0.1 ms. Nothing in it is cheap to defer
(LLVM is linked statically; deferring means a DLL), so it is recorded only.

PX.3 (2026-12-07, ship, base = this worker's build of 5faaf276, interleaved with the change):

| Date | Task | Row | Before → after | Notes |
|---|---|---|---|---|
| 2026-12-07 | PX.3 (X1) | S3 session playing, whole process, Auto (4) / 1 thread | Auto 26.8 / 36.5 → **14.8 / 15.0 %** (workers 13.1 / 21.2 → 0.0 %); 1 thread 22.1 / 37.9 → 15.3 / 14.2 % | 2 runs each, interleaved; machine shared (another worker's builds + a running Ableton: base rows inflated, PX.0 had Auto 19.0, 1 thread 13.4). The robust figure: the pool no longer wakes for the session (its serial block ≈ 6 % of the period) |
| 2026-12-07 | PX.3 (X1) | S3b Operator 16 × 4 v, Auto / 1 thread | Auto 22.2 / 22.0 → 13.8 / 18.2 % (workers 10.2 / 9.7 → 0 / 1.9 %); 1 thread 18.5 / 15.7 → 16.4 / 19.0 % | the second "after" ran under a load burst (494 frames): the serial EWMA crossed 40 % and a trial ran, as designed |
| 2026-12-07 | PX.3 (X1) | heavy: new `heavy/operator 64 tracks x 64 voices` (serial 52 % of a core hot, 59 % at cadence), app Auto | base: device 18.8 % + workers 49.2 %; after: device 23.7 % + workers 62.4 % (1 thread: device 72.5 %) | parallel still engages over the load level (tests: "PX.3 deadline load", "PX.3 parallel gate") |
| 2026-12-07 | PX.3 (X8) | S5 hot, ns per frame, 5 interleaved A/B rounds, median (min) | session 1193 (1086) → 1073 (1059); Operator 16 × 4 v 1329 (1223) → 1287 (1255); default 16 × 4 v 479 (457) → 462 (431); Operator 16 v 120 (118) → 126 (123); default 16 v 44.0 (42.6) → 43.4 (42.0) | at-cadence rows too noisy to read on the shared machine (spreads of 40 %). Profile (session, PQ_BENCH_SAMPLE): `sleepReports` 1.8 % → gone, `decideSleep` 3.6 → 1.0 – 2.5 % (what is left is a cache miss on the SegRun / SegSource rows), `resolveGlobal`'s per-frame transport ramp 1.6 % → 0.1 % (`transportRamp`, 4 frames per pass), `decideRamps` 0.4 → 0.02 %; engine share 24.7 → 23.0 % |

PX.4 (2026-12-07, ship, §Baseline method, MAILBOX unless named; base = this worker's ship build of 95bd7599 (before
PX.3: the engine threads differ, the UI thread does not), interleaved with the change, 3 rounds, runs listed in order; load at a run's start / end 0 – 60 %, two runs
touched 100 % at one end — another worker building):

| Metric | Before | After | Ratio |
|---|---|---|---|
| S4 Device view playing, UI thread | 11.6 / 9.2 / 11.7 % (PX.0: 8.7) | **5.5 / 3.7 / 3.7 %**, 999 – 1001 frames | 0.43 of PX.0 |
| S4 whole process | 14.0 / 11.5 / 13.9 % | 7.9 / 5.5 / 5.4 % | 0.47 |
| S4 GPU fragments per frame | 368 k (4 runs), 467 k (2 runs: the scope's state) | **303 – 304 k** (all 6) | 0.82 |
| S4 GPU per frame (runs at the same clocks) | 0.33 – 0.34 ms (draw 0.18 – 0.19 + copy 0.14 – 0.16) | 0.30 – 0.32 ms (draw 0.167 + copy 0.14 – 0.16) | draw 0.89 |
| S3 session playing, arrangement, UI thread | 5.4 / 7.2 / 5.7 % (PX.0: 6.1), 877 – 935 frames | **3.7 / 5.4 / 2.2 %** (2.2 the quiet pair: 2 – 3 % load), 845 – 863 frames (PX.0: 854 – 873) | 0.36 – 0.75 |
| X12 FIFO vs MAILBOX, after, S4 (UI / whole) | MAILBOX 5.5 / 3.7 / 3.7 · 7.9 / 5.5 / 5.4 % | FIFO 3.8 / 3.0 / 3.0 · 8.3 / 6.9 / 6.3 % | UI −20 %, whole +15 % |
| X12, after, S3 (UI; NVIDIA thread) | MAILBOX 3.7 / 5.4 / 2.2 %; 0.08 % | FIFO 2.7 / 1.9 / 1.5 %; **1.47 – 1.53 %** | — |

What moved:
- **The main loop's wait spun** (found by counting loop passes: 933 000 waits for 3 557 frames in one S4 run, ≈ 17 000 a
  second). SDL's `SDL_WaitEventTimeout` pumps, then waits `MsgWaitForMultipleObjects` with what is left of the timeout
  truncated to whole ms: under 1 ms that is 0 and it returns at once, so the last millisecond before every widget
  timer (readout ticks, the Spectrum's ease, the playhead) was ≈ 20 polls through win32u / ntdll — the kernel time
  §Baseline saw as "UI thread kernel 6.3 %". A wake due within 2 ms is now slept for on the pacer's high-resolution
  timer (`kPreciseWait`, commands.cpp); waits drop to 6 400 per run. This alone took S4's UI thread 8.4 → 4.4 % (one
  run each); it applies to every playing view (S3 too).
- **Damage per moved element** (`Face::movedRects`): a panel poll / face clock that moved damaged the whole
  `PanelHost` (the Spectrum's and Oscilloscope's panel bodies, 240 × 190 px); a group panel now reports the elements
  that answered true (and every section sharing their face), each its `Element::liveRects`; an engine section maps
  its face's live rects into the section; the Spectrum's and Oscilloscope's live rects are their plots (labels and
  chips are inside them). The canvas hosts (`pollFaces`, `pumpFaces`) use the same call. Spectrum damage 45 600 →
  31 464 px a frame, the scope's 36 700 → 30 000 (clipped by the row).
- **RealFft on PFFFT** (ordered real transform, split re / im out; n < 32 a direct DFT): `convolve/fft pq` 2048 /
  8192 / 32768 = 1854 / 10 861 / 52 759 ns (CV.1's radix-2: 6035 / 25 595 / 148 319; the deinterleave costs ≈ 40 % over
  raw unordered PFFFT); `scope/frame` tone / noise 94 / 93 µs (OP.6: 125 – 190 / 215 – 332). In S4's samples the
  analysers' FFT went from 0.82 % of a core (`RealFft::forward` + `complexFft`) to 0.12 % (`radf4_ps`).
- **X12 verdict: MAILBOX stays.** FIFO lowers the UI thread by ≈ 0.7 pt in all 6 pairs but adds an NVIDIA driver
  thread (nvoglv64, 1.5 % of a core) that MAILBOX does not have: the whole process is ≈ 1 pt worse, at the same frame
  counts. Input latency / pacing were not the deciding factor.
- Not done, by measurement: caching the faces' static parts — inside a panel the analysers' static layers are three
  rounded rects (not in the samples), and in the canvas they already come from tiles. The remaining S4 fragments are
  overdraw inside the plots (row background, panel plate, face body, display well, the Spectrum's band backdrop, its
  fill) at ≈ 4 per damaged pixel; cutting them needs occlusion culling in the tree's paint (a later task if wanted).
  The copy (X13) is unchanged. Unchanged analysis frames already repaint nothing (`analyse` / `SpectrumPlot::frame`
  compare the feed's end and the drawn levels).

PX.5 (2026-12-07, ship, base = this worker's build of f1497c6f, 5 interleaved A/B rounds, median; rounds 1 – 2 ran at
33 – 41 % load, 3 – 5 at 8 – 18 %). **Repeat measurement first** (a dev-only per-function dump, since removed): the
fixture's 32 units hold 353 generated functions; only 12 (82 ms of 7.7 s of per-function compile) repeat an earlier
unit's IR and none repeat within a unit (buffer offsets and per-track constants differ), so S2 cold cannot gain. In an
edit, the functions holding the changed value change: FmSynth's `level` reparsed → 3 of 12 (45 of 250 ms), a device
knob (a param) → 0, add / remove a device or an equation → all 12 (the layout moves). The edited unit's global effect
chain is one function of ≈ 6000 IR instructions (≈ 60 % of the unit's machine code, the critical path), so the S6 gain
depends on which stage holds the edit. Built: stage codes (a stage or pair function; a stage's ramp-mode functions)
keyed by their own bitcode + options, shared with live images and a 32 MiB recently-used set.

| Date | Task | Row | Before → after | Notes |
|---|---|---|---|---|
| 2026-12-07 | PX.5 (X7) | S6 `pq_bench_project` JIT of the edited unit (642 ops; the edit alternates 0.30 / 0.35) | median **80 → 10 ms** (max 90 → 81) | the first edit recompiles 1 of 6 stage codes, here the global stage (the big one); every later edit finds both values' stage codes (an edit back costs IR generation + keying only) |
| 2026-12-07 | PX.5 (X7) | S6 edit → audible | 2.67 → 2.61 ms | unchanged (interpreter path) |
| 2026-12-07 | PX.5 (X7) | edit kinds (`pq_bench_project --edit-kinds 3`, unedited image alive): FmSynth constant / device knob / add device / remove device / equation | 77.4 → **37.5** (3 compiled, 3 shared) / 77.1 → **9.5** (0 / 6) / 83.8 → 84.5 / 73.7 → 75.7 / 76.6 → 78.6 ms | a structural edit changes every stage: + 1 – 3 % (keying, 6 objects instead of 2) |
| 2026-12-07 | PX.5 (X7) | S2 `pq_bench_jit_cache` 30-track fixture: cold / no cache / warm, wall (worker CPU) | cold 961 (5238) → 972 (5251) ms; no cache 943 (5195) → 1007 (5491); warm 50 (282) → 61 (344) ms | cold unchanged as measured (1 % repeats); warm + 11 ms: 6 JITDylibs per unit to link instead of 1 |
| 2026-12-07 | PX.5 (X7) | largest unit (807 ops) full compile, fresh compiler, 2 × 5 | 113.1 → 115.0 ms | the per-code split keeps the critical path (the global stage alone; its ramp copies are a code of their own) |

PX.7 (2026-12-07, ship, base = this worker's build of 85ed7b0f (PX.5 on main), 5 interleaved A/B rounds, median; rounds
1 – 2 at 0 – 5 % load, 3 – 5 at 15 – 63 % (another worker, the user's Ableton): the quiet pair in brackets). Built: a
global stage above 1200 ≈ IR instructions is cut into part functions (the fixture's effect chain: 4 of 1300 – 1700),
each a stage code with its ramp-mode copies, compiled on up to 4 threads during an edit; parts address the layout tail,
ramp buffers and their own table slots relative to a record from the stage function; constants' patterns through table
slots (aux offsets resolved per image; constants last in aux); LSR off in parts; one lookup links an image's new objects.

| Date | Task | Row | Before → after | Notes |
|---|---|---|---|---|
| 2026-12-07 | PX.7 (X7) | S6 `pq_bench_project` JIT of the edited unit (642 ops) | median **80 → 39 ms**, max 85 → 42 | the first edit's global stage: its part + the stage function, in parallel with the rest of the edit |
| 2026-12-07 | PX.7 (X7) | edit kinds (`--edit-kinds 3`): FmSynth constant / device knob / add effect / remove effect / equation | 41.4 → 38.4 / 10.0 → 10.2 / 91.3 → **41.5** / 82.4 → **45.8** / 85.0 → **40.9** ms | codes compiled / shared: 3/6, 0/9, 5/4, 9/0, 2/7 (before 3/3, 0/6, 6/0, 6/0, 6/0); add / remove effect still recompile every part but in parallel; the equation at the end keeps the parts before it |
| 2026-12-07 | PX.7 (X7) | largest unit (807 ops) full compile, fresh compiler (`--largest 3`) | 115.5 → **61.5 ms** | the critical path is now a part, on 4 threads |
| 2026-12-07 | PX.7 (X7) | `pq_bench_project` per-unit JIT (sequential, 32 units) / its largest unit | 2773 → 1713 ms / 111 → 67 ms | (one compile at a time: the parts run on 4 threads) |
| 2026-12-07 | PX.7 (X7) | S2 `pq_bench_jit_cache` cold, wall (worker CPU) | 1210 (6736) → 1266 (7025); quiet pair 954 / 936 (5320 / 5317) → 958 / 957 (5342 / 5342) | parity: the open is pool-bound (6 compiles at once, no helpers); objects 2592 → 2858 KiB (more, smaller objects); without "pq-no-lsr" it was + 20 % CPU (LSR on the parts) |
| 2026-12-07 | PX.7 (X7) | S2 warm, wall (worker CPU) | 68 (376) → **64 (360)**; quiet pair 74 / 60 (409 / 329) → 58 / 58 (323 / 328) | PX.5's regression (50 → 61, its measurement) is not fully won back: 9 objects per unit instead of 6 – 14 (ramp copies in their part's code, one lookup for an image's objects); a slab memory manager measured no gain (the link, not the memory, costs ≈ 0.4 ms per object) |
| 2026-12-07 | PX.7 (X7) | audio path: fixture JIT steady state (30 split units), ns per block | quiet pair 305 100 / 307 300 → 308 100 / 307 800 (+ 0.5 %) | a call per part per block; constants' pointers loaded from the table at the call |
| 2026-12-07 | PX.7 (X7) | S5 session / Operator 16 × 4 v, hot and at cadence, ns per frame (6 extra interleaved rounds) | session hot 1328 → 1062, cadence 1484 → 1371; Operator hot 1188 → 1189, cadence 1432 → 1425 | within noise (spreads 30 – 50 %; the session has no split stage) |

PX.6 (2026-12-07, ship, X10 / X11; base = this worker's ship build of the base commit, interleaved with each variant,
5 rounds, median (min); the machine was shared throughout — another worker's benchmarks ran in the same hours, a build
and the user's apps at times (load 2 – 100 %): rows are **indicative**, a variant's own row is the comparison that
counts). **Profile first** (`PQ_BENCH_SAMPLE`, 16 000 samples per scenario; `--no-pin` is needed: pinned, the sampler
shares the bench thread's core and gets ≈ 400 samples with a distorted spread): `sineL8` session 11.8 %, default
16 / 64 v 17.0 / 17.9, Operator 16 / 64 v 24.1 / 23.6, Wavetable 16 / 64 v 25.7 / 27.2, Operator 16 × 4 v 16.4, heavy
21.7; `reduceKernel` 5.6 – 8.4; `tuningHz8` 3.5 – 9.2 (all of it the *unmodulated copy* path: its loop reloaded the
In8 fields every frame); EQ in the session `chainLoop<4>` 9.2 + `chainLoopPairs<4>` 2.1 + `runChain` 2.5 +
`svfChain` 1.5 (the 12 MIDI tracks' EQs are mono chains: each band reads the one before, so no call pairs and they
took the generic loop, its per-unit arrays in memory).

| Date | Task | Row | Before → after | Notes |
|---|---|---|---|---|
| 2026-12-07 | PX.6 (X10) | sine in half turns: `fastSinPi(h)` = sin(πh), the magic-number round (k's parity in the mantissa), a degree-4 odd polynomial in t ∈ [−½, ½] (1.33e-7 abs, test sweep); the wavetable sine path (dc + a·sinPi(2r + 2θ)), `sine` (sinPi(2r)) and `sine_hz` (sinPi(phase·2⁻³¹)) on both backends | `pq_bench_dsp` frametable/read L8 (sine) 3.00 → 2.35 ns/frame, atom/sine L8 2.46 → 2.01, atom/sine_hz L8 4.98 → 4.47; scenarios hot: Operator 16 / 64 v −5.0 / −2.8 %, Wavetable 64 v −7.2, default 16 / 64 v −4.5 / −5.3, session −4.4 | 7 FP ops fewer per 8 lanes than sin(2π·x) by the radian route; `WavetablePosState::sineTh` holds 2θ |
| 2026-12-07 | PX.6 (X10) | AVX-512 sine readers (`readFrameTableL1 / L8 (…, wide)`: two frames of 8 lanes / 16 samples per zmm step, the same bits, test), chosen by the kernel lookup from `cpuFeatures().avx512f && .avx512dq` (the coefficient broadcast is DQ) | atom/wavetable_pos L8 (sine) 2.63 → 1.96 ns/frame; scenarios hot: session −6.7 %, Operator 16 × 4 v −4.6, Operator 64 / 16 v −4.2 / −2.3, Wavetable 64 / 16 v −6.5 / −4.0 | a standalone loop of the step: zmm 1.58 vs ymm 2.24 ns per 8 lanes on this i7-11700F; prebuilt code never requires AVX-512 (runtime dispatch only) |
| 2026-12-07 | PX.6 (X11) | mono svf chains as registers (`SingleUnits`, like SW.2's pairs) | session hot −5.3 % (at cadence −10 %); profile `chainLoop<4>` 9.2 → 6.4 % of the session (now ≈ the pairs' cost per unit) | bit-identical (same `step<S1>` per unit, same order) |
| 2026-12-07 | PX.6 (X10) | `tuning_hz` unmodulated copy: one memcpy per output | default 16 v −7.3 %, Wavetable 64 v −4.8, session −2.8 | `tuningHz8` 9.6 → 1.8 % + memcpy ≈ 3.6 % (the copy itself: 4 KiB per group and block) |
| 2026-12-07 | PX.6 | reverted / not built | — | `reduceKernel` 8 frames per step: OP.5's test pins horizontalSum's addition order (and OP.5 measured the same-order form: no gain); its Last-mode loop as gathers + blend: −1 … −3 % (under 3 %); collapsing time-constant Blk tuning inputs to the constant path: not the path taken (the copy is), and its scan cost more; fusing the sine into the JIT stage loop: not built — the step is FP-port bound (≈ 17 µops on ports 0 / 1 per 8 lanes), the store / reload use the idle load / store ports, so only the per-block call would go; OP.7's derived-coefficient pipeline (y = k₀x + k₁ic₁ + k₂ic₂, sections across lanes): changes `step<S>`'s arithmetic for every svf path (interpreter == JIT, ramp segments interpolate the six coefficients), not done; SW.2 already interleaves L / R |
