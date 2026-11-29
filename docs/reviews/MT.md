# MT.4 review: the multithreaded engine (MT.1 + MT.1b), main at bbcb8135

Scope: `git diff c2133b8d..bbcb8135 -- src include tests bench`; docs/plans/MT.md, PROGRESS MT.0–MT.1b, Q316–Q318,
ARCHITECTURE "2. Threads", CLAUDE.md rule 2. Read-only, nothing built or run (the orchestrator's `-Full` was running).
**CONFIRMED** means I traced it in the code; **PLAUSIBLE** means the mechanism is real but I did not measure its impact.

## Verdict
The scheduler core is correct. I traced the memory ordering of the ready words, the counters, the block tag, late
workers, graph reclamation and shutdown, and found no race (see "Checked and sound"). The risks are elsewhere:
(1) the audio thread's wait on a *started* task has no bound and nothing guards the tail latency. That matters
because pqdaw's workers sit at priority 15 under MMCSS threads, including Ableton's, which the user runs alongside.
(2) The determinism oracle does not run automatically on "every engine / playback / render test project", although
plan item 6 says it does. (3) A few efficiency leaks: workers spin through serial tails, the trial verdict is never
revisited, and the clip player is in the serial preamble.

## High

**H1 — The audio thread can spin with no bound on a preempted worker, and nothing guards the tail (RT). PLAUSIBLE
impact, CONFIRMED mechanism.**
`AudioWorkers::work` (src/engine/src/audio_workers.cpp:199-205): the caller spins with `_mm_pause` until
`remaining_ == 0`. A task that has started cannot be taken back. The workers are `THREAD_PRIORITY_TIME_CRITICAL` in
a normal-class process (base priority 15; audio_workers.cpp:280). The WASAPI caller is MMCSS "Pro Audio"
(wasapi_device.cpp:685, realtime band), and ASIO drivers' threads usually are too. Any MMCSS thread of another
process at priority 16–31 preempts a worker that holds a task, while our MMCSS caller burns its own core waiting.
Ableton's audio and worker threads, browsers and Discord all fall in that band. Q316's "busy" measurement used a
*normal-priority* hog only, so it never tested this case.
The trial gate (project_program.cpp:2100-2121) judges the **mean** of 16 blocks and never the p99 or a deadline.
Rare multi-millisecond stalls therefore never push the graph back to serial.
Fix:
- (a) Re-run the Q316 bench with an MMCSS neighbour (two "Pro Audio" spinners).
- (b) Add a cheap deadline guard. `callerWaitTicks` already exists, so per block compare the graph's wall time with
  `max(serialWall_ × 2, budget)`. When it is exceeded, count a "late" block (stat), and after k late blocks in a
  window go serial for `lossBlocks_`, as a lost trial does.
- (c) If (a) shows preemption, have the workers join MMCSS with the driver thread's task index
  (`AvSetMmThreadCharacteristics` + `AvSetMmThreadPriority`), or offer that as an option.
- (d) PLAUSIBLE: Windows 11 power throttling (EcoQoS) applies to non-MMCSS threads of a background or occluded
  window. Opt the workers out with `SetThreadInformation(ThreadPowerThrottling)`. It is cheap and one-time.

**H2 — The oracle is not wired to "every engine / playback / render test project" (contract enforcement). CONFIRMED.**
- tests/app/test_parallel_playback.cpp:36-58, 97-107 globs `project.pqd` fixtures. Each render starts at tick 0, lasts
  1 s and has no edits. It runs with `jit = false` and `compileThread = false`, so only interpreted images are tested.
  The app's default backend is the JIT.
- tests/engine/test_parallel.cpp is a hand-written list of scenarios. Its rig uses the default `UnitBackend`
  (interpreter) and no block hook. Its event sources are `NoteListSource`, not `Engine::onSlot`.
- Every other render or playback test runs with `LinkConfig::parallelMinMicros = 50` and a non-chaos pool
  (project_link.h, `offlineWorkers{.threads = 0}`). Test projects below 50 µs per block therefore never reach the
  pool, and their hash or golden checks prove nothing about the parallel path.
- Not covered under the pool anywhere:
  - JIT images and their runtime helpers
  - edits or publishes during playback through the app path
  - automation during a render
  - recording and the recorder's capture
  - live input, audition, arpeggiator and note stages (the last three are protected only by Q318's single events
    task: if task 0 is ever split, nothing catches a race)
  - tempo changes and Complex clips

Cheapest fix: a test-build default that puts every render on the parallel path in chaos mode. For example, the test
helpers (or `PQ_TEST_PARALLEL=1` read by `LinkConfig` / `ProjectConfig` defaults under `PQ_TESTING`) set
`parallelMinMicros = 0` and `offlineWorkers = {threads = 2, chaosSeed = <per-test>, chaosMaxDelayMicros = 20}`.
Every existing golden, hash or expected-value check then becomes an oracle against its serially recorded
expectation, with no new scenarios to write. Add one JIT variant of the fixture oracle: settle the compile first,
then render.

## Medium

**M1 — Pool workers spin through the rest of the block (CPU, SMT interference). CONFIRMED.**
audio_workers.cpp:199-205: a pool thread that finds nothing ready keeps spinning in `work()` until the block ends.
In a typical project the last tasks are a serial tail (groups → master chain → output), so `want − 1` threads burn
cycles for the whole tail. A spinner on the caller's SMT sibling also slows the tail itself. The cost is paid every
parallel block, and the user runs Ableton beside it.
Fix (free and exact): leave `work()` when `remaining_ == 1`, because nothing can become ready again. Better: at
`rank()`, record the rank from which the rest of the graph is a chain, and leave once every unfinished task is at or
after it. The idle loop in `workerMain` then spins or parks as it already does.

**M2 — Once a trial wins, the pool is never re-judged. CONFIRMED mechanism, PLAUSIBLE impact.**
project_program.cpp:2092-2093: a trial starts only on a serial → parallel transition. `judgeTrial` stops after
`kTrialBlocks` (line 2107). It also returns *without a verdict* when `serialWall_` is stale or zero (line 2110), and
that counts as a win. A topology or graph switch resets `serialUntil_` but does not start a new trial
(maybeSwitchTopology, line ~1484). A project whose load shifts later (for example toward voices16's few-heavy-units
shape, the case MT.1b measured as a loss) stays on the pool while the cost gate passes. MT.1b says that gate is
unreliable (cold costs).
Fix: start a new trial at every graph adoption (`adoptGraphs` / `maybeSwitchTopology`) and every N blocks (for
example 2^16), running a few serial blocks first to refresh `serialWall_`.

**M3 — The clip player renders in the serial preamble (Amdahl). CONFIRMED.**
The hook runs first in the preamble (project_program.cpp:2007). The call chain is `Engine::onHook` →
`Timeline::process` (timeline.cpp:1306) → `playBlock` → `clips_->play` (timeline.cpp:1184). That renders every audio
clip, including Complex / Complex Pro phase-vocoder stretching, before any unit can start. For audio-clip projects
this is probably the largest non-unit cost, and MT.0 counted it as serial.
Fix (MT.2 / MT.3 scope): one task per clip slot (or per stretching voice group), with an edge to each unit that
reads `clipIn` slot k. The task graph already accepts new task kinds.

**M4 — The events task is a serial head of every voice unit (Q318). CONFIRMED.**
makeGraph (project_program.cpp:1101-1103). With a hook, the events task precedes only voice units and effects run
beside it, which is fine for plain timelines. With arpeggiators or note stages it sits on the critical path of
every instrument. Its cost is ranked, so the scheduler does start it first.
Fix when it shows up: per-slot audition lists, a per-slot retire ring, and a slot-filtered `LiveInput::emit`, then
one events task per slot.

**M5 — The gate reacts late to a load onset (RT risk exactly at the burst). PLAUSIBLE.**
Costs are sampled one block in four (`kMeasureEvery`), the graph is ranked once every 16 blocks (`kRankEvery`), and
the trial takes another 16. A quiet project has idle units costing about 0, so its gate is closed. When a dense
passage starts, the burst runs serially for up to about 16 blocks (about 21 ms at 64 frames), and that is when the
serial path can miss the deadline.
Fix: in `judgeTrial`'s serial branch, if a block's wall time exceeds `parallelMinTicks_` by some margin (for example
2× the EWMA) while the gate is closed, set `rankIn_ = 0` and force `measure_` on the next block.

**M6 — No check-build ownership tag (plan item 6, "if cheap"). CONFIRMED absent.**
Reads are checked at publish (`coveredLocked`, project_program.cpp:605, 1263). Writes are structurally confined to
`ownChannels_`. Nothing catches side channels: a static, a cache inside a resource, or a resource exposing another
unit's buffer.
Cheap partial fix: a tools/ or test-time grep lint that rejects non-const namespace-scope or function-static
variables in src/dsp, src/runtime and the JIT runtime helpers, with an allowlist for the existing lazy tables
(resample.cpp, tables.cpp, image_host.cpp: all off-thread).

## Low
- L1 (CONFIRMED, harmless): the `woke` flag stays set after a spurious `WaitOnAddress` return
  (audio_workers.cpp:295-318). A worker that then spins into the next block fans out extra wakes. If a wake reaches a
  thread between `parked_++` and `WaitOnAddress`, that thread's fan-out is lost, so the block gets fewer helpers than
  `want`. Neither affects correctness.
- L2 (PLAUSIBLE): `interval_` (audio_workers.cpp:233-237) averages the short gaps inside a callback with the long gaps
  between callbacks. After the last block of a multi-block callback, `nextBlockAt_` is therefore too early, and
  workers spin up to about 2 × `spinMicros` before parking. Fix: update the EWMA only on `more == false` blocks.
- L3 (CONFIRMED): `settleOffline` calls `Engine::renderOffline` once per 10 ms chunk. Each call runs `setWorkers`
  twice (mutex, trial and rank reset), so a trial never reaches 16 blocks and the graph is re-ranked every chunk.
  Harmless offline, but a waste. Set the pool once per link.
- L4 (PLAUSIBLE): the offline pool uses every logical core at normal priority and lives as long as the Engine. Any
  offline render that runs while the device plays (settle, preview) competes with the UI and the compiler.
  Consider `logical − 2` or below-normal when a device is live.
- L5 (CONFIRMED): no consumer drains the workers' `RtLog`s (no `workers_->log` / RtLogger in src/app), so the
  "no time-critical priority" message is lost. Attach them to the app's RtLogger.
- L6 (PLAUSIBLE): `makeGraph`'s `storeOf` is a linear scan over every store for each own channel, plus an
  `unordered_map` per publish. That is O(channels × buses) on the edit path for big projects. Use a channel → store
  index built with the topology.
- L7 (PLAUSIBLE): workers have no ideal processor or affinity, so the scheduler can place two of them, or one beside
  the caller, on SMT siblings of one core. `SetThreadIdealProcessor` on distinct physical cores is a one-time call.
- L8 (note): the oracle's reference is the *new* serial path. Semantic drift from before MT is invisible to it. For
  example, events are now gathered before every voice unit instead of in run order. I found no event source that
  reads a same-block bus (`busValues_` are one block late), so this is fine today.

## Checked and sound (CONFIRMED)
- **Ready words / tag**: `take()` compares the full 64-bit word (tag + bits) in its CAS, so a late worker cannot take
  a task of the next block. At a block's end every bit is 0, so stale words with old tags are inert. Tag wrap needs a
  worker parked for about 66 days.
- **Publication**: `pending_`, `ready_`, `graph_`, `runner_` and `words_` are stored before the seq_cst `blockSeq_`
  store, and workers enter `work()` only after an acquire of it. Completion uses `fetch_sub` acq_rel on the counters,
  then a release `fetch_or` on the word, and the taker's CAS acquires it. That chain carries a predecessor's bus
  writes to its successor. The caller's acquire of `remaining_ == 0` sees every task's writes.
- **Late workers**: `complete()` performs its `fetch_or` before `remaining_.fetch_sub`, so no ready bit can land after
  the block ends. Workers read `graph_`, `rankTask` and `taskRank` only after a successful take. Because of that,
  `rank()` rewriting them between blocks and the reclaimer freeing a graph or topology are both safe. Program state
  that tasks read (`measure_`, `parallel_`, `blockFrames_`) is rewritten only in the next preamble.
- **Handoff between threads**: a unit, its TapRing producers and its `WorkerLocal` move between threads from block
  to block through the remaining_ → caller → blockSeq_ chain, which gives the happens-before they need.
- **Wake / park**: the seq_cst Dekker pair (`parked_`, `blockSeq_`) plus `WaitOnAddress`'s value compare loses no
  wake.
- **Lifecycle**: `closeDevice` stops the device before `setWorkers(nullptr)` and the reset (audio_output.cpp:695-704).
  `~AudioOutput` joins the control thread, which runs `closeDevice` at exit (line 911), so the pool always goes after
  the stream. `rebind` happens only while closed. The destructor's `blockSeq_` bump lets a worker still in `work()`
  leave.
- **Shared state audited**: `stats_` counters inside tasks use `atomic_ref` (lineCopies, eventDelayDrops,
  fadingNow_). Delay lines and their `copySrc` chains belong to one unit. `ce->clipIn` belongs to an entry. The
  stretch-pool RNG is set around each call. Engine state behind `Engine::onSlot` is confined to task 0. The recorder,
  capture, bus values and output stay in the pre/postamble. `params_` is adopted only in the preamble.
- **RT safety**: there is no allocation after `create()`. `std::sort` in `rank()` does not allocate. The only syscalls
  on the audio thread are at most 2 `WakeByAddressSingle` per engine block. Everything is `noexcept`.

## Recommended fixes, in order
1. H2: test-build default `parallelMinMicros = 0` plus a 2-thread chaos offline pool for every ProjectLink and
   ProjectProgram test rig, so existing goldens act as the oracle. Add a JIT variant of the fixture oracle.
2. H1: bench beside MMCSS neighbours. Add a deadline / tail guard (late-block counter → serial back-off) and opt the
   workers out of power throttling. Revisit MMCSS for workers if the bench shows preemption.
3. M1: pool workers leave `work()` at `remaining_ == 1` or once the rest of the graph is a chain.
4. M2: re-trial at every graph or topology adoption and periodically; a trial with no fresh serial reference must
   measure one first instead of passing by default.
5. M5: re-rank and re-measure at once when a serial block's wall time jumps.
6. M6: a static-state lint over src/dsp, src/runtime and the JIT runtime.
7. M3 / M4 (MT.2 / MT.3 scope): clip-slot render tasks, then per-slot events tasks.
8. Low items as convenient. L2 and L5 are one-liners.
