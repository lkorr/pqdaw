# UX · Floating editors (Blender-like windows), themes, then sweeps (user 2026-12-19)

The user (away, "do not pause and ask any questions"): after the LX / BR17 leftovers,
1. an optional **floating piano roll**: clicking a MIDI clip opens it in a movable window that can stay open while
   the user works elsewhere (circuit view, arrangement ...), with faint dotted translucent "tether" cables from the
   window to where the clip is in the background; a setting switches between today's docked (Live-like) clip view
   and the floating one, for A/B testing;
2. the same for the **circuit view**: a floating circuit (project patch) window so the circuit and the track lanes
   are visible at once instead of one or the other;
3. **styles and colour schemes** inspired by the user's mocks;
4. then open-ended **sweeps**: optimisation, bug fixes, UI improvements, JIT CPU.

Decisions taken by the orchestrator (no questions while the user is away; most reversible choice each time; logged
as Q?-UX-* at merge):
- **D1** One setting per editor, in Preferences → Look (a new page or the existing UI page): "Clip editor: Docked |
  Floating" and "Circuit: In place | Floating". Saved in the app settings (not the project). Default Docked / In place
  (today's behaviour), so nothing changes until the user flips it.
- **D2** Floating windows reuse `ui::FloatingWindow` (KB.help2: overlay layer, move by title, resize by edges, app
  keeps working under it). The editor inside is the **same widget** (ClipView / ProjectPatchView), not a copy, so
  "functions identically" holds by construction.
- **D3** One floating clip editor; clicking another MIDI clip retargets it (a pin button in its title bar keeps it on
  its clip; then a click on another clip opens a second window). Geometry remembered per window in the view state.
- **D4** Tethers: from the window's nearest edge to the clip's rectangle wherever it is drawn (arrangement lane,
  project-patch lane, Session slot if any); faint (≈ 25 % alpha), dotted, in the theme's cable colour, drawn by the
  overlay layer's paint (no extra widget work while idle). If the clip is off screen the tether ends at the screen
  edge in its direction with a small arrow. The circuit window's tethers go to the track(s) whose circuit it shows.
- **D5** Themes: the existing `pq::ui::Theme` struct is the token set. Each mock becomes a named Theme preset (colour
  tokens) plus, where the mock changes how things are drawn (striped ribbon cables, toothed group frames, LED
  readouts, hex knobs, etched background), a small set of **style flags** read by the painters (cable style, group
  frame style, knob style, background art). Colours first (cheap, all themes), style flags second (one at a time).

## PR · Floating piano roll
- PR.1 👁 Setting + the floating clip window: the setting (D1), a FloatingWindow hosting the ClipView (D2) opened by
  clicking a MIDI clip anywhere a click opens it today (arrangement, project-patch lane, drum / note lanes), retarget /
  pin (D3), geometry remembered, Esc / × close; the docked detail view shows the device chain instead of the clip in
  Floating mode. Keyboard focus, Ctrl+Q, Ctrl+D, transport keys work in the window exactly as docked. Tests through
  real dispatch (open, move, resize, edit a note, retarget, pin, close; the docked mode unchanged).
- PR.2 👁 Tethers (D4): dotted translucent cables from the window to the clip, following scroll / zoom / window moves,
  off-screen arrows; drawn only when something moved (no per-frame cost while idle). Goldens for both modes.

## CW · Floating circuit window
- CW.1 👁 Setting "Circuit: In place | Floating" (D1). Floating: the arrangement stays in the main area and the
  project patch (or a track's circuit) opens in a FloatingWindow (the same ProjectPatchView), toggled by the usual
  circuit-view key / button; tethers (PR.2's drawing code, shared) from the window to the track lanes it shows.
  Selection is shared both ways (selecting a track in the lanes scrolls the circuit window to it and the reverse).
  Tests through real dispatch.

## TH · Styles and colour schemes (mocks: user scratchpad `mock/`, copied to tests/views/fixtures/themes/ref/)
The mocks (all 1600×900 renders of the same project):
- A Cream Board: light cream canvas, red trace bundles (striped multi-line cables), toothed group frames, black chips.
- B Night Etch: today's dark layout, background art etched faintly, red glow cables, glossy orb knobs.
- C Ribbon & Silicon: devices as chips with LED readouts, striped ribbon cables, cream group sockets, hazard stripes.
- D Mandala Tiles: red line-field canvas, ornate cream tiles for groups, hex rosette knobs, medallion collapsed groups.
- E1–E5 / F1–F5: colour-only variants on today's devices: Existing Slate, Oxblood Red, Amber Scope, Verdigris, Plum Orb
  (E = palette around schematic devices, F = "devices in their normal form, theme around them").
- TH.1 👁 Theme presets (colours only): Theme becomes selectable at runtime (Preferences → Look → Theme), every
  painter reads the live theme (no cached constants left; find and fix what does not follow), presets: Slate
  (today), Oxblood, Amber Scope, Verdigris, Plum Orb, Night Etch, Cream Board (light). Switching repaints at once and
  is saved in the app settings. Goldens: one scene per preset.
- TH.2 👁 Style flags (D5): cable style (plain / glow / striped ribbon / trace bundle), group frame (rounded / toothed /
  ornate tile), knob style (arc / orb / hex rosette / LED readout), background art (none / etched / line field).
  Presets Night Etch, Cream Board, Ribbon & Silicon, Mandala Tiles set them. Painters stay cheap: style chosen once
  per paint, no per-element branching in hot loops; measure frame time before / after on a big project.

## SW · Sweeps (open-ended, after the above)
Rotating passes, each a task with its own branch and report, repeated while the user is away:
- SW-J JIT CPU: profile the stock projects + the user's tickets' projects (bug_reports/**/project.pqd) in ship, take
  the top costs and make them general (kernel pairs, vectorisation, region rates, constant folding, dead paths).
- SW-B Bugs: open tickets in bug_reports/, Q?-items with an obvious answer, failing / flaky tests, crash dumps.
- SW-U UI: consistency pass over faces / panels / menus (spacing, clipped text, hover help, keyboard parity).
- SW-P App performance: idle CPU, frame time, project load, cable refresh (the < 1 ms check failing on main).
Rules as everywhere: no sound-quality trades without the user (the ×16 loop-rate question stays open), no stubs,
measured numbers in PROGRESS / bench/RESULTS.md.

## Rules for every task
As docs/plans/LX.md "Rules for every task". UI tasks: views default tier + the goldens that move, gestures through
real dispatch, no playback suites. TH / SW-J that touch painters or kernels: measure.
