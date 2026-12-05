# FD: lane cables, Spread, Matrix — build your own reverb (user 2026-11-28, SPEC §15 "lanes and the matrix")

Reference: Septabee's Matrix module (Lost Robot, youtube SpL5pTq7ChA); Schlecht & Habets, "On Lossless Feedback Delay
Networks" (arXiv 1606.07729) and "Scattering in Feedback Delay Networks" (arXiv 1912.08888, the velvet / delay
feedback matrix).

## Design (approved by the user 2026-11-28)
- **A lane cable is a width-N cable** (N = 2, 4, 8, 16 total, not per ear). Width is the existing inferred attribute
  (`graph/infer.h:15,40`: mono < N, mono broadcasts, two different N > 1 is an error; `kMaxWidth` 64; `pack` /
  `channel` atoms; one 1-lane op per channel, state per (key, channel)). NOT note-voice lanes.
- Every existing module on a lane cable runs once per lane, unchanged. One Delay Tap = N delay lines; one Filter = N
  filters.
- **Lanes** fans stereo out to N lanes (L → even lanes, R → odd; mono → all). **Merge** sums back to stereo (even → L,
  odd → R, scaled 1/√(N/2)). **Unpack / Pack** convert between a lane cable and N separate cables.
- **Spread**: a source with a different value per lane (min, max, shape). Into a Delay Tap's time: N lengths. Into an
  LFO's phase: decorrelated modulation.
- **Matrix**: lanes in, lanes out, orthogonal at every setting, so a feedback loop through it never gains energy.
  `Mix` 0 = identity (separate echoes) … 1 = Hadamard (full mixing). `Stages` = velvet mode: Mix → short per-lane
  delays → Mix …; the inside is an ordinary group the user can open and edit. No decay, no in/out distribution: the
  loop is ordinary patching (cable back with a gain < 1, as for the Delay Tap, SPEC 2026-11-12).
- **Guard**: a soft clip that is exactly linear in [−1, 1] and bounded above it, at the Matrix output, default on;
  also a Math op so it can go in any loop. The matrix guarantees itself; the guard covers what the user patches in
  (boosts, resonance).
- **Lane mask**: any module on a lane cable can be limited to some lanes; the rest pass through.
- **A lane cable cannot reach the mixer** (or any stereo-only consumer): refused with the usual visible refusal until
  it is merged.
- **Depth is how far you open the same patch**, not a mode: Reverb panel → its 5–8 modules → masks / inside the Matrix
  → Unpack. A panel knob is a wire to something inside.

## FD.1 Scheduler: delay bounds by interval analysis; FDN loops run in sub-blocks (graph; lane A)
Today a loop through a Delay Tap runs per sample: `lowerBound` (`src/graph/src/schedule.cpp:919-985`) knows only
Const, ranged Param, `sr`, `mul`, `add`, `max`, `sub` of a const, `muladd`; the tap's time is
`lerp(Time, synced, Mode)` through a curve (`src/document/src/modules.cpp:1705-1709`), so the bound is unknown, the
delay floors at 1 sample (`schedule.cpp:1004-1005`) and `subBlockOf` (`schedule.cpp:992-1016`) returns 1.
- Replace `lowerBound` by an interval [lo, hi] propagated through the time expression: consts, ranged params, `sr`,
  add / sub / mul / muladd / min / max / lerp / clip / select, the curve atom's output range, bounded sources (sine and
  the other oscillators, phasor, `noise_step` by its range, tanh), and **per channel through `pack` / `channel`** (a
  per-lane time must not force per-sample scheduling). Unknown stays unknown (per sample), never optimistic: a wrong
  bound reads samples not yet written.
- **Cut choice**: the sub-block is the shortest bound among the delays that are CUT. A loop that contains long delays
  (the main taps) and short ones (the Matrix's stage delays, a chorus tap) must cut the long ones where that breaks
  every cycle and run the short ones in order inside the sub-block. Check what the scheduler does today and make the
  sub-block as long as the graph allows.
- Tests: an existing Delay Tap → VCA feedback loop now sub-blocks (assert the region's sub-block and bit-compare the
  render with the per-sample schedule, or within float noise if op order moves; memory: bit exactness not required
  where quality holds); a modulated tap (time · (1 + 0.01 · sine)) keeps a sub-block; per-lane times via `pack`;
  an unknown time stays per sample; a bound exactly at the block edge; an 8-lane FDN (pack of 8 delays + add/sub
  butterflies) schedules with sub-block = the shortest main delay.
- Bench (release A/B, then ship row in bench/RESULTS.md): Delay Tap feedback loop before / after; the 8- and 16-lane
  FDN per-sample vs sub-blocked.
- Verification row: DSP / JIT / engine (`-Affected -Slow`, ship `pq_bench_dsp` link once).

## FD.2 Width N through the document: lane cables, Lanes / Merge, Unpack / Pack (document + views; lane B)
Width > 2 has never run through a track. Known stereo assumptions (find the rest):
- a chain-path stereo signal into a meta device with mono outs is reduced to mid (`document/src/lower.cpp:2493-2503`);
- a same-track wire into a meta device's input is reduced to mid (`lower.cpp:2869-2878`);
- a wire into a param carries channel 0 only (`lower.cpp:2880`);
- the track starts at stereo (`lower.cpp:3504`); the `pack` atom block exposes only 2 inputs (`devices.h:107-108`).
Do:
- A width-N signal passes through groups, atom blocks and group modules (Delay Tap, Filter / EQ, VCA, Math, Noise,
  value blocks) per lane, no mid reduction. **A width-N wire into a param makes that param per-lane** (the module
  becomes N wide), in every wire mode (add / multiply / replace). Modules that are stereo by nature (pan, width,
  mixer strip, track output, sends) refuse width > 2: the existing wire-refusal / cut-wire path with a readable reason
  ("merge the lanes first").
- New modules (group-of-atoms, model: Delay Tap, `modules.h:42-56`, `modules.cpp:99,1649-1722`): **Lanes** (N chip
  2 / 4 / 8 / 16, default 8), **Merge**, **Unpack** (1 lane cable → N mono outs), **Pack** (N mono ins → 1 lane cable).
- Views: a lane cable is recognisable in the circuit / project patch view (thicker or a small N badge; pick what
  reads at a glance, one draw path for both views); node catalogue entries; small faces.
- Tests: lowering of a width-8 path through each module kind above (render: 8 impulses delayed by 8 per-lane times
  come out at the right samples after Merge); wide wire into a param in each mode; refusal at the mixer with its
  reason; Unpack → Pack round trip is identity; a feedback loop on the lane cable (Lanes → Delay Tap → VCA 0.5 → back)
  decays; stereo behaviour of every touched path unchanged (existing goldens must not move); an `RtScope` test on the
  new render path; placement of the new modules through real window events (memory: UI tests via real dispatch).
- Verification row: document model / lowering (`-Affected`).

## FD.3 Spread (after FD.2)
A source module, one output of width N. Params: `min`, `max` (automatable, wire targets), `shape`: Even (i/(N−1)),
Random (seeded, a Seed value), Scatter (mutually-prime-ish spacing for delay lengths: no two lanes in a small-integer
ratio; choose and document the rule). `N` chip; when its output is wired to a module on a lane cable it adopts that
cable's N if the document can tell (else the user sets it; a mismatch is the usual width error).
value_i = min + (max − min) · t_i, t_i constants per shape and seed, so FD.1's interval analysis sees through it.
Face: the N values as ticks on a line (the video's visualiser), min / max handles draggable. Tests: each shape's
values; Scatter's ratio rule; into Delay Tap time → N impulse times; face drag through real dispatch; one golden.
Verification row: one module's logic + its face.

## FD.4 Matrix + Soft Clip (after FD.2; needs FD.1 only for speed)
- **Mix**: log2 N stages of butterflies on `channel(x, i)` pairs, each a rotation by θ = Mix · 45°
  (a' = c·a − s·b, b' = s·a + c·b; c, s at param rate), repacked. Orthogonal for every θ, also while θ moves. Built
  from existing atoms so it fuses inline (no kernel call); if the measured cost says otherwise, one atom.
- **Stages** (1 … 4): a group containing [Mix → per-lane delay] × (Stages − 1) → Mix. Stage delays: constant per lane,
  ≥ 1 sample, distinct, spread over a `Smear` time (ms) that doubles per stage, chosen to decorrelate (velvet rule,
  cite the paper's choice). Opening the Matrix shows these blocks; follow how existing modules with a structural
  option rebuild their inside and what happens once the user has edited it (record as a Q).
- **Guard** toggle (default on): y = sign(x) · (min(|x|, 1) + e / (1 + e)), e = max(|x| − 1, 0): identity in [−1, 1],
  C1, bounded by 2, branch-free. The same expression is a new Math op "Soft Clip".
- Face: N chip, Mix knob, Stages, Smear, Guard; small and consistent with the Delay Tap / Math faces.
- Tests: ‖out‖² = ‖in‖² for random input at Mix 0, 0.3, 1 and while Mix is swept at audio rate, N = 2 … 16, every
  Stages (energy over the whole response); Mix 0 is identity, Mix 1 equals the Hadamard matrix up to signs / order;
  Lanes → Delay Tap (Spread times) → Matrix → VCA g → back: bounded for g = 1 over 60 s (lossless: energy constant
  within tolerance), decays for g < 1, and with g = 1.5 the guard keeps |out| ≤ 2; Soft Clip exact identity inside
  ±1; RtScope; face golden; controls through real dispatch.
- Verification row: DSP (`-Affected -Slow`, ship bench link) if a new atom, else module + lowering.

## FD.5 Lane mask (after FD.3 / FD.4)
A per-module setting on any module sitting on a lane cable: which lanes it processes. Lowering: pick the masked
lanes (`channel`) → run the module at that narrower width → repack with the untouched lanes passed through, so a
masked-out lane costs nothing (CPU rule), stateful or not. UI: a strip of N dots on the module, shown only when its
cable has lanes; click toggles, drag paints. All lanes on = no wrapping at all. Tests: allpass on lanes 0–3, lowpass
on 4–7 of one cable; mask change keeps the other lanes' filter state; dots through real dispatch.

## FD.6 Reverb (group preset + panel) (last)
A group, not a new engine: Lanes(8) → sum with feedback → Delay Tap (time × Spread Scatter) → damping filter →
Matrix (Mix 1, Stages 2) → decay gain → back; a Matrix (Stages 2–3) before the loop as input diffusion; Merge;
dry / wet. Panel: Size, Decay (seconds: per-lane gain 10^(−3·t_i / T60) from the lane's delay time, at param rate),
Damp, Mod (depth of a slow LFO with Spread phases on the tap times), Predelay, Mix. Presets Room / Hall / Plate as
saved inner patches behind the same panel. Measure: ship CPU per instance at 8 and 16 lanes against the Delay device;
RT60 within 10 % of the Decay knob at 500 Hz; no ringing mode > 6 dB above the mean in the tail spectrum (Scatter
check). 👁 REVIEW entry; the user's ear decides the presets.

## Lanes
FD.1 ∥ FD.2 → FD.3 ∥ FD.4 → FD.5 → FD.6.

## FD.10 Lane tabs: per-lane values on the module itself (user 2026-11-28; after FD.9, same files)
"If I have an EQ with 8 dots on that's effectively 8 parallel EQs — couldn't we just tab through them and apply
different values? Each dot is a tab you click through." Approved 2026-11-28 with: **click selects the lane, double-click
turns it on / off; no mute state** ("mute is a VCA set to 0 applied to what you want").
- **Model**: a param of a module on a lane cable is one value ("All") plus optional per-lane overrides. No override =
  the lane follows All. Stored per param per lane index; an N change keeps the overrides of lanes that stay, new lanes
  follow All. No migration (no user projects).
- **Lowering**: a param with overrides lowers as `pack` of N values (All where there is none), the same form a lane
  cable into a control already gives, so FD.1's interval analysis and the per-lane kernels see nothing new; a param
  without overrides lowers exactly as today (same IR / hashes). Cables into the control still add per lane on top.
  Value blocks' and knobs' curves / units apply per lane as for All. Cost: N param-rate values instead of one
  broadcast, only for params that have overrides; nothing per sample.
- **UI**: no lane selected = All: every control edits All, as today. **Click a dot** = select that lane: the module's
  controls (closed face, opened panel, Device view panel, the EQ's curve / nodes, readouts) show and edit that lane's
  value; an edit creates the override. Click the selected dot again (or Esc / click on empty canvas) = back to All.
  **Double-click a dot** = lane on / off (FD.5's mask; replaces click-toggle, drag-paint, Ctrl+click solo and
  double-click reset). Dots show three things at a glance: on / off, selected, has overrides. Editing All while lanes
  have overrides moves All only (overridden lanes stay); a context menu on a dot: Reset Lane (drop its overrides), Copy
  Lane to All, Reset All Lanes. One undo step per gesture. The selected lane is view state, not document state.
- **Automation**: targets All only for now; an automated param's overridden lanes keep their override (state it in a Q).
- **Displays**: the EQ / filter response and any face readout follow the selected lane; All shows the All curve
  (optionally the overridden lanes ghosted, if cheap).
- **Tests**: document ops (set / reset / copy, N change, undo); lowering (no overrides = identical IR; overrides =
  pack; a Spread cable adds on top); render: an EQ Band on 8 lanes with 8 hand-set frequencies == 8 mono EQ Bands bit
  for bit; an allpass / filter with four hand-set lanes; a delay loop whose per-lane times are overrides still
  sub-blocks; every gesture through real window events at three zoom levels (click select, click again deselect,
  double-click on / off, knob drag edits only the selected lane, context menu items); goldens for the dot states.
- Verification row: document model / lowering (`-Affected`); `-Slow` + ship link only if graph / dsp is touched.

## FD.11 / FD.12 Lane pages: tab look, master page, live spread (user 2026-11-29; after FD.10, same files)
"When there's N dots above a module and you flip between them, they [should] actually have a tab look … make it look 3d a
bit like pages stacked on each other … there should be a master page that controls every single one simultaneously that
you're on by default … to the left of the node a small column hitched to the side of it [with] buttons to apply spread
… declaring a max and min." Answers 2026-11-29: master edit = **relative shift** (every lane moves by the same amount);
spread = **live per-knob range** (min / max / shape stay editable, like a modulation range in a VST); shapes = the Spread
module's Even / Random / Scatter (no smear, no extra shapes for now). Runs before VP.

### FD.11 Model: lanes are offsets from All; the master page moves every lane; the tab strip (document + lowering + views)
- **Model** (replaces FD.10's absolute overrides; no migration): a lane's value is
  `lane_i = clamp01(All + spread_i + delta_i)` in the control's **normalised knob space** (0..1, before the value
  block's curve / unit), then mapped through the curve as All is. `delta_i` is the lane's own tweak (FD.10's
  `value__l<i>` param now stores this offset); `spread_i` comes from FD.12 (0 until then). Editing All moves All only and
  therefore every lane (relative shift for free, also under automation and macros; this removes Q?-FD.10-b's "an
  automated control's overridden lanes keep their override"). Editing on a lane page sets `delta_i = v − All − spread_i`.
  Clamping happens at evaluation only, so pushing All to an edge and back restores the shape. Reset Lane = its delta 0;
  Copy Lane to All = All := that lane's value, every delta and the spread cleared (all lanes equal it); Reset All Lanes =
  every delta 0 (the spread stays; FD.12's Clear removes it).
- **Lowering**: a control with any delta lowers as the All runtime param (broadcast) + a pack of N per-lane offset
  params, added and clamped in normalised space before the curve; no deltas (and no spread) = today's IR exactly
  (same hashes). Editing a delta stays a runtime param write (no recompile; the first one may compile once, as FD.10).
  Cost: N param-rate adds + clamps per such control per block, nothing per sample; state it in PROGRESS.
- **Tab strip (look)**: above the module, an **All** tab first (selected by default: the master page), then the N lane
  tabs (FD.10's dots become tabs). The module body reads as the front page of a stack: 2–3 card edges drawn behind it,
  each offset up-right by a few px with a soft shadow, slightly darker; the selected tab is joined to the body (same
  fill, no border between them), unselected tabs sit back (darker, lower, behind the top card). On a page flip the
  front card does a short slide + fade (~120 ms, animating only during the flip; no idle redraw). Each tab still shows
  on / off (double-click toggles; off = dimmed / hollow) and "has own values" (a mark on the tab). All carries an "All"
  label / glyph. Click a lane tab = that page; click All (or Esc / empty canvas) = master. Never below FD.9's 22 px on
  screen. The same strip wherever FD.10 shows lane dots (opened panel, Device view).
- **Displays**: on All, lanes that differ are drawn as ticks on the knob arc (and ghosted on the EQ curve if FD.10's
  display path makes it cheap); on a lane page the controls show that lane's absolute value.
- **Tests**: document ops (delta set / reset / copy, N change keeps deltas, one undo step per gesture); lowering (no
  deltas = identical IR; deltas = All + pack); automation of All moves every lane (render: EQ Band on 4 lanes with deltas
  while All is automated == 4 mono bands with the offset automation); clamp-and-return keeps the shape; gestures through
  real window events at three zooms (tab click, All click, Esc, double-click on / off, knob drag on All moves all lanes,
  on a lane page only that lane); goldens for the tab strip (All selected, lane selected, lanes off, has-values).
- Verification row: document model / lowering + views → `-Affected`; add `-Slow` + the ship `pq_bench_dsp` link if
  graph / dsp / JIT is touched. 👁: REVIEW.md entry with the golden paths.

### FD.12 Spread column: live per-knob range (views + document; after FD.11)
- **Model**: per control, optional spread params beside `value`: `value__sp_lo`, `value__sp_hi` (normalised offsets from
  All, lo ≤ hi, default 0 / 0 = no spread), `value__sp_shape` (Even / Random / Scatter), `value__sp_seed`.
  `spread_i = lo + (hi − lo) · t_i` with the **same t_i as the Spread module** (FD.3; share the function, don't copy
  it). Params, so saved / pasted / undone / preset-carried; lo / hi are runtime param writes (no recompile); shape / seed
  change the packed constants (a recompile is acceptable; measure it). Moving All moves the whole range.
- **Column**: a narrow column hitched to the module's left edge, shown only when the module is on a lane cable with
  N > 1 (and its panel / Device view equivalent): **Spread** (tool toggle), the shape (Even / Random / Scatter; Random has
  a re-roll that bumps the seed), **Clear** (removes the spread of the last-spread / hovered control; Shift = every
  control of the module). With Spread on, dragging a knob sets its range instead of its value: vertical drag widens
  symmetrically around All, Alt-drag moves only the end nearest the pointer (if another gesture reads better in use,
  choose it and state it in a Q); Esc or clicking Spread again leaves the tool. One undo step per drag.
- **Knob face**: a control with a spread draws its range as an arc band (lo..hi around All's angle, clamped) with the N
  lane values as ticks, always visible on the master page; on a lane page the band is faint and that lane's tick is
  highlighted. Lanes that are off are hollow ticks.
- **Tests**: spread_i per shape (shared with FD.3); lowering (spread only = All + pack); automation of All moves the
  range; spread + a lane delta add; column gestures through real window events at three zooms (toggle tool, knob drag
  sets lo / hi not value, Alt-drag one end, shape buttons, re-roll, Clear, Esc); one render check (EQ Band on 8 lanes,
  Even spread on frequency == 8 mono bands at those frequencies); goldens for the column and a spread knob on All and on
  a lane page.
- Verification row: as FD.11. 👁: REVIEW.md entry.

## FD.13 Lane strip v2: back to the dot pill, scales with the module, hover help (user 2026-12-05) 👁
"The new page tabbing thing looks like ass, it was looking pretty decent before and I just wanted a couple ui changes.
Now there is zooming bugs if you zoom in and out, the buttons should stay a fixed reasonable size relative to the size
of the module. Also idk what the buttons to the left of it do, mousing over should tell you what everything does in the
bottom left." References: docs/reviews/FD.13/before-fd11-dots.png (the liked look) and fd11-tabs-now.png.
- **Look**: FD.11's model stays (All master page, offsets, spread); only the strip changes. Restore the pre-FD.11 dot
  pill (same pill, dots, on / off / has-values states). Add an "All" chip at the pill's left in the same style (selected
  by default). The selected dot (or All) gets a short tab joining it to the module's top edge so it reads as the open
  page. The stacked-pages hint is one or two thin offset outlines of the module's own shape behind it (same corner
  radius, darker), not a separate light card frame around the node. No other chrome.
- **Size**: the pill, the dots, the tab joint and the Spread column scale with the module like its own face (node-space
  sizes, multiplied by zoom), at FD.9's size at 100 % zoom; replaces FD.9's "never shrinking on screen" rule. Fix the
  zoom bugs: reproduce at many zoom levels (in, out, fractional, during a zoom gesture) and make hit areas match drawing.
- **Hover help**: a general mechanism: every control can carry a name + one-line description; hovering shows it in the
  bottom-left of the status bar (Ableton-style info line), cleared on leave. Cover now: lane dots (lane i, on / off,
  has own values, click / double-click / right-click), All, every Spread column button (what it does + the gesture),
  the patch-view knobs / faces' controls, the toolbar. Then any other control whose widget already has a tooltip-like
  name. Spread column icons may get clearer glyphs if cheap.
- **Grab bug** (user 2026-12-05: "I can't seem to grab an EQ filter meta module when it's in the x8 state"): reproduce an
  EQ (filter meta module / group) on an 8-lane cable: grabbing / dragging it by its body and header must work at every
  zoom; find what takes the press (lane strip, Spread column, stacked-page outlines, the group's own hit rules) and fix
  it generally (only drawn parts hit; a module body always wins over decoration). Test it through real events.
- Tests: real-dispatch at three zooms (dot click / All click / double-click on / off / Spread tool; hits match drawing);
  hover shows and clears the info line; goldens for the strip at 50 / 100 / 200 % and the info line. Verification:
  pq_tests_views default tier (+ pq_tests_ui if the info line lives in src/ui).
