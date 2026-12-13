# GM · MOS grooves — DR · Drum Sampler + Drum Sequencer

User 2026-12-12 (decisions final; asked before leaving, "build it all, unattended"). Sources: lattice
`../lattice/packages/groove-mapper/src/engine/` (`fields.ts`, `grid.ts`, `mapping.ts`, `song.ts`, `params.ts`, `util.ts`)
and `../lattice/packages/time/src/build/rhythm.ts`. Builds on GR round 3 (GR.12 model, GR.14 UI): GM starts after them.

## User decisions
1. **A groove section declares the track's subdivisions.** Its division count n is also the grid of that track's piano
   roll. From the same controls the division can become a **MOS** (list of the aLbs with a + b = n, rotation) with one
   **hardness** control running ∞:1 → 1:1 → 1:∞ (3L5s crosses 8-equal into 5L3s), which sets the node offsets
   automatically; the user may then **offset nodes by hand on top**. "EDO : MOS = subdivisions : MOS groove."
2. **Swing** is one simple param: off-beats ± %, as the arpeggiator does it.
3. **Drum Sequencer**: a note device (like the arpeggiator) that is a demystified port of lattice's GrooveMapper. It
   must sound remarkably similar; ~80 params become a few understandable ones. A **held note gates it** (velocity =
   energy). Everything musical stays (feels, ghosts, open hats, perc, toms, fills, crashes, flams, keeper
   subdivisions, tempo thinning). **Bar-to-bar variation and automatic changing are dropped**: the user automates the
   generative params instead.
4. **Drum Sampler**: 16 free pads, each with a **role tag**; drawn MIDI plays pads, the sequencer plays roles.
5. Dropped (audio side, not sequencing): sidechain, texture, foley, round robin, velocity layers, auto level.

## GM · the groove as generator + offsets

`Groove` (pq/document/groove.h) stores what the controls say and the hand offsets; nodes are derived:
```cpp
struct GrooveMos { int32_t nL = 0, nS = 0, rotation = 0; };   // nL + nS == divisions; nL == 0: plain division
struct Groove {
  Ticks period = 0;                 // 0 = no groove
  int32_t divisions = 1;            // n: the track's grid inside the period
  GrooveMos mos;                    // optional
  float hardness = 0.0f;            // h ∈ [−1, 1] = (L − s) / (L + s): 0 equal, +1 the s steps vanish (nL equal),
                                    // −1 the L steps vanish (nS equal). L : s = (1 + h) : (1 − h); 2:1 is h = 1/3.
  float swing = 0.0f;               // [−1, 1], the off-beat (odd) divisions, grooveSwing's s (the arp's convention)
  std::vector<Ticks> offsets;       // n − 1 hand offsets (ticks) added to the generated dst; empty = none
  float amount = 1.0f;
};
std::vector<GrooveNode> grooveNodes(const Groove&);   // the ONE derivation: divide → MOS → swing → + offsets → normalise
```
- Generated dst of division k: `period · (cL(k)·(1+h) + cS(k)·(1−h)) / (nL·(1+h) + nS·(1−h))`, cL / cS = L / s steps
  before k in the MOS word (the maximally even word, `pq/tuning/mos.h` step pattern / the arp's Euclid, rotated).
  h at a simple ratio p:q lands on the /(nL·p + nS·q) grid exactly when the period divides. Swing then moves every
  second node (existing `grooveSwing` math; with a MOS it acts on the generated nodes). Swing alone = 1L1s per pair:
  `swing == hardness` there, one formula.
- Hardness is clamped so every step keeps ≥ 1 tick (normalise already forces strictly increasing dst).
- A node drag writes `offsets[k] = dragged dst − generated dst`. Changing hardness / swing / rotation keeps offsets;
  changing `divisions` or the MOS key clears them. `grooveDivide / grooveSwing / grooveResample / grooveReset` become
  setters on this form (Reset = offsets cleared). No migration (rule 6).
- **Figure** (what the Drum Sequencer reads; pq/document/groove.h, pure):
  `GrooveFigure { int32_t n; Ticks period; std::array<Ticks, kMaxFigure> src, dst; std::array<uint8_t, kMaxFigure> cls; }`
  (cls 0 = L / only class, 1 = s; kMaxFigure 64) from a groove, or the straight default (16ths of the bar) without one.

### GM.1 · model + generators (after GR.12)
Groove as above, `grooveNodes`, `grooveFigure`, `grooveMosList(n)` (every aLbs, a ≥ 1, b ≥ 1, a + b = n, incl.
non-coprime: 4L4s is swing), validation, serialize, hash; every reader of `Groove::nodes` goes through `grooveNodes`
(compile `addGrooveCycle`, editor, strip, roll). Property tests: h = 0 ≡ divide; h = 1/3 on 3L5s = the /11 grid
(E(8,11)); h → ±1 keeps monotone; h and −h on aLbs / bLas mirror; swing-only ≡ old grooveSwing; offsets survive a
hardness change. ARCHITECTURE groove section updated. Row: document model → `-Affected`.

### GM.2 · 👁 controls + the track grid (after GM.1 and GR.14)
- Groove header (strip + roll lane share it): Period, **Divisions**, **MOS** dropdown ("—", then the list for n, e.g.
  "3L 5s"), **Hardness** slider (centre = equal; ends labelled with the family it collapses to; shows L:s as a ratio;
  snaps to 1:1, 3:2, 2:1, 3:1, 4:1 and their mirrors within a few px, Shift free), **Rotation** stepper, **Swing ± %**
  (number shown), Amount, Reset (clears hand offsets). Node drags stay (now offsets).
- **Track grid**: in the piano roll of a clip whose track has a groove section there, grid lines and snap are the
  section's divisions (period / n, drawn as played, as today's warped lines), overriding the global `ViewContext`
  grid for that range; the grid chip says so ("8 · 3L 5s"). No section: the global grid as today.
- Tests through real dispatch (MOS pick → nodes move, hardness drag, a node drag then a hardness change keeps the
  offset, roll snap lands on the section's divisions); goldens for the header. Row: UI → `pq_tests_views`.

## DR · Drum Sampler

### DR.1 · Drum Sampler device (👁)
One hierarchy: a **Drum Sampler is a stock Instrument Rack preset** (racks.h Key Zones), 16 chains = 16 pads, each
chain a one-shot Sampler (the existing `meta:sampler`; Warp Off / one-shot, voices as few as the pad needs) on its own
key (pad k = key 36 + k), with per-pad gain / pan / pitch from the chain's own modules. New in the model: a chain
**role tag** `DrumRole { None, Kick, Snare, Hat, OpenHat, Ride, Bell, Tom, Perc, Shaker, Crash }` and a **choke
group** flag (Hat ↔ OpenHat by default). Face: a 4 × 4 pad grid (drop a sample on a pad, click to audition, role
dropdown per pad, the selected pad's sampler face below). Sample drop on a pad guesses the role from the file name
(kick / bd, snare / sd, hat / hh, open / oh, ride, bell, tom, perc / clap / rim, shaker, crash) — a guess the user can
change, nothing else automatic.
- CPU: a silent pad must cost ~nothing. Measure 16 loaded idle pads + a busy pattern (bench row, ship); if the rack
  path cannot idle cheaply, say so with numbers and file a Q before inventing a native multi-pad engine.
- `doc::drumRoleKeys(project, track, device)`: for each role the keys of the pads tagged with it, in pad order — of the
  first role-tagged rack after `device` on its track. The sequencer's only view of the kit.
- Tests: document (preset, role tag, serialize), playback (pad key → that sample, choke, drawn MIDI), views (drop,
  role change through real dispatch), parallel scenario. Row: engine/RT touched → `-Affected -Slow`.

## DR · Drum Sequencer (the GrooveMapper port, condensed)

### What GrooveMapper does (kept)
Per cycle (bar) it takes a **figure** (n onsets with gaps and length classes) and a **metric frame** (P beats in beat
groups, e.g. 2+2 or 3+2+2) and builds four fields over the cycle: **W** weight (cosines at 1, groups, P, 2P, 4P),
**A** bumps on group starts, **C** bumps on the other beats of each group (the last one strongest), **Lf** bumps half
way between beats. Each onset gets features (gap after / before, short / long, class depth, deviation from even,
"arrival"). Then roles, by a greedy scored pick with a minimum spacing:
| Role | Plays | Rule |
|---|---|---|
| anchor | Kick | best A (+ long gap after, shallow, consonant); one per group × density; onset 0 locked |
| pickup | Kick (soft) | a short onset right before an anchor, only when the figure is shuffled / dotted |
| counter | Snare | best C, never on an anchor, pushed away from anchors; one per group × density |
| ghost | Snare (soft) | short, weak onsets next to a kick / snare (before; after in Laid back) |
| flow | Hat / Ride | every onset (thinned by weight when the figure is dense); velocity from W |
| flow2 | Shaker | the same onsets, louder where W is weak |
| lift | Open Hat | best Lf (between beats), not on a snare; one per two groups |
| color / color2 | Perc 1 / 2 | Euclid k of n, rotated to the rotation that avoids kicks and snares |
| anchor2 | Tom | second-best A, off kick and snare |
A **feel** shifts where the fields are read (early / late) and scales roles. Around this: keeper subdivisions inside
long steps, slow-tempo keeper ghosts, tempo thinning (minimum inter-onset time per row), fills (hand groups of 2–4
notes, snare → toms high to low, crescendo, landing by feel), crash + kick on the landing, flams (coinciding rows
pulled apart by a per-feel signed offset), humanise.

### Params (80 → 8 knobs + 6 setup)
| Param | Range | What it does | Replaces |
|---|---|---|---|
| **Feel** | Even · Backbeat · Depth · Laid back · Push · Tension · Timeline | the feel table (below) | mode |
| **Density** | 0 … 2 (1) | how many kicks / snares / perc / opens; ≥ 1.1 moves the keeper to the Ride if there is one; × gate velocity | energy, density, keeper auto |
| **Ghosts** | 0 … 2 (1) | ghost snare count | ghost |
| **Open** | 0 … 2 (1) | open-hat (lift) count; with a Ride: bell accents | open, bell |
| **Subdivide** | 0 … 1 (0.25) | keeper splits long steps (golden split); slow tempi add keeper ghosts | subAmt, subOn, slowOn |
| **Fill** | 0 … 2 beats (1) | fill length at the end of each phrase; 0 = no fills | fillOn, fillFreq, fillLen |
| **Flam** | 0 … 1.5 (1) | how far coinciding drums are pulled apart | flamAmt, flamOn |
| **Humanise** | 0 … 1 (0.3) | timing jitter (0 … 10 ms σ) + velocity jitter together | human, velHum |
| Phrase | 1 · 2 · 4 · 8 · 16 bars (4) | where fills end and crashes land, counted from the gate note's start | phrase, grouping |
| Groups | Auto or text "3+2+2" | beat groups of the bar | groups |
| L steps / s steps | Auto · Off · a role | every step of that length class plays that role instead | lengths |
| Linear | off / on | one drum at a time, the most important wins | linear |
| Seed | integer | every seeded choice (ties, ghost velocities, fill shapes) | seed |

**Constants** (were params; values = GrooveMapper defaults, in one `constexpr` table with a line each):
regimes on; tempo→swing off and deleted (hardness is the groove's); thinning on (keeper 95 ms, others 110, ornaments
45, fills 50); slow target 280 ms, level 0.2; sub threshold 1.3, split position 0.5 (the golden point), 2-way; flam
width min(60 ms, 0.3 × the shorter neighbouring gap), vary 0.15, profile flat; fill density = 0.6 × Density, fill
"out" 0.3 (the borrowed-tree branch for > 0.5 is dead: not ported), toms 0.6, style by feel preference with the Seed;
choke → the sampler's choke group; foot hat with a Ride keeper on.

**Deterministic where GrooveMapper rolled dice per bar** (decision 3): no `vary`; a fill at EVERY phrase end when
Fill > 0 (inner phrase halves, lattice `phraseBounds` level 1 / 2, get 0.6 × length only when Phrase ≥ 4 and
Fill ≥ 1); crash + kick on every phrase start if a Crash pad exists; the anticipating feels (Push, Tension) put the
crash on the last step and tie through the 1, the others land per `landingIndex`; no over-the-barline carry. Keeper
subdivision choice is seeded per step, not per bar. Same inputs → same bar, every bar; change comes from automation.

**Feel table** = `MODES` (mapping.ts 28–125: tau, sign, ghost, ghostAfter, flow, lift, color, arr, extraKick, fractal,
timeline, land) + `COUPLE` (song.ts 92–177) + `FILL_PREF` (557–565), ported verbatim as one `constexpr` array of rows.

### Shape in pqdaw
- **Kernel** `pq/engine/drum_pattern.h` (+ .cpp): `drumBar(const DrumFigure&, const DrumFrame& {P, groups, barMs},
  const DrumParams&, DrumKitShape, barInPhrase, DrumBar& out) noexcept` — pure, fixed capacity (n ≤ 64 steps,
  ≤ 512 events), no allocation, bounded loops, doubles inside (parity with the JS), `mulberry32` / `hashN` / `gauss`
  ported bit-exact. `DrumEvent { step (−1: ornament), phase in the cycle [0, 1) on the PLAYED figure, role, velocity,
  offsetMs (humanise + flam), tomIndex, flags }`. One function per stage, named for what it does (`metricFields`,
  `stepFeatures`, `pickAnchors`, `pickCounters`, `pickGhosts`, `keeperFlow`, `pickLifts`, `rotateColor`,
  `subdivideKeeper`, `makeFill`, `placeCrash`, `thinByTempo`, `applyLinear`, `coupleFlams`), each with a 2–3 line
  comment in plain words; every magic number a named constant with its meaning.
- **Stage** `DrumSeqStage : NoteStage` (note_stage.h function pointers, like `ArpStage`): gate = any held note (its
  velocity scales Density; phrase bar 0 = the bar the gate starts in). At each bar start (and on a param / figure /
  kit change at the next bar) it runs `drumBar` into its own preallocated bar and plays it: event time =
  cycle start + phase · cycle (written step ticks through `StageClock::warp` for step events; ornaments by phase
  between their step's played ends) + offsetMs. Cycle = the bar (groove periods tiled; a period longer than the bar =
  that many bars). Emits NoteEvents on the role's pad key (several pads on a role: Tom high → low by `tomIndex`,
  Perc 1 / 2 = color / color2, others pad 0), fixed short gate (one-shots). Role keys + the figure arrive like the
  arp's tables (mailbox, off-thread built, RT read-only). `drumBar` cost measured (bench row); it runs once per bar
  on the audio thread — if a worst-case bar (n 64, Density 2) exceeds ~100 µs, split it across blocks or build bars
  ahead off-thread and say which.
- **Document**: `NoteStageKind::DrumSequencer`, a second entry in `makeTypes()` (note_devices.cpp) with params from
  the engine's `kDrumSeqParamInfo` (as `kArpParamInfo`); the arp-only seams generalised to "per kind"
  (`note_stage_render.h makeArpStage` → a `makeNoteStage(kind, …)`, project_link.cpp 1443–1457, note_pattern.cpp 65,
  note_flatten: the sequencer flattens as plain notes, no exact-identity composition). Offline render / Flatten /
  roll ghosts work through the same stage.

### DR.2 · kernel + fixtures (independent of GR / GM; first)
- Fixture generator `tools/fixtures/drum_pattern_fixtures.mjs` (runs lattice's own TS under Node from the lattice
  checkout; commit the script, JSON under `tests/engine/fixtures/`): for figures {16 straight, 8 straight, 12 (triplet
  8ths), 3L5s / 5L3s / 2L5s / 3L4s at L:s 2:1 and 3:2, swung 8ths 2:1, 7 in 7/8 with 3+2+2} × 7 modes × density
  {0.6, 1, 1.4} × ghost {0, 1} × 2 seeds: `gridAt` features and `mapBase` output (all nine role arrays).
- Acceptance: the port's role arrays equal lattice's on every fixture (same steps; velocities within 1e-4). Where an
  exp / cos ulp flips a tie, fix the port's order of operations, not the test. The phrase layer (subdivide, fills,
  crash, thinning, flams, linear) differs by design (deterministic): fixtures with lattice params set to the constants
  above and probabilities forced to 1 / 0 where that makes lattice deterministic (vary 0, fillFreq 1, overBar 0,
  crash 1, subAmt 1 or 0), compared per stage where it is the same function; otherwise property tests (a fill clears
  what `FILL_CLEARS` says, toms run high → low, velocities rise to the landing, no two keeper notes closer than 95 ms
  after thinning, flam offsets follow the feel's sign table, Linear leaves one event per 12 ms).
- RtScope allocation trap on `drumBar`; bench row. Row: engine → `-Affected -Slow` + the ship link.

### DR.3 · the note device (after DR.1, DR.2; uses GM.1's figure when merged, the straight default before)
Stage, document kind, lowering, ProjectLink (figure from the track's groove section at the bar, kit from
`drumRoleKeys`, re-published when either changes), offline render + Flatten, parallel scenario in
tests/engine/test_parallel.cpp, playback tests (gate on / off mid-bar, phrase position from the gate start, param
automation takes effect at the next bar, the groove's hardness moves the played times and not the pattern's steps,
no kit → silent). Row: engine → `-Affected -Slow`.

### DR.4 · 👁 panel
Feel selector + the 8 knobs in one row, setup params in a second, smaller row; a **pattern view** of the current bar
(rows = roles that have a pad, columns = the played figure's steps at their played positions, dot size = velocity,
ornaments between steps, the fill tinted) fed by an offline `drumBar` run (the `notePattern` seam), with the playing
step lit. Help text per param = the "What it does" column. Stock preset "Drum Machine": a track with Drum Sequencer →
Drum Sampler. Tests through real dispatch; goldens; a live check in a worker-launched pqdaw (screenshots in
docs/REVIEW.md). Row: UI → `pq_tests_views`.

## Lanes
- A: DR.2 → DR.1 → DR.3 → DR.4 (starts when w2 is free: GR.13 merged).
- B: GM.1 → GM.2 (starts when GR.14 is merged; GM.1 may start on a free lane once GR.12 is merged).
- Audit after the last merge: a reviewer agent on the port (fidelity vs lattice, leftover magic, RT rules).

### DR.6 · audit fixes (auditor 2026-12-13, read-only review at dbe480cb)
1. **Step classes come from the generator, not the MOS key**: `grooveFigure` cls = the step's length class as it SOUNDS —
   MOS word with the sign of hardness (h < 0: the word's L steps are the short ones; also when nL == nS, where
   `grooveSoundingMos(g).nL != g.mos.nL` is false: drum_kit.cpp ~265), swing-only = pairs classed by the sign of swing
   (so swung 8ths ≡ 4L4s at the same ratio: same figure, same pattern). One place decides; drum_kit.cpp uses it.
2. **Fills on small kits** (drum_pattern.cpp `makeFill`): voice fallback Snare → Tom → none; with neither, no fill and
   nothing is cleared. Never clear a role the fill will not replace with something audible.
3. **Loop wrap** (drum_seq.cpp ~429 / ~451): a wrap while the gate is held keeps the phrase bar counter and the
   `DrumCarry` (anticipated crash ties through the 1; fills still come in loops shorter than Phrase). Only a new gate
   or a seek by the user resets.
4. **Fill has no cliff**: phrase-end fill length = Fill beats; the inner (half-phrase, Phrase ≥ 4) fill appears only
   above 1 with length 1.2 × (Fill − 1) beats (2 → 1.2 = lattice's 0.6 × length), its crash with it. Default 1 = one
   fill + crash per phrase, as lattice averaged.
5. **Subdivide**: slow-tempo keeper ghosts only when Subdivide > 0; split probability = Subdivide × (0.5 + 0.5 · vf),
   vf = lattice's phrase-position factor (0 on bar 0, 0.35 at a leaf start, 0.65 inside, 1 on the last bar of a leaf:
   deterministic, a function of the bar in the phrase), restored for subdivisions only.
6. **Ride switch reads the Density knob alone** (gate velocity scales counts, not the keeper choice).
7. **Retime** (drum_seq.cpp ~398, ~432-452): a tempo / signature edit inside the running or pre-built bar re-times
   queued events; `retime` keys on each event's emitted flag, not nominal time (no replay of early flams, no drop of
   late ones).
8. **Tom order = pad order** (plan; drum_kit.cpp ~249), first tagged Tom pad = highest.
9. **Compound metres**: Auto groups in threes when the signature is x/8 with x divisible by 3 (6/8 = 3+3, 9/8, 12/8);
   presets 3+3+3 and 3+3+3+3 added; > 16 beats: say so in the panel instead of capping silently.
10. A section starting mid-bar: that bar plays straight and UNWARPED steps (no interpolation across foreign nodes).
11. Clarity in drum_pattern.cpp: the no-op at ~873-875, dead two-class branches (~511, ~1006) removed or justified,
    the unnamed rank weights (~1166-1213) named, internal flags that clash with `kDrumEvent*` (~686) renumbered.
12. Panel: a sample dropped on a pad guesses the role only when the pad's role is None; the Drum Sequencer panel fits
    the default Device view height (pattern view shrinks / the setup row folds) — no cut-off content.
13. Help text says where a knob does nothing: Ghosts / Open in Even, Subdivide on an even grid, "s steps" without two
    step lengths, Flam with Linear.
Fixture equality with lattice (mapping: all 1176 cases) must still hold; phrase-layer fixtures re-generated only where
items 4 / 5 change what "forced dice" means, and say which. Row: engine → `-Affected -Slow`.
