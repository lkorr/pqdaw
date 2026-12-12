# GR · Groove grid: rhythm warp for clips, tracks and the song

User 2026-12-11. Inspired by lattice's piano-roll cycle panel (`../lattice/packages/view-pianoroll/src/legacy/render.ts`
`drawPhase` 563, `interact.ts` `'rline'` drag 348). Plan audited by a reviewer agent; user decisions below are final.

## User decisions
1. Notes between nodes are warped **proportionally** (piecewise-linear map), not anchored to the nearest node as in lattice.
2. Region scope is **tracks** (a track, a group, or the whole song).
3. Regions warp automation too, **toggleable** per region.
4. Ableton's groove pool is not a goal: no templates, random or velocity amounts. This replaces SPEC's "Groove pool / swing".

## Model

**A groove is a repeating, monotone, piecewise-linear time map in ticks.** One period (e.g. one beat, one bar) holds nodes;
node k says "written position `src_k` plays at `dst_k`". It repeats every period. `dst_0 = src_0 = 0` and the end node
`(period, period)` are pinned, so the map is continuous across cycles and is identity at whole-cycle edges.

Document form (`src/document/include/pq/document/groove.h`), flexible, editor-facing:
```cpp
struct GrooveNode { Ticks src; Ticks dst; };          // 0 < src < period, strictly increasing in both
struct Groove {
  Ticks period = 0;                                     // 0 = no groove
  std::vector<GrooveNode> nodes;                        // interior nodes only; ends implied
  float amount = 1.0f;                                  // blend toward identity, applied at compile only
};
```
Non-uniform `src` is allowed from day one. **Subdivisions and swing are editor generators** (`grooveDivide(period, n)`,
`grooveSwing(g, s)`, `grooveResample(g, n)` keeps the shape when the division count changes), not stored fields.
Later extensions (curved segments flattened to PWL at compile, per-cycle keyframe morphs, different patterns per
region) change only the document form and the compile step.

RT form (`src/core/include/pq/core/time_warp.h`; the engine never includes `document`):
- A flat SoA pool `int64 x[], y[]` plus spans `{Ticks begin, end, phase, period; uint32 poolOff, n}`. A `TimeWarp` is a
  sorted span list over one pool; outside every span the map is identity.
- `fwd(x)`: integer, `y = y_k + floorDiv((x − x_k)·(y_{k+1} − y_k), x_{k+1} − x_k)` (worst-case product ≈ period² ≈ 8e11,
  int64-safe). No floats or doubles at RT; renders are identical at every block size.
- `inv(y)` = **the smallest x with `fwd(x) ≥ y`** (mirrors `TempoMap::firstTickAtOrAfterSample`). Seek / chase need
  exactly `R(x) ≥ t ⟺ x ≥ inv(t)`.
- A `WarpCursor` hint (segment index) per user gives O(1) amortised lookups during playback, binary search on seek.
- **One compile step**, `compileWarp(...)`, used by lowering, ProjectLink and the UI display. `amount` is applied there:
  `d'_k = round(s_k + amount·(d_k − s_k))`, then force `d'_k ≥ d'_{k−1} + 1` and pin both ends.
- Reuse `warpPieceOf`'s search idea from `dsp/warp.h:96` (move it into core if that removes duplication).

**Edit rule (exactness):** compression cannot round-trip on integers, so stored ticks are never recomputed from display.
A drag stores `inv(display)` only for what moved; snapping goes pointer → `inv` → unwarped grid → stored (exact; same
as "snap to the warped lines"). Recording stores `G⁻¹(R⁻¹(played) − placement)`.

### Two homes, composed clip-then-region
- **Clip groove** `NoteClip::groove` (content ticks; SPEC §9.4's clip "groove" property). Lowered into notes: zero RT cost.
- **Groove regions** `Timeline::grooveRegions`: `{TickRange range; Groove groove; Target target; bool warpsAutomation = true;}`
  with `Target = Song | TrackId` (a group allowed: group is the only container). Range is a whole number of periods,
  cycle phase anchored at `range.start`. Regions do not overlap per target; adding one replaces the covered part.
- **Effective region warp per leaf track = nearest target** (track > enclosing groups > song); layers are not composed.
- Why two homes: clip loops repeat content, so a single song-tick map would be wrong for looped clips or require
  unrolling. The RT type, compile step and composition helper are single.

### What stays global (unwarped)
Playhead, loop, locators, metronome, clip placement (clips do not move; their content does), tempo-synced DSP and
plugin transport (VST3/CLAP ppq, synced LFOs/delays read `computeSnapshot`, timeline.cpp ~1316). Document in UI help.
The arpeggiator re-grids on `StageClock.tempo` (arp.cpp ~1095/1156), so its output is unwarped until GR.10.

## Tasks

### GR.1 · core time warp + document groove (first; freezes the interface for both lanes)
- `pq/core/time_warp.h/.cpp`: pool, spans, `fwd`, `inv`, `WarpCursor`, compile from (period, nodes, amount, range,
  phase), composition helper (`compose(G then R)` for display). `RT-safe` + `noexcept` on fwd/inv/cursor.
- `pq/document/groove.h`: `Groove`, generators (divide, swing, resample, reset), validation (clamp + monotone fix).
- Property tests: fwd monotone; `fwd(inv(y)) ≥ y`; `inv(fwd(x)) ≤ x` with equality on expanded segments; grid ticks
  (k·period/n) round-trip; identity at amount 0; continuity at cycle and range edges; swing generator values.
- Freeze the header at the end; describe it in ARCHITECTURE (the time/tempo section) in the same commit.

### GR.2 · document fields, commands, ops
- `NoteClip::groove`, `Timeline::grooveRegions`; commands `SetClipGroove`, `SetGrooveRegions` (whole list, like
  `SetTempoMap`); serialize (no migration); hashing so ProjectLink notices changes.
- Ops in `edit_ops`: set clip groove, add/replace region with overlap trimming per target, delete region, **commit
  (bake)**: write warped ticks into notes **and their curve breakpoints**, clear the groove; works for both
  `NoteClipMode` (Hz, Midi), keeps keys.
- Track/group deletion removes regions targeting it (or retargets nothing: just delete).
- Edit SPEC: replace the groove-pool item with this feature (orchestrator does this with the plan commit).

### GR.3 · lowering of clip grooves
- `lowerClipDesc` (`src/app/src/project_link_ji.cpp` ~177): note start and **every flattened curve breakpoint**
  (`ClipCurveLowering::note` 144-174: pitch, pressure, timbre) through G before `thin`/`emit`; length
  `max(1, G(start+len) − G(start))`; `ticksOf(kJiMinSpacingSeconds, …)` on warped ticks.
- **Loop / end rule:** cycles start at content 0; a cycle cut by loop start, loop end or the clip's content end is
  identity (compile clips the spans). Test with loop = 3.5 periods.
- `SeqClipKey` reuse (project_link.cpp ~1196) includes the groove hash.
- Recording (MIDI/note record path) stores the inverse; `midi_export.cpp` applies grooves (option, default on).
- Amount 0 / no groove: note-stage goldens unchanged.

### GR.4 · engine region warp at the cursor (riskiest)
Apply R where the cursor turns content ticks into song ticks, so `frameOf` (timeline.cpp ~1087), `offTick` (~1059),
`refreshNext`/`refreshMinNext`, the block t0/t1 compare and the idle-track compare stay unchanged:
- `computeNextOn` (~586): `c.nextOn = R(passStart + start − passContent)`; heap offs store
  `R(min(srcOn + len, srcPassEnd))` (~1146/1150).
- `seek` / `setupPass0` take `inv(t)`; `chase` (~658-689) compares in the right space.
- Curves: `nextCurveTick` ~776, `curveRamp` ~810, `swapGlide` ~882/913 map `p.tick + s.shift` forward;
  `curveLocate` ~791/892 uses `inv(samplesToTicks(s)) − shift`; also `resyncCurvesToTempo` ~988,
  `subBlocksAhead`/`movesIn` ~1481.
- One `TrackClock { const TimeWarp*; WarpCursor }` in `TrackState`; template on `<bool Warped>` like
  `playTrackImpl<Curves>` (~1219), so unwarped tracks pay nothing.
- Warps live in `SequenceImage` (pool + per-track span ranges; `swapSequence` already reseeks).
- Tests: synthetic images (no ProjectLink needed); identity warp is bit-identical; compressed segment mapping len 1 → 0
  (same-sample off); chase after seeking into a warped note; `RtScope` allocation trap; warped-track scenario in
  `tests/engine/test_parallel.cpp`. Bench busy / 16ths with vs. without warp (ship).

### GR.5 · automation warp
- Per-lane warp index in `AutomationImage` (only regions with `warpsAutomation`); lanes with no owning track (tuning,
  master) follow Song-target regions only.
- `renderAutomation` (~1258): split runs at warp breakpoints, `inv` on tick ends; reuse the sub-run loop (~1281-1292),
  no per-sample buffer. Latency-shifted lanes: shift in samples first, then `inv`.

### GR.6 · ProjectLink: regions → per-track warps
- Compile regions to per-leaf-track warps (nearest target), two maps per track (notes, automation); publish into
  `SequenceImage` for the live Timeline **and** the private offline Timelines (`note_stage_render.cpp` ~289,
  `note_stage_offline.cpp` ~64).
- Tests: 7/8 signature change inside a region (period in ticks, phase from region start, no re-phase); group target;
  song target overridden by a track target; region edits re-lower only what changed.

### GR.7 · shared groove editor + piano roll Groove lane 👁
- `src/views/src/common/groove_editor.{h,cpp}` (pattern: `common/drag.h`, `pitch_path.h`): non-widget model holding a
  `Groove`, an axis (`xOfTick`, cycle origin), `paint(DrawList&, rect)`, `hitTest`, drag begin/update/end returning a
  proposed Groove; uses `drag::Tracker`. Owners commit through an op (one undo step via gesture).
- Draw per cycle: faint identity diagonal (x = played time, y = phase 0..1), warped polyline through nodes, node dots,
  drop lines into the note area. Node drag moves `dst` in time only, clamped between neighbours (≥ 1 tick), snaps to
  simple fractions of the period within 4 px, Shift free. Editing a node in any cycle edits the pattern.
- Header: period (beat / bar from the signature at the clip start / 2 bars), divisions (follows the roll grid by
  default), swing slider, amount, reset, commit.
- Piano roll: replace `chance_` (roll_state.h ~1166) with `enum class LaneMode { Velocity, Chance, Groove }`; the
  `LaneHeaderWidget` toggle (roll_input.cpp ~1429) becomes a 3-way selector. Groove is a separate `GrooveLaneWidget`
  in the same slot, not a branch inside `VelocityLaneWidget`.
- Roll shows notes, velocity stems and grid lines (roll_paint.cpp ~402, ruler ~992) **as played**: G, then the region
  warp of the clip's first pass (badge when a region applies). Mouse edits go through `inv`; snap in source space.
- Tests through real window dispatch (drag node, swing slider, note drag on a grooved clip lands on the written grid);
  goldens for the lane.

### GR.8 · arrangement groove strip 👁
- A time range in `ArrangementView::Selection.time` (arrangement.h ~436) shows a Groove chip in the ruler; clicking it
  opens a strip under the ruler using `GrooveEditor` over the range (snapped to whole periods).
- Strip chips: target (selected track / its group / song), automation toggle, period, divisions, swing, amount, delete.
- Existing regions: tinted brackets in the ruler; click to edit.
- Tests through real dispatch; goldens.

### Later
- **GR.9** audio clips under regions: RePitch first (`o = inv(samplesToTicks(s)) − start`, audio_sequence.h ~19), then
  stretch modes (compose into the clip's WarpLaw).
- **GR.10** optional `TrackClock*` in `StageClock` so the arpeggiator grids on warped time.
- Arrangement clip previews drawn as played.

## Lanes
Lane A (doc/UI): GR.1 → GR.2 → GR.3 → GR.7 → GR.8. Lane B (engine): GR.4 once GR.1 is merged, then GR.5 → GR.6.
