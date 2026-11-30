# SW.B — engine / JIT / DSP audit (2026-11-30, on origin/main a88315a5)

An audit only: nothing here is fixed. The prototypes I measured (SW-B-04, SW-B-05) were reverted before this commit.
Severities: crash / bug / rt-safety / perf / cleanup. "core-structure: yes" means the fix changes the data model or a
core structure, so it needs the user's yes first. Perf numbers come from `ship` (LTCG) on the i7-11700F, 64-frame blocks
at 48 kHz unless noted. The machine was shared with another agent's build (system load 2–21 % during the runs).

## Baseline

**`./scripts/build.ps1 -Full`: 94/94 passed on the first run** (build plus tests 768.5 s, tests 490.8 s). No failures,
so nothing needed a re-run. None of the known load-sensitive tests failed this time.

**Benchmarks against bench/RESULTS.md.** Medians, ns per frame (the bench prints ns/block; divided by 64). Reference
rows: OP.5 2026-11-24 and FD.6 2026-11-28 (Reverb).

| Scenario (pq_bench_scenarios) | recorded | now | Δ |
|---|---|---|---|
| synth/default 1 voice | 27.2 | 35.1 | **+7.9** |
| synth/default 64 voices | 53.8 | 60.8 | **+7.0** |
| synth/operator 1 voice | 74.0 | 77.7 | +3.7 |
| synth/operator 64 voices | 160.3 | 160.6 | 0 |
| synth/wavetable_synth 1 / 64 | 50.6 / 110.2 | 55.4 / 112.1 | +4.8 / +1.9 |
| fx/none | 27.9 (FD.6: 28.4) | 34.9 | **+6.5 … +7.0** |
| fx/eq | 49.5 | 55.6 | +6.1 |
| fx/delay_tap | 33.7 | 40.4 | +6.7 |
| fx/reverb Room 8 / Hall 8 lanes | 110.0 / 121.1 | 117.4 / 128.7 | +7.4 / +7.6 |
| fx/reverb Room 16 / Hall 16 lanes | 190.7 / 215.1 | 198.6 / 221.1 | +7.9 / +6.0 |
| fx/eq x8 in series | 186.2 | 189 (3 runs 189–194) | ≈ 0 |
| session/12 midi + 4 audio + master limiter | 1075 | 1064 (3 runs 1064–1087) | 0 |

So every project now pays a constant ≈ 400–500 ns more per 64-frame block. Per-voice and per-effect costs did not
change. The extra cost is SW-B-03 (`ClipPlayer::renderRest`, added by MT.6). In absolute terms it is 0.03 % of a core,
but it adds 20–28 % to a light one-track project.

Other suites:
- **pq_bench_mt** (µs/block, 3000 blocks; recorded MT.5 → now):
  - fixture30, 1 thread back-to-back: 375 → 377
  - fixture30, 4 threads back-to-back: 118.5 → 126 (loaded run)
  - fixture30, 4 threads paced: 172.9 → 174 / 173 (two quiet runs; a first loaded run gave 204)
  - fixture30, 4 threads paced 1024: 127.7 → 128.6
  - tracks64, 4 threads back-to-back / paced: 104.4 / 157.4 → 108.4 / 170.9 (loaded)
  - mt/dispatch paced, 16 tasks: 1.7 / 3.1 / 3.3 µs → 1.8 / 3.6 / 3.6 µs at 2 / 4 / 16 threads
  - The paced rows are bimodal (min ≈ 117, median 174): this is the known wake cost. No regression found.
- **pq_bench_jit_cache** (30-track fixture): 32 units compiled, median 190 ms per unit, 5969 ms in total (recorded
  169–210 / 5250–6640). A warm open takes 23 ms (recorded 21–24). 0 of 1,024,000 samples differ. Unchanged.
- **pq_bench_dsp**:
  - svf lowpass s1: 2.14 ns/sample at L1, 3.75 ns/frame at L8 (OP.3 recorded 2.64 / 4.80). Better.
  - warp/complex 307 (recorded 300–313); warp/beats 1.18 (1.04); arp rows within ±3 % of AR.3. Unchanged.
  - The `plugin 16 fx` row is no longer a valid measurement: see SW-B-10.
- **JIT compile time**, measured with pq_bench_module_switch stages (ship, cold, no cache):
  - Reverb N 8→16 (Hall, 1830 ops): JIT 143–145 ms, of which machine code is 99–106 ms; front end 3.0 ms; the UI thread
    6.9 ms.
  - Reverb Hall→Plate at 16 lanes: 120–122 ms. Matrix 4 stages at 16 lanes: 66–69 ms. A cache hit takes 0.2–1.1 ms.
  - The FD.12 spread end drags are param writes, so they never compile. Spread shape and seed changes do recompile:
    SW-B-09.

**OP.8 leftovers:**
- The re-run of the scenario tables is above.
- OP.7 is SW-B-04, now measured.
- **The direct `drawWaveform` 2.0× note is UI code** (src/ui/src/waveform.cpp:755; called from audio_paint.cpp:268,
  audio_clip_view.cpp:758, sampler_face.cpp:615, browser_parts.cpp:721). The arrangement mostly draws cached
  `rasterWaveform` tiles, so the direct path runs only on clip-editor / face / browser repaints: about 56 µs per
  full-width 2560-px clip (WF.2 row). Left to SW.A (UI). It is not on any audio path.

## Findings, sorted by value

### SW-B-01 · crash · plugin hosting — the audio thread can call a freed plugin slot after 30 s
- **Evidence.**
  - `src/engine/src/image_host.cpp:871` copies a raw pointer into the image when it is built:
    `pi.slot = resources_->plugins[op.resource].load(...)`.
  - The slot belongs to `HostedPlugin`. `PluginPool::retire` (`src/app/src/plugin_pool.cpp:206-214`) moves the plugin
    into `graveyard_`, and `buryOld` (`plugin_pool.cpp:155-157`) deletes it purely on a timer:
    `now - b.since >= kGraveyardSeconds` (30 s, `plugin_pool.h:62-64`). The header assumes "images are rebuilt by then".
  - Two paths break that assumption:
    - **(a)** A compile that follows the plugin's removal fails. `update()` is all-or-nothing
      (`project_compile.cpp:783-788`), and a failed compile keeps the earlier compile's schedules running
      (`project_link.cpp:2465`). The old image then keeps calling `PluginSlot::process`, which reads `busy_`,
      `suspended_` and `doneTime_` on freed memory 30 s later.
    - **(b)** The audio device stops for more than 30 s with a swap queued. The outgoing image's crossfade twin call
      then runs on resume.
  - Every other resource kind is held by the image through `keepAlive` (`project_link.cpp:570-589`). Plugins are the
    only exception.
  - The RT/MT pass and the JIT pass found this independently.
- **Fix.** Put a `shared_ptr` to the `HostedPlugin` (or to its `PluginSlot`) in the image's keep-alive list, and free
  graveyard entries when the last holder goes, not on a clock.
- **Test.** Inject the pool's clock. Retire a plugin, force the next compile to fail, advance 31 s, process one block
  under the RtScope / page-heap build.
- **Size** S–M · **core-structure: no**

### SW-B-02 · bug · plugin hosting — VST3 plugins get the engine's uptime as their song position
- **Evidence.** `src/plugins/src/hosted_plugin.cpp:243`: `b.transport.samplePos = c.ctx->sampleTime;`.
  - `ProcessContext::sampleTime` counts "engine frames before frame 0 of this block" (`program_image.h:119`). It is
    monotonic; it is not the timeline position.
  - `vst3_instance.cpp:617` sends it on as `projectTimeSamples`, and VST3 has no flag to mark that field invalid.
  - Plugins that sync to the sample position (tempo-synced delays and LFOs, loopers, step sequencers) see a position
    that never resets on locate or loop and is not 0 at the song start.
  - CLAP is not affected: it only sends `song_pos_beats` (`clap_instance.cpp:615`).
- **Fix.** Put the block's song sample position in `TransportSnapshot` (the first Song `TransportRun.pos`, the same
  mapping `Engine::probe` uses) and pass that. Consider also `kCycleActive` with the loop range.
- **Size** S · **core-structure: no**

### SW-B-03 · perf (regression since MT.6) · engine — `ClipPlayer::renderRest` scans all 512 slots every block
- **Evidence.**
  - The sampling profile of `fx/none` (PQ_BENCH_SAMPLE, 15,994 samples) puts **18.35 % in
    `ClipPlayer::renderRest`**, on a MIDI-only project with no clips.
  - In the disassembly, the hot instructions (0x…b73–0x…ba9) are exactly the slot loop at
    `src/engine/src/clip_player.cpp:422-425`. It runs over `cfg_.slots` = `ProjectLink::kEventSlots` = 512, reloads
    `busy_` / `imgMask_` through `this` on every iteration (aliasing), and tests `hasTask[k]`.
  - That is ≈ 410 ns per block, which matches the uniform +6 … +8 ns/frame in the Baseline table. `renderRest` was
    added by MT.6 (02747365) and is called from `engine.cpp:133` every block.
- **Fix.** Keep a 512-bit "concerned" set: `imgMask_` (it already changes only when the image pair changes) OR'ed with
  `busy_` (which changes only in `replay`). Iterate its set bits minus the `hasTask` bits: 8 words per block. The same
  applies to the `imgMask_` rebuild at :416, which can be built from the images' slot lists.
- **Expected.** fx/none 34.9 → ≈ 28.5 ns/frame (−18 %); every project −400 ns per block. This is an upper bound from
  the measured share.
- **Bench.** `pq_bench_scenarios --filter "^fx/none$|^synth/default 1"`.
- **Size** S · **core-structure: no**

### SW-B-04 · perf · DSP / schedule — OP.7 measured: an EQ's SVF sections in one loop are 2.9× faster
- **Evidence.** The prototype bench on origin/task/OP.7-svf-interleave, built in ship on this main.
  `pq_bench_dsp --filter svfproto`, 21 repeats, ns/frame of a 4-band stereo EQ (8 one-stage sections, param rate):

  | variant | ns/frame |
  |---|---|
  | 8 kernel calls (today's schedule) | 17.48 |
  | one loop, scalar (8 recursions overlapped) | 13.62 |
  | **one loop, L/R as a 2-lane vector per band (same arithmetic)** | **6.09** |
  | one loop, 2-lane, y = K·x + α·ic1 + β·ic2 (rounding differs) | 5.75 |
  | states in registers, 2-lane, y = Kx + S | 4.27 |
  | kernel called frame by frame | 133.8 |

  An EQ now costs 20.7 ns/frame in the engine (fx/eq − fx/none). Its passes are the 17.5 ns of that.
- **Expected.** The 2-lane form saves ≈ 11.4 ns/frame per stereo EQ, about −55 % of an EQ. fx/eq x8 would go from
  189 to ≈ 98 ns/frame. Kx+S saves a further 0.3–2 ns per EQ at the price of bit changes, which are allowed
  (bit-exactness is not required).
- **Fix.** Use the plan's form: a multi-section `svf` kernel that the schedule forms from adjacent param-rate `svf` ops
  (the L/R pair of a band as 2 lanes, the bands chained in one frame loop). Ramping or audio-rate cutoffs keep today's
  path. Verification: the interpreter == JIT corpus, the EQ goldens.
- **Files.** `src/graph/src/schedule.cpp`, `src/dsp/src/kernels_svf.cpp`, `src/engine/src/interpreter.cpp`,
  `src/jit/src/codegen.cpp`.
- **Size** M · **core-structure: no**. It is a schedule / kernel change; the document model is untouched.

### SW-B-05 · perf · DSP — mono split delay reads run scalar per frame; prototyped, 3–4× faster
- **Evidence.**
  - In `src/dsp/src/kernels_memory.cpp:175` the 8-frames-per-gather path is taken only when `kWrite`. The read-only
    kernels (`delay*:read`, used by every sub-blocked feedback loop) fall to the per-frame S1 loop at :216.
  - A read-only call has even less reason than the combined atom to go frame by frame: it writes nothing, and the
    taps it reads are the same either way.
  - Prototype (10 lines: the same chunk loop without the write half; linear, cubic and whole, not allpass), A/B
    interleaved twice, ship, ns/sample at L1:

    | kernel | before | after |
    |---|---|---|
    | delay:read | 1.86 | 0.61 |
    | delay_cubic:read | 4.84 | 1.21 |
    | delay_whole:read | 1.15 | 0.33 |

  - Unchanged: delay_fade:read 20.1 (its bench drives the glide path, not `Plain`) and the write atoms.
  - `pq_tests_dsp` (default tier) passed with the prototype.
- **Expected.** About 1.3–3.6 ns per mono line-sample in sub-blocked loops: comb, Karplus, the Delay Tap's line if it
  is mono, FD.1 loops. Loops scheduled per sample (sub-block 1) gain nothing. The whole-engine gain is not measured;
  check `pq_bench_jit fd1b` and `pq_bench_scenarios --filter fx/delay_tap`.
- **Fix.** Add the read-only chunk loop next to the existing one. Also take the chunk path for
  `delay_fade:read`'s at-rest `Plain` call.
- **Size** S · **core-structure: no**

### SW-B-06 · perf · lowering — cable amounts and ranged value blocks are written into the patch as param defaults
- **Evidence.**
  - `src/document/src/lower.cpp:3440` writes the cable's amount as the param default:
    `ir.param("w" + id, w.wire->amount, -1.0, 1.0, …)`.
  - `lower.cpp:3530-3531` does the same for a ranged value block (FD.3):
    `ir.param("d…__value", paramValue(…), c->min, c->max, …)`.
  - Moving either is a Param edit, so nothing is re-lowered, and `lowered_` refreshes only on a compile
    (`project_link.cpp:2770`).
  - On the next structural edit anywhere, the dirty test (`project_link.cpp:2593-2599`) compares whole patches.
    `ParamDecl ==` includes `defaultValue` (`graph/types.h:113-119`), and `unitHash` hashes it too
    (`graph/src/project.cpp:528-531`).
  - So every track whose cable amount or value block moved since the last compile is recompiled as well: a new
    interpreted image, a hot swap (possibly a crossfade), and a background JIT compile that also misses the cache
    (SW-B-07). That is 35–190 ms of JIT per unit (Baseline).
  - Both values reach the engine as project params anyway (`lower.cpp:4033`). The tuning params already use fixed
    defaults for exactly this reason (`lower.cpp:3822`).
- **Fix.** Use a fixed default (0, or the declared default) for both.
- **Test.** Change a cable amount on track B, then make a structural edit on track A. The dirty set must be {A}, and
  `update` must report B unchanged.
- **Size** S · **core-structure: no**

### SW-B-07 · perf · JIT cache — the key hashes param defaults and ranges, which the generated code never reads
- **Evidence.**
  - `src/jit/src/cache.cpp:224-226` hashes `defaultValue`, `hasRange`, `rangeMin` and `rangeMax` for every param.
  - `grep defaultValue|rangeMin|hasRange src/jit/src` finds nothing outside cache.cpp. The code loads the param pattern
    from aux memory, and the host fills defaults and clamps from its own schedule (`image_host.cpp:688-697`), the way
    `External::clip` is already excluded.
  - Units that differ only in defaults therefore never share code, memory or a disk entry.
- **Fix.** Hash only `kind` for params, then bump `kFormat`.
- **Test.** Two schedules that differ only in one default: the second compile reports `Source::Memory`.
- **Size** S · **core-structure: no**

### SW-B-08 · perf · JIT — "quick first" doubles the compile work for units whose voice stage is small
- **Evidence.** `Compiler::compileGuarded` (`src/jit/src/compiler.cpp:483-500`) compiles a groups-code image first
  whenever pairs are planned, then the final pairs image. Measured with pq_bench_module_switch stages, ship:

  | unit | quick first | final |
  |---|---|---|
  | Reverb Hall→Plate, 16 lanes | 122.1 ms | 120.0 ms |
  | Reverb N 8→16 | 145.2 ms | 143.0 ms |
  | Reverb, 8 lanes | 86.1 ms | 86.9 ms |
  | Matrix 4 stages, 16 lanes | 67.6 ms | 69.0 ms |

  On a default-instrument track with a big global effect, the quick image is not quicker. The background JIT does both,
  so the final image arrives ≈ 2× later and the link swaps twice. Q111's gain was measured on FM units, where the
  voice stage dominates.
- **Fix.** Plan the quick image only when the voice stages' share of the unit is large (e.g. voice ops / all ops > ½,
  or an estimate from `pairPlan`); otherwise compile the final image directly.
- **Size** S · **core-structure: no**

### SW-B-09 · perf · document — changing a spread's shape or seed recompiles the unit
- **Evidence.** `src/document/src/apply.cpp:2253-2258` (`constants = spread && (Shape || Seed)` → Structural);
  `lower.cpp:2662-2675` bakes `spreadFraction(…)` into literal packs.
  - Stepping through seeds costs one debounced unit recompile per value: 35–190 ms of JIT plus an interpreted swap.
  - The spread's end points (FD.12) are already param writes.
- **Fix.** Make the N per-lane fractions root params (`…__sp_t<i>`) that the link computes on the host and writes, as
  it already does for the ends.
- **Size** M · **core-structure: no**. Lowering and params only.

### SW-B-10 · cleanup · bench — `pq_bench_dsp plugin 16 fx` measures a pass-through since VP.13a
- **Evidence.**
  - Now: `plugin 16 fx` 585 ns/block against `plugin direct 16 fx` 16,978 ns. VP.4 recorded 23.1 µs against 21.2 µs.
  - `PluginSlot::process` (`src/engine/src/plugin_slot.cpp:40`) treats a call with `doneTime_ == ctx->sampleTime` as a
    second caller in the same block and passes through. The bench (`bench/dsp/bench_plugin.cpp:41`) never advances
    `pc.sampleTime`, so only the first call reaches the plugin.
  - The VP.4 row is still valid, because it predates the change. The row cannot catch a future regression in the slot
    path.
- **Fix.** Add `pc.sampleTime += kFrames` in the measured lambda.
- **Size** S · **core-structure: no**

### SW-B-11 · perf (low) · clips — fade and crossfade envelopes compute double transcendentals per sample
- **Evidence.** `src/engine/src/clip_player.cpp:1134-1146` → `clipEnvelopeShape` (`pq/core/clip_envelope.h:39-47`).
  Inside a fade window this is `expm1` ×2 or a double `sin` / `cos` plus 1–4 divides per frame, roughly 100–200 cycles.
  That is more than the sinc read it scales (10–20 ns per stereo frame, OP §5).
- **Scope.** It costs only inside non-flat windows: long user fades and crossfades. Declick-only clips skip it.
- **Fix.** Per piece, use a geometric recurrence for the exponential curves, as `AutomationRenderer::renderOne`
  already does at automation.cpp:197-206. Use a rotation recurrence for sin/cos and hoist the reciprocals.
- **Measure.** Add a long-fade row to bench_playback.cpp first; no existing bench covers it.
- **Size** S–M · **core-structure: no**

### SW-B-12 · perf (low) · DSP — a watched voice-group signal tap sums its 8 lanes with a serial scalar loop
- **Evidence.** `src/dsp/src/kernels_signal_tap.cpp:38-40`: `for (l < kGroupLanes) s += x[l];`. That is 8 dependent
  adds per frame per channel. `VoiceEngine::mixOutputs` already uses the transposed 8-frame sum
  (`voices.cpp:1699-1710`).
- **Expected.** ≈ 1–1.5 ns/frame per watched voice-group tap. It applies only while a face is watching.
- **Fix.** Use the same transposed sum.
- **Measure.** Add an L8 watched row to bench_atoms first.
- **Size** S · **core-structure: no**

### SW-B-13 · perf (unmeasured) · DSP — a delay with a constant time redoes block-invariant work per frame
- **Evidence.** `kernels_memory.cpp:107-110`: the cubic `hermite(…, fr)` runs per frame although `fr` and `n` are
  constant for a Spl time. Four per-block FIR weights would do. With the mono Spl case and no wrap, the taps of 8
  frames are contiguous, so plain loads could replace gathers.
- **Expected.** Unknown. The Delay Tap costs 6.7 ns/frame in total, so the ceiling is small.
- **Measure.** `pq_bench_dsp --filter "delay_cubic \(spl delay\)|delay_fade \(spl delay, at rest\)"` with a prototype.
- **Size** S–M · **core-structure: no**

### SW-B-14 · cleanup · JIT — `try_lock` on a `shared_mutex` the same thread already holds shared
- **Evidence.** The `CodeReleaser` calls `s->llvmGate.try_lock()` (`src/jit/src/compiler.cpp:309`). It is reached
  while this same thread holds the gate shared in `Compiling`: from `liveCode.reset()` and from a rejected disk entry's
  return.
  - MSVC's SRWLOCK returns false there, so this works today. The standard says it is undefined behaviour.
- **Fix.** A thread-local "compiling" flag; when it is set, the releaser parks the code directly.
- **Size** S · **core-structure: no**

### SW-B-15 · cleanup · engine / document — dead and wasted paths
- `BackgroundCompiler::isRunning` (`src/engine/src/background_compile.cpp:45`) has no callers and reads `running_`
  without the mutex. Delete it.
- Two Structural edits change nothing the engine compiles: a plugin's pitch-out mode (applied by `PluginPool::sync`,
  `plugin_pool.cpp:256`) and group legato / glide (stored only, IG.4). The patch comparison stops them recompiling, but
  each still costs a full project `doc::lower` on the UI thread (≈ 1–7 ms in the module_switch rows). Make them
  Param-class or document-only.
- **Size** S · **core-structure: no**

## Checked and clean (no finding)
- **RtScope coverage.** Every RT class in src/engine, src/plugins and src/dsp has an RtScope allocation-trap test,
  including the recent ones: `PluginSlot` / `HostedPlugin` / VST3 / CLAP process, `PitchOut`, `MtsTables`,
  `LiveInput`, `CaptureFifo`, `Recorder`, note stages, arp, `PreviewPlayer`, `Metronome`, `AudioWorkers`,
  `StretchPool`.
- **AudioWorkers.** Tagged ready words, `remaining_` as the last access, the park/wake handshake on `blockSeq_`. The
  only syscall is `WakeByAddressSingle`. Workers open `DenormalGuard` + `RtScope`. `TaskGraph::rank` sorts in place,
  every `kRankEvery` blocks.
- **Denormals / MXCSR.** Device callbacks, offline render and workers flush denormals. `PluginCallGuard` restores
  MXCSR around exactly the plugin call and suspends the trap.
- **Handovers.** The seqlocks (`MtsOutput`, `CaptureRing`), the `MtsTables` epoch, `PreviewPlayer` using_ / acked_,
  and the `PluginSlot` busy / suspended Dekker pair have correct fence order.
- **MT contract.** `LiveInput::emit` touches only its own slot's entries, `ClipPlayer` keeps stats per worker and folds
  them serially, `fadingNow_` uses `atomic_ref`, `DelayLine` is alignas(128) and `WorkerLocal` alignas(64). No task
  writes outside its unit.
- **Statics.** Every `lint-static-ok` is off the audio thread or initialised before main. The thread_locals are
  per-thread by design. `pq_lint_statics` passes (part of -Full).
- **Numbers.** No literal ticks (only `kPpq = 221760`), no float oscillator phase state, and the JIT runtime has no
  state.
- **Interpreter vs JIT.** The inline elementwise ops match the kernels expression for expression (NaN rule for
  min / max, Frac, Mod, Mux…). Plugin / Reduce / Send call the same host kernels in both back-ends. Plugin ops are
  refused per voice, in delay-free loops and in oversample regions.
- **JIT memory.** Code is shared per key and freed via `removeJITDylib` when the last image goes. The disk cache is
  LRU, and LLVM OOM poisons the session instead of crashing. The cache key covers CPU, features, LLVM, the exe hash,
  voice code, opt level and layout; nothing that changes code is missing from it.
- **MTS-ESP.** Engine side only. Lowering, codegen and the interpreter do not read it.
- **DSP hot paths.** Already specialised: phasor / sine / noise, gain and ramp closed forms, voice glides row-wise,
  transposed voice mix, follow / mean, oversample, granular (transcendentals per grain), sampler read, automation
  recurrence.
