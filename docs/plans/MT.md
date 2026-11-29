# MT: the multithreaded engine (PF.5; SPEC M12) — user 2026-11-29

"Go ahead with that design; whatever leads to the most CPU-efficient and fastest-running DAW while also being robust
enough that future implementations in the DAW will easily integrate with the design." Design restated to and approved
by the user 2026-11-28 / 2026-11-29. Background: docs/reviews/PERF-2026-11-09.md §11 (the fixture's steady state is 28.5 %
of one core, all on the RT thread; serial unit loop in `ProjectProgram`), docs/reviews/M6.md L7.

## Design
- **One audio task graph.** The work of one engine block is a DAG of tasks: per unit (MT.1), per voice group of a unit
  (MT.2), per independent region of a unit (MT.3). Built OFF the audio thread with each topology / image publish
  (plain arrays: task → successors, initial dependency counts, cost estimate), published with the topology like
  everything else (epoch reclamation). The audio thread never builds or allocates.
- **Any thread runs any ready task.** No task is bound to a thread. The audio (driver callback) thread is worker 0 and
  works too; it never waits on a task that has not started (it runs it itself), only on tasks already running. A
  preempted or parked worker therefore can never stall the block: at worst the audio thread does everything, i.e.
  today's speed.
- **Per block**: reset the dependency counters (one memcpy), push the roots, run. Ready tasks are taken
  critical-path-first (longest remaining measured cost), from a lock-free fixed-capacity structure (work-stealing
  deques or one MPMC array: MT.0 / MT.1 measure). Completion decrements successors' counters (atomics).
- **Workers**: N − 1 threads (N = audio threads, default from physical cores minus what the UI and the compiler need,
  measured in MT.0; a Preferences setting "Audio threads: Auto / 1 … cores"), MMCSS "Pro Audio" / time-critical,
  created when the device starts, no allocation after start, `RtScope` + their own `RtLog`. **Idle cost matters (CPU
  rule, and the user runs Ableton beside it)**: workers spin only for a short bounded window around the expected block
  start, then park (WaitOnAddress / event); waking a parked worker is at most one call per block from the audio thread.
  That call is a documented exception to "no syscalls on the audio thread" if MT.0's numbers justify it (it is on the
  dispatch path, never inside a per-sample loop); otherwise spin-only with a smaller N. MT.0 decides with numbers.
- **Threshold**: a block whose estimated work is below a measured threshold runs single-threaded with no wake at all.
  Small projects cost exactly what they cost today.
- **Bit-identical** to the single-threaded engine at every thread count: every task is deterministic, every bus has one
  writer, every sum / reduction keeps its serial order. Enforced by tests (below), not by review.
- **Offline render** (export, freeze, bounce, the roll preview, render tests) uses the same scheduler with every core.
- **Priority**: background compile threads stay below normal and never compete with audio workers; the UI thread is
  never an audio worker.

## The integration contract (for every future feature; goes into ARCHITECTURE "Threads" and CLAUDE.md)
1. A task touches only memory it owns (its unit's / voice group's state arena, scratch, out buses) and the buses its
   task-graph edges declare. Nothing else is mutable during a block.
2. Anything that crosses units goes through a declared bus / wire (the compiler adds the edge). No side channels: no
   globals, no statics with state, no shared caches written during a block.
3. Shared data (tables, samples, curves, tuning tables, the transport block) is read-only during a block; it is
   swapped only between blocks by the existing publish mechanisms.
4. Per-thread things (RtLog, probes / meters, scratch, denormal flags, RtScope) exist per worker; meters and taps are
   written by the task that owns the bus.
5. Engine-level side effects that are not per unit (the block hook, transport, recorder, metronome, capture, PDC lines
   that read other buses — L7) are explicit tasks with explicit edges.
6. **The determinism oracle**: every engine / playback / render test project also runs at 1, 2 and max threads with a
   randomised task order and injected delays, and must match bit for bit. A new feature that breaks the contract fails
   this, whoever writes it. A check-build ownership tag on buffers (assert on a write by a task that does not own it)
   if cheap.

## Phases
### MT.0 Measure (lane A; no engine change)
- Per-unit and per-voice-group cost on: the engine fixtures, a 64-track project, a 16-voice Operator project, and the
  user's project from bug_reports/2026-11-28_17-34-48 (2 tracks, 556 devices: most work in one unit). Voice-group
  utilisation (a group of 8 lanes holding one voice; PERF §11's open question).
- Upper bound: from the measured costs, the critical path and the ideal speedup at 2 / 4 / 7 workers for each project,
  for unit-level (MT.1), + voice groups (MT.2), + intra-unit regions (MT.3, estimate the region graph of the big unit).
- Dispatch cost on this machine (8C / 16T, Windows 11), idle and with a busy neighbour process: wake latency of
  WaitOnAddress / SetEvent / spin; the cost of a block's counter reset and queue ops; spin window vs CPU burned.
- Output: docs/reviews/MT-measure.md (tables + recommendation: worker count default, threshold, wake mechanism, MT.3
  scope), bench rows. ≤ 1 day.
### MT.1 Unit-level parallelism (lane B)
- First: L7 (docs/reviews/M6.md: after a topology switch a stale PDC line can read a bus the new topology no longer
  links; take a reader's dependencies from the running plan's lines too, or drop stale lines at the switch). Then an
  audit of everything `ProjectProgram::process` touches per block for shared mutable state (`trackIn_`, meters, the
  block hook, recorder / capture, previews, probes, idle-unit bookkeeping, zombies, inflight packets) — list it in the
  report; each becomes owned, read-only, or an explicit task.
- The worker pool (`pq/engine/audio_workers.h`), the task graph (built with the topology), the scheduler, the
  threshold, the Preferences setting, offline render on the same scheduler.
- Tests: the determinism oracle over every engine / playback / render test project; RtScope on every worker; a
  topology swap / hot swap / PDC switch / unit idle-sleep / recording / capture under N threads; stress with injected
  delays and a stalled worker (the block still completes); no allocation after start; worker shutdown / device
  restart. Bench: the fixture, 64-track and 16-voice projects at 1 / 2 / 4 / max threads (ship rows), idle CPU of a
  silent project with workers parked.
### MT.2 Voice groups as tasks (after MT.1)
- An instrument unit's voice stage split by 8-lane group into tasks, global stage after; reductions in serial order.
  Only when the unit is big enough (threshold per unit). Voice-lane utilisation fix if MT.0 shows waste.
### MT.3 Intra-unit regions (after MT.1; scope from MT.0)
- The compiler partitions a unit's global stage into independent region tasks (no data path between them; feedback
  SCCs stay atomic), with measured costs; lane cables outside loops may split by lane groups. For projects whose work
  is in one track (the user's). Only where the measured gain beats the sync cost.
### MT.4 Review (milestone critique; after MT.1–MT.3)

Verification rows: MT.0 bench only; MT.1–MT.3 engine / RT code: `-Affected -Slow`, ship `pq_bench_dsp` link, ship bench
rows; the orchestrator runs `-Full` at the end of MT.
