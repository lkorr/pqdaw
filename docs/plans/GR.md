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

### GR.9 · audio clips under regions (user 2026-12-12)
A region's warp R moves audio as it moves notes: the clip's content position at song tick t is `R⁻¹(t) − clip.start`
(+ contentStart), the local playback rate scales by the slope of R⁻¹. RePitch / Off: position and rate through R⁻¹
(pitch follows the rate, as RePitch does for tempo). Beats / Tones / Texture / Complex / Complex Pro: compose R into the
clip's warp law (content → source) so the stretch engines keep pitch and only timing moves — one law per clip pass, built
off-thread where the clip's WarpLaw is built today, not per sample. Waveform display in the arrangement and clip view
drawn as played (same seam as notes). Tests: transient of a beat-sliced clip lands at R(written), RePitch rate on a
stretched segment, no-region clips bit-identical, RtScope, parallel scenario; bench audio playback with vs. without.

### GR.10 · arpeggiator on warped time (user 2026-12-12)
The arp (and every note stage that grids on `StageClock`) generates steps on the written grid, then their times go
through the track's effective warp — the region warp R, composed after the clip groove G of the clip pass that is
playing when that is cheap to get (else R only, with a Q). `StageClock` carries the warp view + its cursor; no warp =
today's code path. Offline note-stage render (roll ghosts, Flatten) uses the same. Tests: a 16th arp under a swing region
lands on swung 16ths; Flatten of an arp under a region round-trips (GR.6 rule); RtScope.

### GR.11 · groove UI round 2 (user 2026-12-12)
- **Division lines**: the groove editor (piano roll lane and arrangement strip) draws faint horizontal lines at every
  division's phase k/n across the cycle, so each node sits on the crossing of its horizontal line and the diagonal.
- **One track → strip above that track**: when the target is a single track, the groove strip opens inline directly
  above that track's row in the arrangement (rows below shift down while it is open), not under the ruler.
- **Several tracks (Ctrl / Shift header selection) or the whole song → strip at the top** under the ruler, and every
  track that is not a target is dimmed (a translucent wash over its row and header) while the strip is open.
- **Several tracks = one region per track** (target = that TrackId), identical groove; the strip edits them together
  (one SetGrooveRegions per frame, one undo step). Closed, each is an ordinary per-track region (its bracket opens it
  alone, above its track). No track selected = a Song region as today. No "track set" in the model.
- The strip's target chip goes away in favour of the selection (the selection decides); a group header selected
  targets the group (strip above the group's row).

## Round 3 (user 2026-12-12): one groove per track, like automation

User decisions (final; they replace "Two homes", the Song / group targets and nearest-wins above):
1. **Every track has ONE groove lane**, straight by default, that may change along the timeline in sections (like an
   automation lane). There are no independent regions, no Song / group targets, no nearest-wins and no stacking.
2. **Clip grooves are removed.** The piano roll's Groove lane edits the clip's TRACK groove over the clip's extent.
3. **Editing is by selection**: highlight tracks (+ a time range) and the editor writes the same groove to every
   highlighted track there. A group header selected = all of its tracks.
4. **Look like automation**: a groove mode overlays each track's groove on its row, nodes draggable there; the detailed
   strip is always at the top under the ruler, and the rows it edits stay highlighted.
5. **Audio**: a groove moves only points the material already has — warp markers and clip edges. No knots at groove
   nodes. Warp Off clips keep their content untouched but START where the groove puts them.

### GR.12 · model: track groove sections; clip grooves and target resolution deleted
- Storage stays `Timeline::grooveRegions` (least churn; a "section" of a track's groove lane): `target` is always a real
  track (any kind: a group / return / master's sections warp only its own automation lanes). Validation refuses an
  invalid target. Delete the Song target, group inheritance and the nearest-per-range resolve in `doc::RegionWarps`:
  `noteWarp(track)` / `automationWarp(track)` = that track's own sections; lanes without a home track (tuning params)
  are straight; `songAutomationWarp` and its plumbing go.
- Delete `NoteClip::groove`, `SetClipGroove`, `ops::setClipGroove / commitClipGroove`, `doc::ClipGrooveWarp`, G in
  `lowerClipDesc`, G⁻¹ in recording / Flatten, the MIDI export `clipGrooves` option, serialization, tests of those.
  No migration (rule 6).
- Piano roll (minimum to keep it working, look unchanged): display warp = the track warp alone (R with the first-pass
  shift); the Groove lane edits the track's section(s) over the clip's arrangement extent through the same ops the
  strip uses (a straight draft stored on the first warp; range snapped to whole periods from the clip start); the
  "Region groove" badge and Commit go.
- ARCHITECTURE sections updated in the same commit; Q?-GR.10-a is moot (say so in QUESTIONS).

### GR.13 · audio: grooves move existing points only
- Per clip, built off-thread (ProjectLink, where the clip desc is built): the clip warp `Rc` = the straight-line
  interpolation of the track warp R through the clip's ANCHORS = its start, its end and every warp marker occurrence
  (each loop pass) in arrangement ticks; anchor a plays at R(a), one constant rate between anchors, nothing at groove
  nodes. `AudioClipDesc` carries the clip's `WarpRange` (replaces `AudioTrackDesc::warp`); RT code keeps reading
  `Clip::region`. Beats keeps its slices as they are (entries through Rc).
- Clips move: play window = [Rc(start), Rc(end)) (adjacent clips stay adjacent; crossfades follow).
- **Warp Off**: content untouched, natural rate; the clip starts at R(start). Delete the Off resampling path
  (`offWarpPieces`, `offWrittenSample`).
- A clip with no marker inside a section is only shifted / stretched between its ends; R identity at every anchor =
  unwarped (bit-identical, old paths).
- Arrangement draws clips and waveforms as played from the SAME function that builds Rc (one implementation).
- Tests: rate changes only at marker samples (none at groove knots); 16 one-shot Off clips on 16ths under swing start
  at R(16ths), content bit-equal to the unwarped clip; adjacent clips stay gapless; loop passes; RtScope; parallel
  scenario; bench rows re-recorded.

### GR.14 · 👁 groove UI round 3 (after GR.12)
- **Strip always under the ruler** (delete the inline placement: row gap, widget reparenting). Target rows + headers
  get an accent highlight (edge bar + light wash), every other row keeps the dim.
- **Groove mode** (toggle beside automation mode; a key): every track row overlays its groove sections like an
  automation overlay — per cycle the identity diagonal, the warped polyline and node dots scaled to the row
  (`GrooveEditor::paint` on the row rect), straight where no section. Nodes are draggable on the row (same
  `GrooveEditor` drag); a drag on a row that is among the strip's targets / the selected tracks moves all of them (one
  SetGrooveRegions per frame, one undo step); otherwise only that track.
- **Selection opens the editor**: in groove mode a time selection over rows opens the strip on those tracks × that
  range with a draft (the first existing section's groove there, else straight), stored on the first warp; out of
  groove mode the ruler chip does the same and turns groove mode on. Clicking a section on a row opens the strip on
  it (and on the equal sections of the other selected tracks).
- Arrangement note-clip previews drawn as played; "Auto" → "Automation"; swing shown as a number beside the fader.
- Tests through real window dispatch (overlay node drag single + multi, selection → draft → first warp, highlight
  pixel probe); goldens; a live check in a worker-launched pqdaw with screenshots in docs/REVIEW.md.

### Later
- Arrangement clip previews drawn as played (notes; audio comes with GR.9).
- Insert / delete time moves groove regions.

## Lanes
Lane A (doc/UI): GR.1 → GR.2 → GR.3 → GR.7 → GR.8. Lane B (engine): GR.4 once GR.1 is merged, then GR.5 → GR.6.
