# MT.0 — measurements before the multithreaded engine (2026-11-29)

Plan: docs/plans/MT.md "MT.0". No engine change: two new benches, `bench/mt/bench_mt_units.cpp` (`pq_bench_mt_units`)
and `bench/mt/bench_mt_dispatch.cpp` (`pq_bench_mt_dispatch`, standalone, for MT.1 to re-run next to its pool). Ship
preset, JIT images, i7-11700F (8C/16T), Windows 11. Raw outputs were kept in the worker's scratch folder; the key rows are
in bench/RESULTS.md (2026-11-29, MT.0).

## Method

- **Unit cost.** Every unit image is wrapped by the bench's `UnitBackend` (`TimingImage`: rdtsc around
  `ProgramImage::process`, plus the voice groups with a non-zero lane mask). `ProjectProgram` and `ProjectLink` are untouched.
  The rest of the engine block ("residual": Engine, Timeline, the hook, meters, `runUnit`'s own bookkeeping, the
  VoiceEngine's host work outside the image) is modelled as **serial**, which is pessimistic: part of it is per unit.
- **Edges** are found at run time: unit A → unit B when one of B's `ProcessContext::in` pointers is one of A's `out`
  pointers (buses have fixed addresses). Every input pointer of every measured project matched a producer (no PDC
  lines were active).
- **Regions**: each image gets its own `CostMeter` (T4.5), so every region (a fused JIT chain counts as one) has a cost;
  region dependencies come from the schedule (last writer of every buffer an op reads, ops sharing a state entry, sends
  to one bus). Feedback SCCs are Loop regions already, so they are atomic.
- **Ideal speedups**: critical-path-first list scheduling of the measured costs on P = 2 / 4 / 7 threads (the audio
  thread included), for three task graphs: **(a)** one task per unit (MT.1), **(b)** + a voice stage split into one task
  per occupied voice group (MT.2), **(c)** + every unit's stages split into its region DAG (MT.3). Each task pays
  80 ns (pop + successor decrements + a cross-core line, from the dispatch bench) and each parallel block pays a sync
  cost: **3 µs** (workers hot: spinning between the sub-blocks of one device callback) or **30 µs** (workers parked and
  woken every block). A result below 1 means "this block must stay single-threaded".
- Projects: the engine fixture (`tests/engine/project_fixture.h`: 30 FM tracks × 28 effects, held chords, sidechain +
  modulation merges); `64x8` (64 default-instrument MIDI tracks, one held note each, 8 returns = bench_playback's
  mixer/64x8 notes); `op16` (one Operator track, 16 voices); `op16x4` (16 Operator tracks × 4 voices); `reverb16` (default
  instrument, 3 notes → Utility → Reverb Hall at 16 lanes); the user's project (bug_reports/2026-11-28_17-34-48,
  copied, read-only) as saved and with one held note added on its MIDI track.
- Load: the cost rows come from a run at 6–16 % system load; the 3 µs / 30 µs speedup rows from a second run while the
  other worker compiled (64–100 % load; absolute costs 1.3–1.7× higher, ratios within ±0.1 of the quiet run's 5 µs
  rows). Minimum-mean round of 5 × 2000 blocks.

## 1. Per-unit cost (64-frame blocks, quiet run)

| Project | Units run | Block | % core | Biggest unit | Residual | Critical path (a) | Edges |
|---|---|---|---|---|---|---|---|
| fixture | 32 | 383 µs | 28.7 | 14.4 µs (3.8 %) | 5.6 µs | 47 µs | 62 |
| 64x8 | 73 | 117 µs | 8.8 | 1.7 µs (1.5 %) | 13.0 µs | 17 µs | 584 |
| op16 | 2 | 6.6 µs | 0.50 | 6.1 µs (93 %) | 0.4 µs | 6.9 µs | 1 |
| op16x4 | 17 | 73 µs | 5.5 | 4.6 µs (6.3 %) | 3.7 µs | 8.9 µs | 16 |
| reverb16 | 2 | 13.6 µs | 1.0 | 13.1 µs (96 %) | 0.4 µs | 13.8 µs | 1 |
| user, as saved | 0 | 0.15 µs | 0.01 | — (every unit idle: silent) | 0.15 µs | — | 0 |
| user + one note | 2 | 11.3 µs | 0.85 | 10.9 µs (96 %) | 0.4 µs | 11.6 µs | 1 |

- Fixture: 28 track units of 11.5–13.5 µs (3 voices = 1 occupied group each), two group units (A, B; the sidechain and
  modulation merges) of 12.5 / 14.4 µs, the return and the master (< 0.6 µs). Depth: track → group → return → master.
- 64x8: 64 track units of ~1.5 µs, 8 returns, the master. The critical path (17 µs) is **mostly the serial residual
  (13 µs: meters of 73 buses, runUnit bookkeeping, the voice host work)**; the units' own chain is ~4 µs.
- The user's project: 556 devices lower to **701 schedule ops** in one unit (most devices are groups / pass-throughs).
  86 % of it (9.0 of 10.9 µs) is **one per-sample Loop region of 343 ops** (the feedback patch): an SCC, atomic. Silent
  as saved (no clip, no note), it costs nothing (every unit idle). It is under 1 % of a core either way.
- At a 1024-frame image block (hypothetical: the app runs 64-frame image blocks whatever the device buffer) the costs
  scale ~16× (fixture 6.27 ms, 64x8 2.40 ms, op16x4 1.89 ms, user 0.19 ms per 1024 frames) and the per-block sync
  shrinks relatively.

## 2. Voice-group utilisation (PERF-2026-11-09 §11)

One Operator track, N held notes; the Operator image per block:

| Voices | 1 | 2 | 4 | 8 | 9 | 16 |
|---|---|---|---|---|---|---|
| groups occupied | 1 | 1 | 1 | 1 | 2 | 2 |
| 64 frames | 3.88 µs | 3.91 | 3.91 | 3.92 | 6.08 | 6.08 |
| 1024 frames | 77 µs | 76 | 81 | 90 | 126 | 135 |

- **Yes, the empty lanes of an occupied group are computed**: a group costs the same with 1 voice as with 8 (an AVX2
  group is one instruction stream for 8 lanes). A second group adds 2.2 µs per 64 frames (the first group's row also
  holds the global stage, ~1.7 µs). Empty groups are skipped (laneMask 0), and compaction keeps groups full.
- So §11's "33 ns per track-sample vs 1.4 ns per voice-sample" is lane utilisation (a one-voice track pays a whole
  group) plus the global stage and mixer per track. A narrower path for 1–4-voice groups would not be cheaper on AVX2
  (the same instruction count per block, just fewer lanes), so there is nothing cheap to fix here, and it does not
  change MT: the group is the natural MT.2 task.

## 3. Ideal speedups

Speedup over the measured single-threaded block (P = threads incl. the audio thread), 64-frame blocks:

| Project | (a) units P=4 / P=7 | (b) +voice groups | (c) +regions | (a) with parked wake (30 µs) | max (a) = total / critical path |
|---|---|---|---|---|---|
| fixture | 3.10 / 4.48 | 3.16 / 4.77 | 2.58 / 3.99 | 2.64 / 3.58 | 7.5 |
| 64x8 | 2.58 / 3.26 | 2.43 / 3.23 | 2.38 / 3.18 | 1.84 / 2.17 | 5.3 |
| op16x4 | 3.01 / 3.71 | 2.95 / 3.84 | 2.92 / 3.83 | 1.81 / 2.05 | 6.3 |
| op16 | < 1 (serial) | 1.05 / 1.05 | 1.04 | < 1 | — |
| reverb16 | < 1 (serial) | < 1 | < 1 | < 1 | — |
| user + note | < 1 (serial) | < 1 | < 1 | < 1 | — |

At 1024-frame blocks (hot sync): fixture (a) 3.27 / 4.87, (b) 3.40 / 5.30, (c) 3.51 / 5.56; 64x8 (a) 3.34 / 4.73;
op16x4 (a) 3.64 / 4.76; user 0.98 (serial).

- **MT.1 (units) carries the whole gain** on every multi-track project: ~3× at 4 threads, 3.3–4.5× at 7.
- **MT.2 (voice groups)** adds ≤ 0.3× (fixture 4.48 → 4.77 at P=7) and only where an instrument unit holds ≥ 2 occupied
  groups; with 16 voices on one track it turns 0.77 into 1.05 — not worth a wake. Worth it only for a project dominated
  by one big polyphonic instrument (many groups, nothing else to run); none of the measured projects is.
- **MT.3 (regions)** makes every project *worse* at 64 frames (task overhead on a long serial chain) and adds ≤ 0.3× at
  1024 frames. The biggest fixture unit as regions alone: 0.66× at 64 frames, 1.15× at 1024 (an effect chain is a
  series chain; 81 timing units, critical path ≥ the unit's cost). The two single-unit projects that would need it
  (reverb16, the user's) are dominated by **one Loop region** (the Reverb's 432-op loop: 8.8 of 13 µs; the user's
  343-op per-sample loop: 9.0 of 10.9 µs): an SCC is atomic, so MT.3 cannot touch them. The lane-cable split
  (lanes outside loops) does not apply either: the Reverb's lanes are coupled inside its matrix loop.

## 4. Dispatch costs on this machine

`pq_bench_mt_dispatch`; "idle" = quiet machine (< 10 % load), "busy" = a neighbour process burning all 16 logical CPUs at
normal priority. Latency = signal → the woken thread running (rdtsc both sides); signal call = what the audio thread
spends in the call. Threads not pinned, THREAD_PRIORITY_TIME_CRITICAL, or MMCSS "Pro Audio" (critical) where marked.
The signalling thread sleeps 1.33 ms between wakes (a 64-frame period), so the woken thread is really parked.

| Mechanism | idle latency med / p99 | idle + MMCSS | busy | busy + MMCSS | signal call (med) |
|---|---|---|---|---|---|
| WaitOnAddress / WakeByAddressSingle | 40 / 70 µs | 10 / 45 µs | 4.8 / 6.7 µs | 4.0 / 8.2 µs | 2.3–3.2 µs |
| auto-reset event | 40 / 55 µs | 9.6 / 50 µs | 4.7 / 6.4 µs | 4.9 / 19 µs | 2.7–3.3 µs |
| semaphore | 10 / 50 µs | 9.6 / 60 µs | 4.7 / 6.4 µs | 5.1 / 10 µs | 2.7–3.3 µs |
| spin (_mm_pause) | 31 / 146 ns | 30 / 125 ns | 78 / 375 ns | 69 / 1927 ns | 7 ns |

- Idle wake latency is C-state / clock ramp-up of a sleeping core (40 µs median), not the API; under load it is ~5 µs.
  All three kernel mechanisms are equivalent; WaitOnAddress needs no handle and costs **6 ns** when nobody waits
  (SetEvent: 130 ns).
- Primitives (one thread): atomic `fetch_sub` 4 ns; resetting a 100-task dependency array (400-byte memcpy) 4 ns; MPMC
  (Vyukov) push + pop 10 ns; one `_mm_pause` 30 ns; a cross-core cache-line round trip 150 ns. Contended, 100 empty
  tasks through one MPMC: 2.3 µs at 2 threads, 7.6–12 µs at 4–7 (≈ 100 ns per task).
- **Fork-join, workers hot** (spinning, back-to-back blocks; 100 × 2 µs tasks): overhead over the ideal 3–4 µs median,
  9–11 µs p99 at 2–7 threads, idle or busy.
- **Fork-join, workers parked, woken each 64-frame block** (100 × 2 µs): overhead median 11 / 32 / 43 µs at 2 / 4 / 7
  threads idle (busy: 9 / 16 / 17 µs), p99 46 / 53 / 54 µs (busy 37–77 µs). `WakeByAddressAll` of 6 parked workers costs
  the audio thread **15 µs** (3.5 µs for one); a chain (each woken worker wakes the next) keeps the audio thread's call at
  3.5 µs but ends 10–13 µs later at 7 threads. 8 tasks × 2 µs on 4 parked threads: overhead 14 µs, i.e. slower than
  serial (16 µs).
- **1024-frame callback** (the user's ASIO buffer: 16 engine blocks back to back every 21.3 ms; workers spin 50 µs between
  the blocks, park after the callback; 16 × 100 × 2 µs): overhead 68 / 94 / 88 µs per callback at 2 / 4 / 7 threads
  (≈ 4–6 µs per block), worker CPU 7.4 / 4.1 / 2.6 % each, of which the spin waste is ≈ 0.5 % (the rest is their share
  of the tasks). Parking after every block instead: 178 µs at 7 threads.
- Spin window cost: W µs per block burns W / period of a core: at 64 frames (1333 µs) 50 µs = 3.8 %; at 1024 frames
  (21.3 ms) 50 µs = 0.23 %.
- **MMCSS under load misbehaves**: busy + MMCSS spinning workers got 78–92 % of their core instead of 99 %, with p99
  stalls of 2 ms; busy + MMCSS parked pools woke late enough that the workers ran 0.1–0.4 % (the audio thread did nearly
  everything), with 50–180 µs `WakeByAddressAll` calls. Idle, MMCSS cut the wake latency 40 → 10 µs. TIME_CRITICAL
  without MMCSS behaved well in both cases. (Caveat: the bench's "audio" thread is MMCSS'd itself in those rows; in the
  app the ASIO driver's thread is.)

## 5. Recommendation

- **Default worker count**: Auto = audio thread + **3 workers** (P = 4) on this 8-core machine, i.e.
  `min(4, physical cores − 2)` threads, Preferences up to physical cores − 1. P = 4 gives ~3× on the multi-track
  projects; P = 7 adds 15–45 % more for 75 % more threads, more wakes and less room for Ableton beside it.
- **Per block, wake only the workers the block can use**: the topology publish computes, from the task costs, the P at
  which the list-scheduled makespan stops improving by > 10 %, and the audio thread wakes min(that, workers).
- **Threshold**: a block goes parallel only when the publish-time estimate says `serial − makespan(P) > 2 × sync`. In
  practice: total work ≥ **~50 µs** per 64-frame block (≈ 4 % of a core) **and** a critical path ≤ ~60 % of it. Every
  single-unit project measured (op16, reverb16, the user's) stays single-threaded with no wake at all.
- **Wake / spin**: WaitOnAddress / WakeByAddressSingle (no handle, 6 ns with nobody parked). The audio thread wakes
  workers once per device callback, not per engine block: workers spin (≤ 50 µs, `_mm_pause`) only while the audio thread
  is inside a callback with more engine blocks to come, and park as soon as it signals "last block of this callback"
  (so at a 64-frame device buffer they park after every block, at 1024 after every 16th). The wake call (2–4 µs, ≤ 15 µs
  for six) is on the dispatch path once per callback: justify it as the documented syscall exception. Wake one or two
  workers from the audio thread and let each woken worker wake the next (chain / tree) when more than 2 are needed, so
  the audio thread's call stays ~3.5 µs.
- **Priority**: workers at THREAD_PRIORITY_TIME_CRITICAL; MMCSS for the workers only if MT.1's in-app measurement shows
  it helps beside a busy neighbour (it did not here; Q?-MT.0-a).
- **Queue**: one fixed-capacity MPMC array of ready task ids (Vyukov) plus atomic dependency counters (reset = one
  memcpy, 4 ns per 100 tasks). Task counts are ≤ ~100 per block and tasks are µs-sized, so ~100 ns per contended pop is
  < 5 % overhead; work-stealing deques are not needed. Push roots and release successors in bottom-level order (fixed at
  publish) to approximate critical-path-first.
- **MT.2**: not worth it now (≤ +0.3× on the fixture, nothing elsewhere). Keep it as an optional per-unit split for an
  instrument unit with ≥ 3 occupied groups whose cost exceeds the threshold on its own.
- **MT.3**: not worth it for any measured project: series chains have no width, and the heavy single-unit projects are
  one atomic feedback SCC. Drop it unless a project with wide parallel chains inside one unit (racks, parallel sends
  merged by a sidechain) shows up.
- **The serial residual is the next limit**: 64x8's critical path is 13 of 17 µs residual (meters of 73 buses, runUnit
  host work, VoiceEngine host work). MT.1 should put each bus's meter and its unit's host work into the producing task,
  leaving only the hook / transport and the output copy serial.

### Shared mutable state in `process` that blocks parallelism (brief; MT.1 audits it fully)

- `unitCtx_`: one `ProcessContext` reused by every unit (`project_program.cpp:1696`, filled at `:1779–1784`) → per task.
- `trackIn_`: written per unit at `:1590`, cleared by `clearTrackIn` (`:984`, called at `:1801`) → per-unit slots, but one
  shared array.
- Idle units scan every bus of the topology to set / clear `BusStore::silent` of their own channels (`:1637`, `:1651`):
  only own buses are written, but the scan reads every store; make it a per-unit list.
- `stats_` written inside `runUnit`'s callees: the per-block copy budget `copyBlockSeq_` / `copyThisBlock_` and
  `stats_.lineCopies*` (`copyStep`, `:1403–1435`), `stats_.eventDelayDrops` (`delayEvents`, `:1519`) → per-task counters
  or atomics, and the copy budget per block decided serially.
- `Engine::stagesBusy_` (`engine.cpp:275`): set by every instrument unit's event source (note-stage chain) during the
  units → per-unit flag, or-ed after.
- PDC delay lines run inside the reader's task (`runUnit` → `runLine`) and read the producer's bus: the edge exists today
  through the bus, but L7 (a stale line reading a bus the new topology no longer links) must be fixed first.
- After the units, serial: zombies' readiness check (`:1790–1798`), `afterUnits` (recorder, `:1803`), capture (`:1804`),
  meters, bus values, the output copy, `stats_` per block — explicit post tasks.
- `TapWriteMute` is thread-local (`tap_ring.h:39`): fine per worker.

## Bench rows

See bench/RESULTS.md, 2026-11-29 MT.0. Re-run: `pq_bench_mt_units --user <dir> --task-ns 80 --sync-ns 3000
--sync2-ns 30000 [--block 1024] [--regions]` and `pq_bench_mt_dispatch [--busy]` (the idle + busy run takes ~25 min;
`--iters 200` ~10 min).
