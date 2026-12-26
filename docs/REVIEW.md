# Waiting for user review

Visual/UX work (👁 tasks) and anything else the user should look at. Use this format:

```
## <task> · <date>
- What to look at: <command to run, e.g. `build/release/src/app/pqdaw.exe --screenshot lines out.png`, or a path to a committed PNG>
- What was matched against: <PQ Meter file / Ableton reference / spec section>
- Known differences: …
```

## T0.7 Window + Vulkan renderer · 2026-10-20
- What to look at:
  - The committed golden: `tests/ui/golden/test-pattern.png` (800×480). Or regenerate it at any size: `build/release/src/app/pqdaw.exe --screenshot test-pattern out.png --size 1280x768`.
  - The live window: `build/release/src/app/pqdaw.exe --scene test-pattern` (static test pattern; idle = no redraws; since T3.9 plain `pqdaw.exe` opens the DAW). `--animate`, or press `A`, drifts the glow blobs so you can see paced continuous redraw. Drag-resize the window (it should redraw live during the drag), minimise/restore, `Esc` quits.
  - Rows, top to bottom: header strip + α14 grid; pixel-aligned band-colour swatches, alpha-blend overlaps, an 8-step white alpha ramp; AA rounded rects at fractional positions (radius 0, 2, 4, 8, 16, pill); gradients (horizontal, vertical fade on a rounded rect, 4-corner); textured quads (Magma ramp, 8×8 checker nearest / linear / tinted); a clipped panel of additive glow blobs, heat dots, and an alpha overlay drawn after the additive pass.
- What was matched against: PQ Meter's theme tokens (`src/ui/theme.h`: backgrounds, accent, violet, waveform colours, band colours, Magma ramp) and its blending (straight alpha; additive = `SRC_ALPHA, ONE`, as in `modules/face.cpp`). AA is ImGui/PQ Meter-style geometric feathering (1 px ramp centred on the edge).
- Known differences: none vs PQ Meter on colour handling (both blend in gamma space on a UNORM target). Rounded rects are geometric rather than SDF (see QUESTIONS Q11). No text yet (T0.8). The glow sprite is a 64×64 atlas texture (`exp(-3r²)·(1-r²)` falloff), not PQ Meter's per-module glow passes; T0.9 ports those.

## T0.8 Text · 2026-10-20
- What to look at: the committed golden `tests/ui/golden/text.png` (800×480), or `build/release/src/app/pqdaw.exe --screenshot text out.png`; live: `build/release/src/app/pqdaw.exe --scene text` (`--animate` or key `A` animates the two meter readouts, to see tabular figures hold still). Rows: header (SemiBold 14 + right-aligned 12 px); the size ladder (Regular 12/13/14, SemiBold 13/14); 24 px SemiBold tabular readouts; kerning and Inter's contextual alternates (`->` becomes an arrow); tuning strings (¢, ·, √, ≈, ±, arrows); the same line with full vs light hinting; band-colour text and the grid-label token (white α70) on the panel; dark-on-light; translucent text over a gradient; a label clipped to its box.
- What was matched against: SPEC §11 / §15 (hinted bitmap glyphs at integer sizes 12/13/14, no MSDF; Inter); PQ Meter `src/ui/settings_theme.h` for the sizes and text colours (226,230,240 / 134,140,158).
- Known differences / decisions to judge: (1) glyphs are hinted with Inter's own TrueType hints (FreeType v40 = vertical-only in practice) and positioned with HarfBuzz's linear advances, each glyph origin rounded to a whole pixel. Hinted per-glyph advances were tried first and looked worse (uneven letter/word spacing: "foxjumps", "t he" at SemiBold 13). (2) Grayscale AA, no LCD subpixel AA, no gamma tweak on coverage. (3) The "light" hinting row is there to compare; full is the default. (4) Inter lacks ♯ ♭ ♮ (QUESTIONS Q16). PQ Meter itself draws its UI with ImGui's ProggyClean bitmap font; that stays for signal readouts per SPEC §15 and is not part of this task.

## T0.9 PQ Meter line primitives · 2026-10-20
- What to look at: the committed golden `tests/ui/golden/lines.png` (800×480), or `build/release/src/app/pqdaw.exe --screenshot lines out.png --size 1600x960` (positions scale; line widths stay in pixels); live: `build/release/src/app/pqdaw.exe --scene lines --animate` (traces, spectrum and the palette-track position move). Panels: (top-left) scope sine at PQ Meter's defaults (1.4 px, glow 0.35) through `splinePath`, plus an orange sine from one control point per 24 px (dots) whose smoothness is all Catmull-Rom, with additive glow; (top-right) a dense noise burst as a min/max envelope band (`scopeEnvelope`) and a Neon-coloured zig-zag whose spikes are bevelled (`smoothPolylineCols`, turns > 120°); (middle) a noise spectrum with PQ Meter's layering (gradient fill, 3-pass level-weighted bloom, body, bright core) through a custom Ice gradient, and a `splineSmooth`ed peak-hold line; (bottom) the ten colormaps and a PaletteTrack strip blending Magma → Ice → Viridis.
- What was matched against: PQ Meter `src/ui/smooth_line.h`, `src/ui/gradient.h`, `src/ui/palette_track.h`, `src/ui/theme.h`, `src/modules/spectrum.cpp` 200–325 and 1340–1405, `src/modules/oscilloscope.cpp` 860–892. Same constants (0.75 px feather, 2.5× miter clamp, bevel past 120°, ≤ 24 steps per segment, ≤ 6000 spline points, bloom 7×/4×/2.2× at α .07/.11/.17, body 1.9×, core 0.85× brightened by 0.30 + 0.45·level).
- Known differences: the signals are synthetic (no analyser yet), so this checks the drawing, not PQ Meter's DSP/ballistics. Glow blend: QUESTIONS Q17. PQ Meter's scope draws its glow passes from i = 3 down, and the i = 3 pass has alpha 0; the port skips that invisible pass.

## T0.7-fix2 Widget-grade draw-list primitives · 2026-10-21
- What to look at: the committed golden `tests/ui/golden/primitives.png` (800×480), or `build/release/src/app/pqdaw.exe --screenshot primitives out.png`; live: `build/release/src/app/pqdaw.exe --scene primitives --animate` (the Freq knob, fader B and the XY handle move). Zoom in (4–8×) on the borders and separators: they should be exactly one pixel wide at full alpha, with no feathered smear; curves (knob rings, LEDs, pill toggles, rounded corners, triangles) use the 1 px geometric AA ramp.
  - Top: header with a dark + highlight 1 px separator pair and transport glyphs (triangle, square, circle, arc + arrowhead). Left: an "Auto Filter" device (rounded 1 px border, title bar with a disclosure triangle, four knobs with track arc, value arc, an outer modulation arc with round caps and a pointer, vertical separators; footer with pill toggles and LEDs). Right: a "Mixer" panel (square buttons with crisp borders, collapsed chain rows with right-pointing disclosure arrows, a separator pair, four faders with crisp ticks and rounded thumbs).
  - Bottom-left: an XY pad filled with the bilinear 4-corner gradient (no diagonal crease), 2 px border, crosshair hairlines, ring handle. Bottom-right: raw checks — discs r = 1.5…20, rings 0.5…5 px thick (the 0.5 px ring is fainter by design: its coverage is kept as alpha), 6 px arcs alternating butt/round caps at fractional centres, nested 270° rings, knob arcs, triangles in four orientations at fractional positions, a hexagon (convex poly), rect strokes 1/2/3 px, rounded strokes r = 2/4/8/pill, and 1 px separators at integer and half-pixel y (identical by the snapping rule) plus a 2 px one.
- What was matched against: Ableton Live's default dark theme (by eye; scene-local colours, the real token set comes with T3.x) and the M0 review findings M1/M2. AA is the same ImGui/PQ Meter geometric feathering as `addRoundedRectFilled`.
- Known differences / decisions to judge: (1) rect and rounded-rect strokes are drawn inside the rect (Ableton-style borders); circle and arc strokes are centred on the radius (path semantics). (2) The 4-corner gradient fix changed the `test-pattern` golden: it was regenerated deliberately and the diff was confined to the gradient rect (x 600–783, y 188–235, max 26/255, which is the old crease). (3) Inner corners of a rounded stroke are clamped to a 0.5 px radius. (4) Circles/arcs scale their tessellation radius so the polygon has the true circle's area (otherwise every disc is ~0.13 px too small on average).

## T0.7-fix3 HiDPI content scale · 2026-10-21
- What to look at: the committed goldens `tests/ui/golden/text@1.25x.png`, `text@1.5x.png`, `text@2.0x.png` and `test-pattern@{1.25,1.5,2.0}x.png` (800×480 logical = 1000×600 / 1200×720 / 1600×960 device px), next to `text.png` / `test-pattern.png`. Regenerate any: `build/release/src/app/pqdaw.exe --screenshot text out.png --scale 1.75`. Live: `build/release/src/app/pqdaw.exe --scene widgets-core` follows the monitor's scale (drag the window to a monitor with another Windows scale, or change Settings → Display → Scale while it runs); `--scale 1.5` forces one.
- What was matched against: SPEC §11 (crisp hinted integer-px text, no MSDF) and the M0 review H2 recommendation (logical layout snapped to device px, font roles at round(role·scale), line widths and feathers in device px).
- Known differences / decisions to judge: font sizes at 125 % (15/16/18 for 12/13/14) and 1 device-px hairlines at 200 % (QUESTIONS Q31). Glyphs are rasterised at the device size with the font's own hints, so 150 % is not a scaled-up 100 % (letter shapes differ slightly; that is the point).

## T3.2 Ableton theme tokens, base controls, default keymap · 2026-10-21
- What to look at: the committed goldens `tests/ui/golden/widgets.png` (1040×720) and `tests/ui/golden/widgets@1.5x.png` (1560×1080), or regenerate: `build/release/src/app/pqdaw.exe --screenshot widgets out.png [--scale 1.5]`. Live: `build/dev/src/app/pqdaw.exe --scene widgets` (every control works; right-click the Menus panel for the context menu; the Tuning… button opens the popover; hover Solo for the tooltip). In a dev build, edit `assets/themes/ableton-dark.json` while it runs: the window re-themes within 0.5 s.
  - Top-left matrix: every control in Normal / Hover / Pressed / Focused / Disabled (forced states): label, button, toggles off/on (activator "1", solo "S", arm dot, generic "Loop"), number box (Focused shows the type-in with the text selected), horizontal fader, knob with a modulation ring, text field (Focused: "Track" selected, caret), dropdown, scrollbar.
  - Right: a "1 Bass" strip (activator/solo/arm, output chooser, vertical fader, three PQ Meter-style stereo meters: quiet, warning zone, hot with a latched clip lamp; Pan (bipolar) and Send A (modulated) knobs; tempo box), and an open popover under "Tuning…".
  - Bottom: the 70-colour clip palette (one swatch selected) and an open context menu with shortcuts, a disabled item, separators, check marks, the Grid submenu open (nested Tuplet ▸).
- What was matched against: Ableton Live 12's default dark theme, by memory only (no Live install/screenshots available to the worker; QUESTIONS Q47). Meters: PQ Meter `src/modules/level_meter.cpp` (colours, zones at −18/−6 dBFS, peak cap, hold tick, clip lamp). M0 review M10 contrast targets.
- Contrast (WCAG, computed from the theme file by `tests/ui/test_controls.cpp`): panel/background 1.23:1, raised/panel 1.19, panel/field 1.17 (target ≥ 1.15); primary text on panel 9.90, on raised 8.29, on button 6.46, on hovered button 5.35, on field 11.46, on menu 9.21; secondary text on panel 5.58, on raised 4.67, on menu 5.19 (≥ 4.5); disabled text on panel 3.44, on disabled button 3.06, on menu 3.20 (≥ 3); dark text on orange/yellow/blue/red accents 9.42 / 11.04 / 7.39 / 5.17; white on menu highlight 6.02; primary text on text selection 5.01; tooltip 8.01; clip names ≥ 4.97 on every palette colour (dark text on rows 1–4, light text on the dark 5th row, picked by `clipTextFor`); focus ring vs button fill 4.46.
- Known differences / decisions to judge: (1) all colours are approximations, tune them in the file (hot reload); (2) knob value arcs and on-states are orange, the modulation ring is PQ Meter blue; (3) the number box uses proportional digits (tabular costs atlas space, Q47); (4) radius-2 corners on controls (Live 12 looks nearly square; set `metrics.radius.control` to 0 for square, which also paints ~40 % faster); (5) behaviours listed in Q49 (toggles flip on press, Shift = ×0.1, fader track press jumps, modal menus, outside click consumed); (6) menus/popovers draw a soft 2-layer drop shadow; Live's menus on Windows are native, ours are themed.

## T3.7 Views module, app shell and project I/O · 2026-10-21
- What to look at: the committed golden `tests/views/golden/shell.png` (1280×800, empty project), or regenerate: `build/release/src/app/pqdaw.exe --screenshot shell out.png --project tests/views/fixtures/empty [--scale 1.5]`. Live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/small` (96.5 BPM, 7/8, loop on) or `--scene shell` for a new project. Try: Space / Shift+Space (the position readout runs; nothing sounds until T3.17), drag the tempo / signature / loop boxes (each drag is one Ctrl+Z), the loop switch, Shift+Tab, Ctrl+Alt+L, the Clip / Device selectors, the splitters, hover anything for the info view (bottom-left), Ctrl+S / Ctrl+Shift+S / Ctrl+O / Ctrl+N (SDL file dialogs; unsaved changes ask first), close the window with unsaved changes.
- What was matched against: Ableton Live 12's main window from memory (SPEC §9: control bar top, browser left, track area centre, detail view bottom, info view bottom-left; status line with view selectors bottom-right). T3.2's theme tokens; no new colours.
- Known differences / decisions to judge (QUESTIONS Q58/b/c): the track area and detail view are empty placeholders until T3.8 / T3.11 (the detail view says "No clip selected" / "No devices"); no browser (M5) and no tap / metronome / follow / CPU meter in the control bar; play lights orange, not green; the position readout cannot be dragged; the info view shows only controls that have info text (all shell controls do).

## T0.6-fix2 · 2026-10-21 · ASIO driver events on real hardware
- What to do: run `build/release/src/app/pqdaw.exe --sine 440 --seconds 30 --backend asio --device "Focusrite USB ASIO" --level -30`, and while it plays (a) open the Focusrite control panel (`pqdaw --asio-panel --device "Focusrite USB ASIO"` in another terminal, or the Focusrite app) and change the buffer size, then the sample rate; (b) in a separate run, unplug the interface.
- Expected: (a) the stream reloads and keeps playing (counters printed at the end show the reset/buffer-size/rate change and a reopen, 0 failed); (b) the run stops cleanly with an error, no crash.
## T3.8 Arrangement view: display and navigation · 2026-10-21
- What to look at: the committed goldens `tests/views/golden/arrangement-basic.png` and `arrangement-zoomed-out.png` (1280×800, fixture `tests/views/fixtures/arrangement`: 8 tracks with a nested group Keys ▸ Pads and a folded group FX, looped and deactivated clips, Degree / just-ratio / cents notes, a 31-EDO track, tempo change at bar 9, 3/4 from bar 17, loop bars 5–9, four locators), and the updated `shell.png` (empty project: empty lanes). Regenerate: `build/release/src/app/pqdaw.exe --screenshot arrangement-basic out.png --project tests/views/fixtures/arrangement [--scale 1.5]`. Live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/arrangement` — Ctrl+wheel / ruler drag zoom, Shift+wheel scroll, click the ruler (start marker), Space (playhead, follow paging), Z / X, = / -, Ctrl+Shift+F, fold triangles, overview click/drag.
- What was matched against: the user's Live 12 Arrangement View screenshot (`reference/inspiration/live12/arrangement.png`, not committed): colours sampled into `arrangement.*` theme tokens; headers on the right; overview above the ruler; loop brace under the bar numbers; time ruler at the bottom; dashed grid lines on blue-grey lanes with alternate-bar shading.
- Known differences / decisions to judge (QUESTIONS Q71): the header's mixer section is reserved but empty (T3.10); no returns / Main at the bottom yet (T3.10); clip bodies are a darkened clip colour with dark notes (our reading of Live's MIDI clips; the screenshot has no clips); no "Drop Files and Devices Here" text; tempo/signature markers share the locator row; group lanes show a translucent member summary.
## T3.11 Piano roll: EDO mode and note editing · 2026-10-21
- What to look at: the committed goldens `tests/views/golden/pianoroll-12edo.png`, `pianoroll-31edo.png`, `pianoroll-velocity.png` (1280×800, the detail view raised), or regenerate: `build/release/src/app/pqdaw.exe --screenshot pianoroll-31edo out.png --project tests/views/fixtures/pianoroll-31edo [--scale 1.5]`. Live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/pianoroll-12edo` opens the shell; until the arrangement (T3.8) can select a clip nothing is shown in the clip view, so use the screenshot scenes (or select the clip from a test) for now.
  - 12edo: a C–Am–F–G progression with bass and melody, velocities 52–127 (note colour = clip colour faded towards grey with lower velocity), a 5/4 (cyan border, triangle pointing down: it lies below E) and a 1270 ¢ Cents note between C#4 and D4, one deactivated note (grey); the virtual fundamental's harmonics of 1/4 as faint teal guides labelled 2…10.
  - 31edo: k\31 labels on the white keys (the diatonic 0 5 10 13 18 23 28), equave numbers 3 / 4 on the degree-0 rows, a 4:5:6:7 chord, a 7/4 and an 11/8 off-grid.
  - Velocity: a 32-note sixteenth run with a velocity ramp and accents, every 4th note selected (lighter notes and white stem heads).
- What was matched against: Ableton Live 12's MIDI note editor from memory (keys at the left, ruler with loop brace and start/end flags, velocity lane with stems, Fold / Scale buttons above the keys, clip box at the left); the roll's colours (`roll.*` theme tokens) follow the user's Live 12 screenshot palette (blue-grey backgrounds, low-contrast grid; Q47) while the rest of the chrome keeps T3.2's greys until the retheme.
- Known differences / decisions to judge: Q77 / -b. No playhead in the clip view yet; no note-name labels inside notes; the clip box shows values but does not edit start/end/signature (only the loop switch); notes have no rounded corners (Live 12's are square too); the harmonic guides may be busy in dense ranges (lines closer than 3 px are skipped).
## T3.13 MOS wheel: region chart · 2026-10-21
- What to look at: the committed goldens `tests/views/golden/mos-chart-default.png` (800×600: the whole octave, 5L 2s selected at 7\12 = 700 ¢, EDO markers up to 31edo, temperament ranges, other bands greyed) and `mos-chart-zoomed.png` (655–745 ¢ around 5L 2s at 18\31: EDO markers m\n with cents and L:s, temperament bars, the hover card over 7L 2s). Regenerate: `build/release/src/app/pqdaw.exe --screenshot mos-chart-zoomed out.png [--scale 1.5]`. Interactive use arrives with T3.14's popover (the chart is not in the shell yet).
- What was matched against: mos-explorer's canvas (`index.html` drawAxis / drawMOS / drawEDOs / drawTemperaments / drawGeneratorMarker / drawSizeScrollbar, read from the code: band alphas 0.5 / 0.7 hover / 0.85 selected / 0.12 greyed, white active border, collapsed→equalized colour by generator, the 48-px EDO spacing rule, widest-first temperament packing, 26-px rows at the default row scale), restyled with surfaces from the user's Live 12 screenshot (theme group `mosChart.*`).
- Known differences / decisions to judge (QUESTIONS Q79): generator snapping to visible EDO markers (Alt bypasses); a working size scrollbar at the right edge (disabled in the explorer); the value in a red pill above the axis; Inter 12/13 px labels that drop to shorter forms instead of shrinking; temperament bars are not wiki links; the hover card shows UDP too.
## T3.9 Arrangement editing · 2026-10-24
- What to look at: the committed golden `tests/views/golden/arrangement-selection.png` (1280×800, fixture `tests/views/fixtures/arrangement`): a time selection over Piano … Strings, bars 5–7 (the light band; the three rows tinted as selected; Just Chords and Pad 31 outlined because the band touches them), and those two clips being Alt-dragged (copied) two rows up and two bars later, the drag still running: the copies are drawn on Bass and Piano from bar 7 while the originals stay. The detail view shows Just Chords (selecting a clip shows it in the clip view). Regenerate: `build/release/src/app/pqdaw.exe --screenshot arrangement-selection out.png --project tests/views/fixtures/arrangement [--scale 1.5]`.
- Live: `build/release/src/app/pqdaw.exe` now opens the DAW with an empty project (the test pattern is `--scene test-pattern`); `build/release/src/app/pqdaw.exe --project tests/views/fixtures/arrangement` for content. Try: click a clip (the piano roll shows it), Shift / Ctrl+click, drag a clip's title (snaps relative to the grid, across tracks), Alt+drag, drag a clip's end, drag in empty space or a clip's body (time selection), Ctrl+A, Delete, Ctrl+C / X / V, Ctrl+D, Ctrl+E, Ctrl+J, Ctrl+L, Ctrl+Shift+M, Ctrl+I, Ctrl+Shift+D, Ctrl+Shift+Delete, `0` on a clip and on a track (click its header), right-click for the grid menu, Ctrl+1–5, double-click a clip (the clip view opens and takes the keys), Esc during a drag, Ctrl+Z after each.
- What was matched against: Ableton Live 12's arrangement editing from memory (title bar moves, edges resize, body = time selection, selected tracks' lanes lighter); colours are existing theme tokens (`arrangement.laneSelected`, `clip.selectedBorder`); no new tokens.
- Known differences / decisions to judge (QUESTIONS Q82): the time band is a translucent white over clips too (Live inverts the clip's colours inside the selection); the dragged clips look exactly like clips (no translucency); track headers do not show their selection yet (T3.10 restyles headers); no auto-scroll while dragging at the view edges; the paste target is the first selected track's row; insert / duplicate / delete time need a time selection (no length dialog).
## T3.14 MOS wheel: circle view and popover · 2026-10-24
- What to look at: the committed goldens `tests/views/golden/mos-circle-5L2s.png` (440×560: 5L 2s at 18\31, Lydian root, hardness 1.67 (5:3), Meantone in the centre, JI markers), `mos-circle-modmos.png` (5L 2s at 7\12 in Aeolian with the 7th raised one chroma: green "MODMOS" tag and step pattern, the "#" degree in amber, the 300-¢ step labelled L, the reset button) and `mos-wheel-popover.png` (1600×900: a 12-EDO melody clip, the wheel opened for it with 5L 2s chosen; the roll behind already shows 7 rows per octave from the live preview, the clip box chip reads "5L 2s · 696.77¢ ·…"). The three piano-roll goldens changed only in the clip box's first row (the tuning chip). Regenerate: `build/release/src/app/pqdaw.exe --screenshot mos-wheel-popover out.png [--scale 1.5]`.
- Try live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/pianoroll-12edo`, select the clip, click the chip under the clip name (or Ctrl+Shift+W): drag the chart's marker or the hardness slider and watch the roll morph; ◀ gen ▶ / ◀ step ▶; the arrows to the parent / child MOS; drag a dot round the circle (MODMOS); EDO field + Enter; Scala…; Temperament…; then Apply / Enter / click outside (one Ctrl+Z undoes it) or Esc (nothing changes).
- What was matched against: mos-explorer `drawMOSCircle` (index.html ~3693–4650) and its handlers, read from the code: slice fills 0.25 / edges 0.6 / 5-px rim arcs 0.9, L in the region colour for the hardness and s toward its complement, MODMOS step colours interpolated, red tonic, amber JI ticks with complexity-graded alpha, degree cents outside with # / b, the temperament name at the centre, the explorer's parent (amber ▲) / child (blue ▼) arrows; surfaces from the user's Live 12 screenshot (`mosCircle.*`).
- Known differences / decisions to judge (QUESTIONS Q83): commit on close (Esc cancels the whole visit); the hardness slider is in L/s, not linear in the generator, with notches; mode buttons on their own row; fewer JI labels (fixed font sizes); no colour smoothing; the zoomed chart's EDO labels can overlap at this width (T3.13's spacing rule).
## T3.10 Track headers, groups and mixer section · 2026-10-24
- What to look at: the committed goldens `tests/views/golden/tracks-mixer.png` (1280×800, fixture `tests/views/fixtures/mixer`: six tracks incl. a group, two returns pinned at the bottom with Post / Pre, the master; volume boxes with their teal bars, pans, the Pad activator off (its clip grey), Lead soloed (blue S) and routed to Keys, Bass armed (red) on the 31-EDO main tuning, Pad on a private 22-EDO, sends on the 64-px rows, Piano selected (lighter header), PQ Meter meters with fixed levels) and `mixer-view.png` (Ctrl+Alt+M: the same project as vertical strips, the master pinned right). The arrangement / shell / piano-roll goldens changed because every header now has its mixer section and the master row sits under the tracks. Regenerate: `build/release/src/app/pqdaw.exe --screenshot tracks-mixer out.png --project tests/views/fixtures/mixer` (and `mixer-view`).
- Try live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/mixer`: drag a volume / pan / send box (Shift fine, double-click to type, Delete resets), click activators (and `0` with several titles selected), S (Ctrl-click adds), arm, Post/Pre on a return, the output chooser, the tuning chip (left: MOS wheel; right: assign a main tuning), right-click a title (rename, insert, group, colour…), Ctrl+T / Ctrl+Alt+T / Ctrl+G / Ctrl+Shift+G / Ctrl+R, drag a header's bottom edge, Ctrl+Alt+M; Ctrl+Z after each.
- What was matched against: the user's Live 12 screenshot (`reference/inspiration/live12/arrangement.png`): box borders #000A0F, activator #FFC658, arm #FF5559, Post #FFC658, volume teal #007969, pan blue #3C6AB6, meter wells #031117, separators #0F2026, selected header #3D4F55 (theme group `mixer.*`); solo blue and the send bar colour are own values (not in the screenshot).
- Known differences / decisions to judge (QUESTIONS Q89): the mixer view replaces the arrangement instead of docking under it; the tuning chip lives under the track name; no "Mixer / Track Volume" choosers in the master's name area (automation choosers come with T3.15); sends beyond three per line need a taller track; meters show nothing until T3.17 feeds them.
## T3.12 Piano roll: scale / MOS layouts and live morph · 2026-10-24
- What to look at: the committed goldens (1280×800) `tests/views/golden/pianoroll-5L2s-prop.png` (5L 2s at 18, Ionian, Proportional: rows at true cents with the gaps as the intervals; the s-step keys (degrees 2 and 6) greyer than the L keys by the hardness blend, tonic keys amber with the equave number; a 7/4 note off the grid), `pianoroll-5L2s-equi.png` (the same clip Equidistant: one equal lane per degree), `pianoroll-5L2s-near-collapse.png` (717 ¢, s = 9 ¢: the two rows across each small step close to half blocks facing each other, the s keys at full `keySmall`), `pianoroll-5L2s-over-31edo.png` (31-EDO lines behind 5L 2s; the clip box reads "EDO Grid 31-EDO"), `pianoroll-scala.png` (Ptolemy's just major from a Scala definition: three step sizes, the 13 Cents note marked off the 4/3 row). `mos-wheel-popover.png` changed: the roll behind the popover now shows the previewed 5L 2s proportionally. EDO goldens are unchanged (the new clip-box rows appear only for scale tunings). Regenerate: `build/release/src/app/pqdaw.exe --screenshot pianoroll-5L2s-prop out.png --project tests/views/fixtures/pianoroll-5L2s` (likewise -equi / -over-31edo; `pianoroll-5L2s-near-collapse` and `pianoroll-scala` with their own fixture dirs).
- Try live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/pianoroll-5L2s`, click the clip: drag the clip box's Generator box up past 720 ¢ (rows and notes morph every frame; past 3 the next MOS takes over; release = one Ctrl+Z), the Layout button (the centred row stays), EDO Grid (type 31), then with B on Alt-click between rows (a Cents note on a 31-EDO line) and Up/Down on it; open the MOS wheel (chip or Ctrl+Shift+W) and drag its marker: the roll follows in place.
- What was matched against: mos-roll.js `layoutRows` (~747–860; numerically, 50 cases × both layouts, ±0.5 px), `drawOrder` (small steps under large, selected on top), `drawGutter` (keys = the blocks, labels skipped when crowded), `toggleLayout`; the hardness colour blend from index.html `drawMOSCircle`; surfaces from the Live 12 screenshot. New tokens `roll.keyTonic/keyLarge/keySmall/keyExtra/pitchLine/edoLine/edoEquave`.
- Known differences / decisions to judge (QUESTIONS Q92): the zoom is a lane height (an equave ≈ 240 px by default); notes keep the clip-colour velocity look (the explorer colours by octave); no key accent bars; the subtle s-key tint at moderate hardness (5:3 → a third of the way to keySmall) is the formula, not a bug; the overlay EDO is view state (not saved) and Alt-draw is the only way to draw on it; Esc does not cancel a Generator drag.
## T3.17 Project lowering and playback link · 2026-10-24
- Listen offline first (no device involved): `build/release/src/app/pqdaw.exe --project tests/app/fixtures/playback --render playback.wav` (6 s: the clips plus a 2 s tail; or `--seconds N`), then open `playback.wav`. The fixture: Lead in 31-EDO (degrees 0, 10, 18, 31, then a 0+18 dyad; panned a little left, −3 dB, sent to the Echo return), Mos in 5L2s (generator 705 ¢, degrees 0 2 4 5 7 in eighths) inside the group Grp whose volume rises from −18 dB to 0 dB over the first second, and a muted track that must stay silent. Peak about −12 dBFS. The committed golden is `tests/golden/audio/project_playback.wav` (the first 2.5 s).
- Live: `build/release/src/app/pqdaw.exe --project tests/app/fixtures/playback` (default WASAPI device, shared, 48 kHz; `--asio` / `--backend asio --device "<driver>"`, `--buffer N`, `--exclusive` choose another). Space plays from the start marker, Shift+Space continues; click a note in the piano roll to audition it; while playing try: drag a note (heard at its next occurrence), the volume / pan / send boxes, the activator (mute), S (solo), Ctrl+T (a new track: no click), delete a track while it sounds (it fades out), Ctrl+Z. The meters in the headers and the mixer view (Ctrl+Alt+M) move while sound plays.
- Instrument: `stdlib/instruments/basic_synth.pqp` (Q15 A): a soft sine with a little 2nd/3rd harmonic under an exponential ADSR, quiet on purpose. Judge whether its tone and level are pleasant enough until Operator (M4).
- Decisions to judge: QUESTIONS Q95 (pan laws, implicit sends, 2 ms gain smoothing, what "1 recompile" counts) and Q96 (interpreter only, the idle sleep and device suspend, 48 kHz only).

## T3.15 · Automation lanes (👁)
- Goldens: `tests/views/golden/automation-lanes.png` (lanes under Drums / Bass (overridden: grey) / Piano (5L 2s generator) / Pad (not automated: dashed) / Lead (volume, send, activator), a time selection with selected breakpoints, "Re-enable Automation"), `tests/views/golden/automation-mode-over-clips.png` (A: every track's chosen envelope over its clips, header choosers, a breakpoint drag with its value readout). Regenerate: `pqdaw --screenshot automation-lanes out.png --project tests/views/fixtures/automation`.
- Please check: the envelope red / grey and the handles against Live 12, the lane header layout (chooser across the header, + / −), the veil over clips in automation mode, the display scales (QUESTIONS Q97 item 4), the gestures (item 3), where "Re-enable Automation" sits.
## T3.18 Audio preferences + device manager · 2026-10-24
- What to look at: the committed goldens `tests/views/golden/audio-prefs.png` (ASIO: one Audio Device chooser + Hardware Setup, 2 in / 2 out, 48 kHz, 64 samples, latency 1.65 · 3.94 · 5.58 ms, CPU 2.1 %) and `audio-prefs-wasapi.png` (WASAPI exclusive: separate input / output devices, input channels disabled, 192 samples, idle stream). Both are rendered from a scripted device list, not your machine's. Regenerate: `build/release/src/app/pqdaw.exe --screenshot audio-prefs out.png [--scale 1.5]`.
- Live, with the Focusrite (keep the monitor volume low; the test tone defaults to −36 dBFS and cannot exceed −12):
  1. `build/release/src/app/pqdaw.exe --project tests/app/fixtures/playback`, press Ctrl+, : the window opens on the current device (first run: WASAPI shared, the system default, 48 kHz). Ctrl+, again or Esc closes it.
  2. Driver Type → ASIO, Audio Device → Focusrite USB ASIO. The status line should read "Running · Focusrite USB ASIO · 48000 Hz · … samples" (or "Idle (stream stopped)" after a second of silence), the latency readout the driver's figures. Press Space: the fixture plays.
  3. While it plays: Buffer Size 64 → 128 → 256 (each a short gap, playback continues at the same place), In/Out Sample Rate 48000 → 96000 (a slightly longer gap: the project is compiled again at 96 kHz; pitch and tempo must be unchanged), then back to 48000. Driver Type → WASAPI (exclusive), Buffer 192; → WASAPI (shared); → ASIO again. No crash, no stuck notes, playback resumes each time.
  4. Hardware Setup (ASIO): the Focusrite panel opens. Change its buffer size there while playing: the status line shows "the driver reset its stream (…)" and the Buffer Size chooser follows. Change its sample rate there: the DAW follows the driver's rate ("the device runs at … Hz: the engine follows").
  5. Test Tone → On: a 440 Hz sine at −36 dB on outputs 1/2 (Tone Volume / Frequency boxes change it live). CPU Usage shows the callback load while the stream runs, 0.0 % when idle.
  6. Hot-plug: with ASIO or WASAPI selected and playing, unplug the Focusrite: the status line says "No audio device …" (the playhead keeps moving silently). Plug it back in: it reopens by itself within a second or two and plays on.
  7. Quit and start again: the last choices are restored (`%APPDATA%\pqdaw\settings.json`). Afterwards set the Focusrite back to 48 kHz if you changed it.
  - Opt-in automated check on this machine: `$env:PQ_TEST_AUDIO_DEVICE=1; $env:PQ_TEST_ASIO_DRIVER="Focusrite USB ASIO"; build/release/tests/pq_tests_audio.exe -tc="live*"` (≈ 3 s of a −30 dBFS tone: WASAPI shared → exclusive → ASIO).
- What was matched against: Ableton Live 12's Preferences → Audio tab from memory (Driver Type, Audio Device / Input / Output Device, Hardware Setup, Channel Configuration, Sample Rate, Buffer Size, latency, Test Tone / Tone Volume / Tone Frequency, CPU usage); colours are the existing popover / control tokens (no new theme tokens).
- Known differences / decisions to judge (QUESTIONS Q102): only the Audio tab exists; channel configuration is a count (first N inputs / outputs), not Live's per-pair dialogs; WASAPI input is chosen and saved but opens only with recording (M6); the Test Tone toggle is labelled "On" and lights orange when on; a rate change drops sounding notes (the project is compiled again at the new rate); no CPU meter in the control bar (only here); no menu bar, so Ctrl+, is the only way in.
## T3.2-fix1 Retheme from the Live 12 screenshot · 2026-10-24 (👁)
- What to look at: the regenerated goldens (all theme-driven scenes): `tests/ui/golden/widgets.png`, `widgets@1.5x.png`; `tests/views/golden/shell.png`, `arrangement-basic.png`, `arrangement-zoomed-out.png`, `arrangement-selection.png`, `tracks-mixer.png`, `mixer-view.png`, `automation-lanes.png`, `automation-mode-over-clips.png`, `pianoroll-12edo.png`, `pianoroll-31edo.png`, `pianoroll-velocity.png`, `pianoroll-5L2s-prop.png`, `pianoroll-5L2s-equi.png`, `pianoroll-5L2s-near-collapse.png`, `pianoroll-5L2s-over-31edo.png`, `pianoroll-scala.png`, `audio-prefs.png`, `audio-prefs-wasapi.png`, `mos-chart-default.png`, `mos-chart-zoomed.png`, `mos-wheel-popover.png` (the `mos-circle-*`, `widgets-core`, `text`, `test-pattern`, `lines`, `primitives` goldens did not change). Live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/mixer`; `--scene widgets` for the gallery.
- Side-by-side comparison (local only, never committed; it contains crops of the private screenshot): `%TEMP%\pqdaw-retheme\comparison.png` (on the author's machine `C:\Users\Luke\AppData\Local\Temp\pqdaw-retheme\comparison.png`; one row per scene, `comparison-0.png` … `-6.png` separately; `comparison-before.png` = the same with the old goldens). Regenerate: `python %TEMP%\pqdaw-retheme\compare.py <repo root>` (Pillow: our golden left, the matching screenshot region right); the sampling scripts `sample.py` / `text.py` / `contrast.py` are in the same folder.
- Sampled values (screenshot `reference/inspiration/live12/arrangement.png`, 1908×1021, Live 12 at 100 %; pixel = the modal colour of the region, text = the glyph-core colour of large / bold glyphs since Live uses ClearType):
  - `surface.background` #16282E: menu bar, transport bar, the 7–9 px gaps between panels.
  - `surface.panel` / `track.header` / `track.lane` #26383F: browser, detail view, status bar, header area, arrangement lane, transport fields.
  - `surface.raised` / `surface.highlight` / `track.headerSelected` / `track.laneSelected` #3D4F55: browser column-header strip (Rank / Date / Name), Tuning / Groove panel titles, the selected track's row.
  - `track.laneAlt` #223339: alternate beat shading in the lanes.
  - `surface.sunken` / `surface.divider` / `field.fill` / `control.track` #0F2026: the Main track's Mixer / Track Volume choosers, routing 1/2 fields, the 2-px dividers between header rows and browser columns, the unfilled part of the Main volume box.
  - `control.fill` #08191F: S / H / W / Set / Pause buttons. `control.fillPressed` #031117: meter wells. `control.border` / `field.border` / `menu.border` / `tooltip.border` #000A0F: 1-px edge of header buttons and number boxes; `clip.text` #000A0F too (the darkest sampled ink: #0F2026 would give 4.4:1 on the worst palette colour).
  - `control.value` #007969: value fill of the Main volume box, Global Amount 100 %, the 1.00x box.
  - `accent.primary` / `accent.activator` / `accent.focus` / `field.borderFocus` #FFC658: lit loop switch, track activators (1 / 16 / 19 / 21), status-bar button. `accent.arm` #FF5559: lit arm button. `text.onAccent` #0F2026: the number in a lit activator.
  - `text.primary` #D6CDA8: browser items ("EQ Eight"), "Drop Files and Devices Here", "Track Volume", "S". `text.disabled` #82918F: "Edit", "Collections", "Library" (Live's dim label grey; also the focused-panel outline). `text.secondary` #BCC0AE: the ruler / time-ruler label colour #B0B5A3 lightened to 4.6:1 on `surface.raised` (QUESTIONS Q107 item 2).
  - Geometry: transport fields 17 px high (`size.control` 18 → 17), track-header and browser rows 19 px (`size.row` 20 → 19), controls square (`radius.control` 2 → 0), panel corners ≈ 3 px (`radius.panel` 3 kept), capitals 7 px high (fonts: body 13 → 12, title 14 → 13; small / numeric 12, bodyStrong 13 kept; see Q107 item 4). Track name column 107 px and mixer section ≈ 186 px in Live vs 110 / 180 here: close, unchanged (view code, not tokens).
  - Own values (not in the screenshot): hover / disabled control shades, `control.valueDisabled`, thumbs and needle, menus (fill = window colour), selection row (steel blue kept), tooltip, text selection, caret, scrollbars, lit solo (#5EA8E6 = `mixer.soloOn`), the clip palette (unchanged).
- Existing view groups (`arrangement.*`, `mixer.*`, `automation.*`, `roll.*`, `mosChart.*`, `mosCircle.*`) were already sampled from the screenshot and match the new base palette (same #16282E / #26383F / #3D4F55 / #0F2026 / #FFC658 / #007969 values): unchanged.
- Known differences / decisions to judge (QUESTIONS Q107): our control bar is a panel row with dark buttons, Live's transport is the window colour with panel-coloured fields (needs a code change); Live separates panels with window-colour gaps and rounded panel corners, our shell uses 1-px dividers (layout code); track headers are taller here (ViewState heights) and Live's text is smaller (Ableton Sans with ClearType vs hinted Inter); knob arcs and fader fills are now teal like Live's slider fills (knobs are not in the screenshot); pressed drag-box text and "on" toggles are amber #FFC658, not the old orange #FFA33D.
## T3.x-fix-look Readability (M3 review UI §3–§10, M18, L15, L17, L18) · 2026-10-24 (👁)
- What to look at: every regenerated golden (all deliberate; fonts, control bar, gutters and the collapsed detail view change them all): `tests/ui/golden/widgets.png`, `widgets@1.5x.png`; `tests/views/golden/shell.png`, `arrangement-basic.png`, `arrangement-zoomed-out.png`, `arrangement-selection.png`, `tracks-mixer.png`, `mixer-view.png`, `automation-lanes.png`, `automation-mode-over-clips.png`, `pianoroll-12edo.png`, `pianoroll-31edo.png`, `pianoroll-31edo-1.5x.png`, `pianoroll-velocity.png`, `pianoroll-5L2s-prop.png`, `-equi.png`, `-near-collapse.png`, `-over-31edo.png`, `pianoroll-scala.png`, `audio-prefs.png`, `audio-prefs-wasapi.png`, `mos-chart-default.png`, `mos-chart-zoomed.png`, `mos-circle-5L2s.png`, `mos-circle-modmos.png`, `mos-wheel-popover.png`, `mos-wheel-popover-1.5x.png`. Viewed by the worker: tracks-mixer, mixer-view, arrangement-basic, pianoroll-31edo (+1.5x), mos-wheel-popover (+1.5x). Live: `build/release/src/app/pqdaw.exe --project tests/views/fixtures/mixer`.
- Side-by-side with your Live 12 screenshot (local only, never committed): `%TEMP%\claude\C--Users-Luke-Desktop-programming-pqdaw\dfac3531-26ba-4982-8040-8670fbc65a2c\scratchpad\bl_side_by_side.png` (Live on top, `pqdaw --screenshot arrangement-basic --size 1908x1021` below) and `bl_side_by_side_zoom.png` (transport right half + track headers at 2×). Regenerate with `bl_side.py` in the same folder.
- What changed:
  1. **Type**: 11-px roles (Q107.4 option B): small / body / numeric Regular 11, track names SemiBold 11 (bodyStrong), titles SemiBold 12. The glyph atlas now uses 2 R8 pages for the 5-scale font set (2 MiB GPU, measured; was 1 MiB).
  2. **Control bar** (Q107.1 option B): the window colour #16282E with panel-coloured fields and switches (#26383F), like Live's transport. New on the right: the selected track's tuning chip (no track selected: the first main tuning; click opens the MOS wheel) and a CPU meter ("CPU 13 %"; it reads the audio device's callback load twice a second while playing, never while stopped, so idle stays at zero frames).
  3. **Panels** on the window colour with 6-px gutters (theme metric `size.gutter`; Live: 7–9 px): around the track area, between it and the info / detail views, above the status line.
  4. **Detail view collapsed** until a clip is shown in it (the first clip selected or double-clicked opens it; after you hide or show it yourself, your choice stands).
  5. **Piano roll JI guide** (M18): the harmonic numbers moved off the notes into a strip at the note area's right edge (panel-coloured band, labels never overprint); when F's own line is out of view a chip pins it to the corner it lies beyond ("F = 1/8 · 32.70 Hz ↓"); the clip box's new **Harmonics: JI** switch hides the whole guide.
  6. **Label collisions** (L18): one helper (`views/src/common/labels.h`); the MOS chart's EDO-marker rows ("23\40 7\12 29\49 3\5", "690.0¢700.0¢710.2¢") and axis labels skip a label that would touch a placed one; a band's name keeps clear of the size column ("132L 11s"); sliver rows of a collapsing MOS get no key number.
  7. **Mixer** (L17): the pan box shows a thin bar along its bottom edge instead of a full-height fill + centre marker (no strike-through of "C" / "12R"); tuning chips too narrow for the name show the compact form ("12", "5L 2s") with the colour dot.
  8. **MOS wheel** movable: drag its title band; the next wheel opens where you left it (this session).
  9. **Keys**: Ctrl+Shift+T = new MIDI track, Ctrl+T = new audio track (M6) as in Live 12; arrow keys: arrangement Left / Right move the insert marker by a grid cell, Up / Down select the track above / below; piano roll Left / Right move the selected notes by a grid cell (Up / Down transpose, unchanged).
- To judge (QUESTIONS Q110): the CPU meter polls only while playing (it shows the last reading when stopped); the JI switch lives in the clip box (the corner above the keys has no room); the wheel moves but does not dock into the detail view; the roll's Left / Right move notes (Live), not an invisible insert marker; gutter 6 px vs Live's 7–9.
- Still different from Live (not this task): no menu bar and no browser (T3.19, M5); headers are two rows tall here (the tuning chip under the name); Live's info view shows a default hint; Ableton Sans + ClearType vs hinted Inter.

## T4.4 Circuit editing + text pane, two-way · 2026-10-25 (👁)
- What to look at:
  - New goldens: `tests/views/golden/circuit-editor.png` (the stock one-pole in the editor: canvas left with the first atom selected, the whole file right with syntax colours and line numbers) and `circuit-editor-error.png` (one typing slip: `g : tan(…)` — the parser's message inline after the line, a wavy underline and a gutter marker; the canvas veiled with "The text has errors: this is the last version that parsed"). Viewed by the worker: both, plus `basic_synth.pqp` in the editor.
  - Live: `build/release/src/app/pqdaw.exe`, View > Open Patch in Circuit View…, pick a file you can change (copy `stdlib/instruments/basic_synth.pqp` somewhere first: Save writes the file). Then: drag from an output pin to an input pin; drag a node; double-click empty space and type `tanh` (or `0.5`, `440Hz`, `*`, `param drive = 2`, `out y : audio`); double-click a node to rename it; select and press Delete; select a few nodes and Ctrl+G (make subcircuit; double-click the new block to open it, Backspace returns); select a constant and press P (param pin); type in the text pane on the right and watch the circuit follow; Ctrl+Z / Ctrl+Shift+Z in either pane walk one history; Ctrl+Enter (or Play) plays the patch — an instrument plays a C–E–G–C arpeggio — and every edit swaps in as you make it; break the text (delete a `)`) while it plays: the sound goes on, the error shows inline; Ctrl+S saves (the drawn layout goes into the file's `layout { }` block, your comments stay).
  - Screenshots of any file: `pqdaw --screenshot circuit-editor out.png --project path\to\file.pqp` (and `circuit-editor-error`).
- What was matched against: SPEC §7.3 (two equal, two-way-synced views; make subcircuit; param pins as panel controls), §7.5 (debounced compile, hot swap with crossfade), §15 2026-10-24 (a wire that closes a delay-free loop gets a z⁻¹, shown); code-editor conventions (VS Code / Live's text fields: Enter keeps the indent, Ctrl+Backspace by word, error-lens style inline messages).
- To judge (QUESTIONS Q124): a structural circuit edit reprints that patch's text (its comments go; undo restores them) while moves / tidy / save keep formatting; new nodes have no readable name until you rename them (an unwired one reads `_n7 = tanh()`); imported (stock) patches open read-only; the preview plays instruments with a fixed arpeggio and effects with silence in; Inter in the text pane (no monospace font yet); no caret blink; Esc in the text pane returns to the canvas, Esc on the canvas closes (twice with unsaved changes).
- Known gaps: rotate / flip are still not drawn or editable (Q119.5); net labels for wide patches (Q120) not done; no copy / paste of circuit parts; no wire re-routing by hand (moving a node re-routes its wires as a Z; Tidy re-routes everything); the preview does not follow a device rate change while playing (it stops and restarts at the next edit).

## T4.2 + T4.3 Circuit canvas, layout and auto-route · 2026-10-25 (👁)
- What to look at:
  - New goldens: `tests/views/golden/circuit-symbols.png` (the symbol sheet: gates, comparators and summing amps as op-amp triangles, multiplier / divider circles, a function box, z⁻¹ and a delay line labelled with its time, oscillators with their waveforms, select / mux trapezoids, IC blocks with labelled pins and the pin-1 notch, const / param / voice terminals, in / out / export flags, a subcircuit block, the stock filters with their response glyphs, and a row of wire styles: bool green, param grey, audio blue and thicker, poly doubled, modulation dashed into a filter's cutoff, a branch with junction dots, a crossing without one); `circuit-svf.png` (stdlib `svf` auto-laid out: its four `svf_core` cores as filter blocks, the coefficient math, nine outputs); `circuit-svf-core.png` and `circuit-svf-core-1.5x.png` (the SVF core opened to atoms: the two z⁻¹ integrators at the start of their loops, the feedback wires running back under the circuit). Viewed by the worker: all four.
  - Live: `build/release/src/app/pqdaw.exe`, View > Open Patch in Circuit View…, pick e.g. `stdlib/filters/svf.pqp`; Ctrl+wheel zooms at the pointer, the wheel scrolls (Shift: sideways), middle-drag pans, F fits; click / Shift / Ctrl select, drag on empty space for a rubber band; double-click an `svf_core` block to open it, Backspace or Back returns; Tidy re-lays it out; Esc closes. Screenshots of any file: `pqdaw --screenshot circuit out.png --project path\to\file.pqp`.
- What was matched against: SPEC §7.3 (schematic symbols, orthogonal wires, junction dots, colours / thickness by kind and rate), standard ANSI gate shapes and op-amp triangles; the colours are own values on the Live 12 surfaces (theme group `circuit.*`).
- To judge (QUESTIONS Q119, Q120): every literal is its own terminal (faithful to the graph, busy in the SVF); labels are hidden below zoom 0.75 and pin labels below 1.0 rather than shrunk; stored `rot` / `flip` are not drawn yet; the auto-layout puts delays at the start of their loops when they are read several times in the loop (the SVF integrators) and after their input otherwise; long feedback wires run as a bundle under the circuit.
- Known gaps: read-only (editing, the text pane and saving the layout are T4.4); patches whose params feed every part of a big patch lay out wide (one trunk per param net: QUESTIONS Q120 proposes net labels).

## T3.19 Tunings and identities UI (M3 review H7) · 2026-10-24 (👁)
- What to look at:
  - New goldens: `tests/views/golden/menu-bar.png` (Create menu open), `tunings-panel.png` (three main tunings: 12-EDO, "Tuning B: 22edo", "Tuning C: 5L 2s" with Lead's generator lane), `pianoroll-ratios.png` (ratio note labels "7/4 · 7", rows labelled with ratios, the info view reading the hovered 7/4), `pianoroll-note-menu.png` (the note identity menu). Regenerate: `build/release/src/app/pqdaw.exe --screenshot tunings-panel out.png --project tests/views/fixtures/empty` (same for the other three scenes).
  - Every other view golden changed only by the menu bar row (20 px; everything below moves down) and the clip box's new "Row Labels" chooser; `pianoroll-scala.png` now labels its rows 1/1 9/8 5/4 4/3 3/2 5/3 15/8 (Auto). Viewed by the worker: shell, pianoroll-12edo, pianoroll-31edo-1.5x, pianoroll-5L2s-prop, pianoroll-scala, tunings-panel, pianoroll-ratios, pianoroll-note-menu, menu-bar.
  - Live: `build/release/src/app/pqdaw.exe`, then View > Tunings (or Create > New Main Tuning): type a name, Steps 22, right-click a track's tuning chip to assign it, right-click Equave / Generator → Show Automation Lane, click the lane. In a clip: right-click a note → Ratio / Degree / Cents, Set Pitch… ("5/4"), then Up / Up (5/4 → 6/4 → 7/4); hold Shift while drawing (B) for ratio notes on the harmonics; right-click the keys → Row Labels; hover the rows and notes and read the info view (bottom-left).
- What was matched against: Live 12's menu bar (File / Edit / Create / View / Options / Help, from memory of the Windows build); SPEC §3.1 (explicit identity conversion), §3.2 (Tunings panel), §4.3 (ratio labels), §6.1 / §6.2 (Up on ratios, the fundamental lock); M3 review UI §1–§2.
- To judge (QUESTIONS Q115): the panel docked left of the arrangement and hidden by default (no hotkey); unbuilt menu items omitted; Convert to Ratio's rule (simplest ratio within ≤ 20 ¢; 12-EDO's semitone reads 15/14); "~" on approximate row ratios; the note label format "n/d · k"; an EDO's "generator" (we automate its equave).
- Known gaps: no keyboard access to the menu bar (Alt / F10); Harmonic notes still unplaceable (JI objects, M7); the MOS wheel still floats (not docked in the panel).

## T4.6 Device panels (+ the Utility / Saturator / EQ Eight panels of T4.9 / T4.10) · 2026-10-25 (👁)
- What to look at:
  - Goldens: `tests/views/golden/device-utility.png` (Bass Mono on, its Freq knob and Audition shown), `device-saturator.png` (Analog Clip at +9 dB drive: the transfer curve; Color on), `device-eq-eight.png` (bands 1–8 with a few gains, the response with the selected band's own curve filled, the output spectrum of a fixed test signal behind it in PQ Meter's look). Regenerate: `build/release/src/app/pqdaw.exe --screenshot device-eq-eight out.png --project stdlib/devices/eq_eight.pqp` (likewise `device-utility` / `device-saturator` with their .pqp). Viewed by the worker (all three).
  - Live: `pqdaw`, View > Open Device… > EQ Eight (or Utility / Saturator): the panel opens in the Device tab; ▶ on the left plays it with an arpeggio. Turn knobs (Shift: fine, Delete: default), drag EQ dots (Alt or the wheel: Q; double-click: band on/off), switch the Saturator's type or oversampling (a crossfaded recompile), fold with the triangle, switch the device off with the square.
- What was matched against: Live 12's device panels from memory (title bar, knobs with label / value, EQ Eight's display with numbered dots and the band row with filter glyphs, Saturator's curve display); PQ Meter's spectrum look (SPEC §11.1).
- To judge (QUESTIONS Q128): the layouts (px rects in `stdlib/devices/*.panel.json`, one edit away); knob arcs in amber; the spectrum's tilt (4.5 dB/oct) and its level under the EQ curve; folded look; Utility's balance reads "0.00" (Live: "C").
- Known gaps: devices live in tracks only with T4.1 (until then one stand-alone preview); cables / modulation rings arrive with T4.7 (hooks in place); no preset browser (M5); no rotated title when folded.

## T4.1 Device chains + the Device view · 2026-10-25 (👁)
- What to look at:
  - Golden: `tests/views/golden/device-chain.png` — a MIDI track's chain in the Device tab: Basic Synth (generated panel), Saturator (Digital Clip, +6 dB drive, selected: the focus-coloured outline), Utility (deactivated: T4.6's off look); the add slot after it (scroll right). Regenerate: `pqdaw --screenshot device-chain out.png`. Viewed by the worker.
  - Live: `pqdaw`, select a track (click its header), Shift+Tab to the Device tab: + (or right-click empty space) → the device menu; drag a title bar left / right to reorder (an orange marker shows where it lands); click a title then Delete / 0 / Ctrl+C / Ctrl+V / Ctrl+D; right-click a device for its menu. Turn a knob while a clip plays: no compile (param writes); change Saturator's Type: one recompile of that track (crossfade).
- To judge (QUESTIONS Q129): deactivation leaves the device out of the graph (zero CPU, state restarts) rather than bypassing it live; an instrument added to a MIDI track replaces its instrument; the add slot reads "Add Device" / "Add"; no drag of devices between tracks yet (MoveDevice supports it; the browser / arrangement drop targets come later).
- Known gaps: no per-device spectrum in the chain (the EQ Eight display shows its grid; the per-device analysis taps come with T4.5 / T4.7); device params are not automatable yet; no device presets; no rename.


## T4.12 Operator · 2026-10-26 (👁 + listening)
- What to look at:
  - Golden: `tests/views/golden/device-operator.png` (algorithm 3, all four operators on, A on the User waveform with its partial editor shown and its envelope looping; C at a just 3/2, D at 7.013 with feedback). Regenerate: `build/release/src/app/pqdaw.exe --screenshot device-operator out.png --project stdlib/devices/operator.pqp`. Viewed by the worker, and the LFO / Filter / Pitch / Global sections once each (not goldens).
  - Live: `pqdaw`, View > Open Device… > Operator: ▶ plays the arpeggio through the device itself (an instrument: no arpeggio tone underneath). Left: one row per operator (on/off, Coarse / Div / Fine or a fixed frequency, Level, Wave). Middle: tabs Osc / LFO / Filter / Pitch / Global and, for Osc, A–D; the envelope display — drag its four points: sideways = time, up / down = level (Shift: fine); the seven stage boxes under it. Right: the 11 algorithm diagrams (click one: a crossfaded recompile), then the section's own controls (envelope mode, Repeat, Vel, Key, pitch-envelope / LFO enables, Feedback on D, the partial editor while Wave = User).
- Listening (nothing here was compared with Live; SPEC §15): FM brightness per dB of modulator level (a 0 dB modulator swings the phase ±π: is Live's index similar?); Feedback on D up to 100 % (should go from bright to noisy without a pitched buzz); the band-limited Saw / Square N at high notes (no aliasing) vs Saw D / Square D (aliasing on purpose); the envelope loop modes (Loop at Repeat 0.2 s, Beat at ¼ beat, Sync); the 24 dB low-pass with Res near 100 % (self-oscillation is not modelled: Clean circuit only); Glide between notes in several voices; Spread at 50–100 % (±5–10 ¢ left/right); a 31edo / MOS track playing Operator (pitches follow the tuning node exactly; a generator automation sweeps Operator's pitch with every other instrument).
- What was matched against: SPEC §8 (Operator's parity targets), Live 12's Operator from memory (algorithm icons, oscillator rows, envelope display with loop modes, Global / LFO / Filter / Pitch sections); DX7-style feedback.
- To judge (QUESTIONS Q131): the 11 algorithms' set and order; the PM index scale; envelope loop semantics (Loop waits Repeat at Sustain, then re-attacks); the tab-based layout (Live shows the oscillator rows and one big display the same way, but its sections are clickable "shells"); the algorithm icons' size (tiny, like Live's); User partials (16, not 64); Spread's ±10 ¢ at 100 %.
- Known gaps: Live's filter circuit models (OSR, MS2, SMP, PRD) — they arrive with Auto Filter (T4.11) and can be called from `op_filter`; no envelope slopes, Time<Vel / Time<Key, LFO envelope, oscillator phase / repitch options; the `voices` setting is not read by anything until T4.1's device chains (the track's polyphony is the link's); Operator in a track needs T4.1 (until then the Device tab's preview).
## T4.11 Auto Filter (DSP + panel) · 2026-10-26 (👁 👂)
- What to look at:
  - Golden: `tests/views/golden/device-auto-filter.png` (MS2, 24 dB, 1.2 kHz, resonance 70 %, +6 dB drive; Envelope and LFO (triangle, 25 % stereo phase) on: the response display with its frequency / resonance dot, the LFO shape with the right channel dimmed). Regenerate: `build/release/src/app/pqdaw.exe --screenshot device-auto-filter out.png --project stdlib/devices/auto_filter.pqp`. Viewed by the worker.
  - Live: `pqdaw`, View > Open Device… > Auto Filter; ▶ plays the preview arpeggio through it. Drag the display's dot (left / right: frequency, or the DJ knob for DJ; up / down: resonance; Shift: fine).
- What to listen for (no Live renders were used, SPEC §15: these are judged by ear; every law is one edit away in `stdlib/devices/auto_filter.pqp`, choices in QUESTIONS Q133):
  - Circuit models on a bright source (a saw arpeggio or drums), Lowpass, resonance 60–100 %, then raise Drive: Clean stays clean and never self-oscillates; OSR should sound "tight" with a hard, buzzy edge when the resonance peak is pushed (the diode clips it); MS2 should get gritty and its resonance should duck and squeal rather than whistle; SMP is the warmest / most "tube-like" (even harmonics) and saturates even at 0 dB drive on loud input; PRD loses bass as the resonance rises (as a Moog-style ladder does) and self-oscillates above 100 %.
  - Self-oscillation (resonance 125 %, no input, 700 Hz): OSR, MS2, SMP and PRD whistle at the cutoff, peaks measured +2.5 / −1.2 / +0.8 / −7.5 dBFS at 12 dB and +1.5 / −4 / −2.4 / −13.6 dBFS at 24 dB: are these levels right next to Live's?
  - Modulation: LFO square / saw at fast rates should not click (the jumps are smoothed over 0.5 ms; Live may smooth more or less); Spin and Phase should move the filter across the stereo field; Sync locks to the song.
  - Envelope: amount ±100 % = ±8 octaves per unit level (a 0 dBFS peak swings the cutoff 8 octaves): is that range Live-like? Attack / release feel; the sidechain (once T4.7 routes a track to it) with Gain / Mix.
  - Types: DJ (one knob, centre = bypass: listen for a jump when leaving the centre: the filter fades in over the first 5 %), Comb (resonance = feedback, pitched ringing at the frequency), Resampling (sample-rate reduction: should alias), Notch + Lowpass, Vowel (Morph = A E I O U; the formants are Peterson–Barney male averages).
- What was matched against: Live 12's Auto Filter manual text from memory (filter types, circuit descriptions: "OSR — state-variable, resonance limited by a hard-clipping diode", "MS2 — Sallen-Key, soft clipping limits the resonance", "SMP — a custom design sharing characteristics of MS2 and PRD", "PRD — ladder with no explicit resonance limiting"); the panel layout from memory of Live 12 (display left, frequency / resonance, envelope, sidechain, LFO, output).
- Known differences / gaps: Live's exact type list, slope options (Live 12 may offer more than 12 / 24 dB), ranges and the envelope / LFO amount scales are not verified; no "Quantize" for the random LFO; the sidechain input has no routing until T4.7 (and no sidechain EQ / listen); Resampling and Comb ignore the circuit and slope; the display shows the unmodulated small-signal response (not the live, modulated cutoff).

## T4.5 Live probing + cost meters · 2026-10-26 (👁)
- What to look at:
  - New goldens: `tests/views/golden/circuit-editor-probe.png` (the stock ADSR playing: the bool nets' LED trace — wires lit where the value was high in the last block — and the readout of the probed `out` wire at the pointer: the source's name `next`, its value, a mini-scope of the last 1024 frames, in PQ Meter's signal look) and `circuit-editor-cost.png` (the stock SVF with Cost on: every node labelled with its ns per sample, the four `svf_core` blocks hottest in the cost colour, the total and its share of a core in the status line). Both scenes run on a stand-in player with deterministic data (views have no engine). `circuit-editor.png` / `circuit-editor-error.png` changed only by the new Cost button in the title bar. Regenerate: `build/release/src/app/pqdaw.exe --screenshot circuit-editor-probe out.png --project stdlib/envelopes/adsr.pqp` (`circuit-editor-cost` with `stdlib/filters/svf.pqp`). Viewed by the worker: all four.
  - Live: `pqdaw`, View > Open Patch in Circuit View…, e.g. `stdlib/envelopes/adsr.pqp`; Play (the arpeggio); rest the pointer on a wire for ~0.15 s: the readout appears (the program is recompiled with a probe on that wire's source — inaudible, bit-identical — and the JIT image follows in the background); bool wires flicker with the gate. Toggle Cost in the title bar: labels per node (a subcircuit with its whole instance) refresh four times a second. Open a subcircuit (double-click) while playing: its wires probe inside the playing instance.
- What was matched against: SPEC §7.3 (hover a wire for a value, logic level or mini-scope; bool wires light up like an LED logic trace; ns/sample per subcircuit), §7.6 (cost per patch and wire), §11.1 (a scope on any wire from per-tap lock-free rings; PQ Meter's look on signal displays).
- To judge (QUESTIONS Q134): the 150 ms dwell before a probe compiles and the 1.5 s it stays; the readout's size and placement (below right of the pointer); the scope's auto range (symmetric around 0); per-voice wires show the newest voice; label density at the Mid zoom (overlapping labels are dropped, costliest kept); the cost colour.
- Known gaps: one hovered probe at a time (no pinned probes; the mini-scope is not synced to pitch); per-device cost readouts on the device panels' title bars are not done (they need per-unit meters in the project link: with T4.7 / T4.13); cost is timed per region and split among a region's ops by a static estimate where a region mixes subcircuits; a value the optimiser removed (a mul fused into a muladd) has no probe (the readout stays at "…").
## T4.7 Cross-device wiring · 2026-10-26 (👁)
- What to look at:
  - Golden: `tests/views/golden/device-wiring.png` — track Keys (Basic Synth → LFO → Utility) in the Device tab: two cables from the LFO's jack into Utility's Width and Balance, one into the LFO's own Rate (a delay-free loop: its badge carries the `z-1` tag), and one from track Mod's LFO into Basic Synth's Bright, rising out of the Device view to Mod's row in the arrangement (an open ring: that end is a track, not a jack). The modulated knobs show their rings: the range the wires can sweep (faint blue) and the part swept since the last poll (bright). Regenerate: `pqdaw --screenshot device-wiring out.png`. Viewed by the worker.
  - Live: `pqdaw`, add LFO (device menu) to a track and a filter-like device (EQ Eight, Utility) to the same or another track. Drag the LFO's jack (the dot strip above the title) onto a knob: a cable and a ring appear, the knob moves audibly after the compile (one undo step). For another track: while dragging, hover its row in the arrangement until the Device view shows it (the list scrolls when you hold the pointer near its top / bottom edge), then drop on its knob. Drag a cable's badge up / down for the amount; click it and Delete to remove it; right-click it for Invert / Reset / (voice sources) the reducer. View > Cables cycles Show / Fade / Hide.
- What was matched against: Bitwig's modulator cables and rings, Live's Max for Live LFO "Map" from memory; SPEC §9 / §11 (jacks on top, bezier cables over the UI coloured by rate, show / hide / fade, live range ring).
- To judge (QUESTIONS Q135): the modulation law (additive in knob travel, knob = centre, ±amount per unit of source); default amount 50 %; cable colours (PQ Meter's signal palette: audio green, voice amber, param blue); the cable's sag and the badge look; the 0.35 s hover before the Device view switches tracks; cross-track cables ending at the track header.
- Known gaps: only device params are targets (not the mixer or tunings, Q entry); a cable is drawn only when one of its ends is in the shown chain (the project patch view, T4.13, shows all of them); a wire into another instrument track's unit merges the two units, which restarts held notes at that edit (engine rule); a wired target's unit does not sleep while silent (T1.x-silence has no rate demotion yet, Q130.3); the reducer applies when a voice source leaves its voices (no stock device exports a per-voice signal until Operator, T4.12).

## T4.4-fix1 Circuit editor on the project's devices · 2026-10-26 (👁)
- What to look at:
  - Golden: `tests/views/golden/circuit-editor-device.png` — track Keys (Basic Synth → Saturator); the Basic Synth opened in the circuit view from its device and edited once in the text pane (`level` 0.2 → 0.3): the title bar reads "Basic Synth (edited) · Keys › BasicSynth", there is no Save and no Play (the project holds and plays the device), the status line says the device is now the track's own copy. Regenerate: `build/release/src/app/pqdaw.exe --screenshot circuit-editor-device out.png`. Viewed by the worker.
  - Live: `pqdaw`, select a MIDI track, Shift+Tab to the Device tab. Right-click a device: Open in Circuit View (or double-click its title; the triangle folds now). Play a clip and edit — a constant in the text pane, a wire on the canvas: the edit is heard after the track's unit recompiles (≈ the 50 ms debounce), notes and envelopes go on. The first edit forks the device: its title gets "● edited" (orange) in the Device view; other instances of the same device and the stock file are unchanged. Ctrl+Z in the editor (or the arrangement) undoes edits one by one, the first undo of the fork brings the stock device back; a typing run is one undo step. Right-click > Revert to Stock does the same in one step. Rest the pointer on a wire: the probe readout reads the device inside the playing project (bool wires light while the project plays); Cost shows ns per sample of the device's parts in its track's unit. Save and reopen the set: the edited device is kept (its text is in project.pqd, one JSON string per line). Loose `.pqp` files: Options > Developer > Open Patch File in Circuit View… (and Preview Device File…).
- What was matched against: SPEC §15 2026-10-26 (the circuit editor works on the active project; "Open in Circuit View" on a device; one undo history; editing a stock device forks it into a user device, stock and other instances unchanged; loose files a developer option), §7.3, §7.5 (hot swap with state kept).
- To judge (QUESTIONS Q138): "● edited" after the title (accent colour) as the marker; the fork note in the status line; Ctrl+Z inside the editor being the project's undo (it can undo an arrangement edit made while the editor was open); a text that does not parse staying in the editor only (the project keeps playing the last text that parsed); a wire whose param an edit removed stays in the project (drawn off, status line) and plays again when the param comes back; the double-click on a title opening the editor instead of folding.
- Known gaps: saving an edited device to a user library comes with M5 (the browser); one device at a time is probed (one editor); the project patch view (T4.13) does not exist yet, so the circuit view shows one device; an edited device's panel falls back to the generic panel when its stock panel's bindings no longer hold (a renamed param); per-device cost on the panels' title bars is still not shown (the inspector measures only the device the editor shows).

## T4.13 Project patch view · 2026-10-26 (👁)
- What to look at:
  - Goldens: `tests/views/golden/project-patch-overview.png` — the user's sketch as a project (a group of "Keys" (Operator → Saturator) and "Pad" (Basic Synth → EQ Eight) with the group's own EQ Eight → Utility; a "Mod" track whose LFO modulates the group's Utility width and the keys' Saturator drive (dashed); a return "Space" fed by both tracks' sends; a Saturator on the master → Out), the whole project at once; `project-patch-band.png` — zoomed onto the Keys band (Near level: titles, pin labels, the expanded mixer strip with M / S, pan, volume, value line and the send A bar). Regenerate: `build/release/src/app/pqdaw.exe --screenshot project-patch-overview out.png` (and `project-patch-band`). Compare with the sketch: bands in lane order, MIDI source → chain → mixer strip, members summed into the group (Σ with a bus), the group's processing right of its members, sends as wires into the return's Σ, the master box on the right → MASTER OUT.
  - Live: `pqdaw`, any project, Ctrl+Alt+P (View > Arrangement / Project Patch): the lanes unfold into bands (0.36 s), the clips collapse into each MIDI source's strip; Ctrl+Alt+P again morphs back. In the view: wheel / Ctrl+wheel / middle-drag navigate, F or Esc = the whole project, double-click a band = zoom onto it, double-click a device = open it to its atoms in place (read-only), double-click a mixer strip = expand it; a device's menu > Open in Circuit View = the project-device circuit editor (T4.4-fix1: edits fork it; the block then reads "(edited)" and its menu has Revert to Stock). Edit: drag a device's export pin (right side, under its output) onto another device → a menu of its params (a modulation wire); drag a mixer's `out` pin onto a group's / the master's Σ (re-route) or onto a return (its send to 0 dB); right-click a band → Add Device ▸; select blocks or wires and press Delete; drag a block along its band or onto another band; `0` toggles a block; click M / S; drag the volume / pan / send bars sideways. Each is one undo step and shows at once in the arrangement, the mixer and the Device view. Drag a band's name strip or Ctrl+drag a block to nudge the layout (saved with the project, not undoable; band menu Reset Layout). Rest the pointer on a wire for its readout (a route / send: the source's level while playing; a modulation wire: its amount and live sweep). Band menu > Show CPU Cost: ns per sample above each device while playing (metered only while shown).
- What was matched against: the user's sketch "VISUAL PROGRAMMING VIEW / INTERPRETATION OF PROJECT FILE" and the answers recorded in SPEC §15 2026-10-24 (fully editable, layout mirrors the arrangement, animated morph, compact expandable mixer-strip node, sends as wires) and 2026-10-26 (one model, the project is the source).
- To judge (QUESTIONS Q139): the layout rules (returns start right of every main track and the master right of everything, so sends and routes run right and down on buses; a group's own chain starts right of its members); sends at −∞ drawn dim (they are in the graph: Live's implicit sends); device blocks list every export as a pin (Operator's opA–opD, EQ Eight's band outputs make tall blocks); the mixer strip node's contents and size; band tint strength; the morph's length (0.36 s) and easing; the start zoom (bands about the lanes' height); Ctrl+drag / title-strip drag for nudges; "re-route to a return" = its send to 0 dB (the document has no output routing into returns).
- Known gaps: opening a device to its atoms is read-only here (editing a device's patch is the circuit editor's, "Open in Circuit View" in a block's menu; a double-click opens the atoms in place, not the editor as on the Device view's title bar); the CPU label is missing on the devices of the track the circuit editor is inspecting (one cost meter per image: the editor's wins); wire readouts use the meters and modulation taps that exist (no compiled probes / mini-scope on project wires yet); the tuning nodes inside a MIDI track's voice path are not drawn (they belong to its source → instrument path); racks (T4.8) are plain device blocks until they open to their chains; audio tracks / audio clips (M6) have no audio source node yet; the expanded mixer has no sends for the master (it has none) and no output chooser (its block menu has Output ▸).

## T4.8 Racks + macros · 2026-10-26 (👁)
- What to look at:
  - Goldens: `tests/views/golden/audio-rack.png` — track Keys: Basic Synth → an Audio Effect Rack with three chains (Dry: Utility | Crunch: Saturator, shown | Wide: Utility), the zone editor on its Chain tab (the three Chain zones crossfading over the selector; the selector's marker at 52, where macro 3 "Blend" puts it), macros named and mapped (Drive → Crunch's drive: its knob shows −13.3 dB and the mapping's ring; Width → Wide's width), the chain mixer (Crunch −3 dB, Wide −6 dB 15R). `tests/views/golden/instrument-rack.png` — an Instrument Rack (Low: Basic Synth ≤ 300 Hz fading out to 400 Hz | High: Operator from 300 Hz | Soft: Basic Synth, velocity ≤ 64) → Saturator, the Key tab of the zone editor (log axis 20 Hz … 20 kHz), per-voice chains on, two variations stored (Var lit), macro 1 "Bright" driving Basic Synth's bright (0.16, ring). Regenerate: `pqdaw --screenshot audio-rack out.png` (and `instrument-rack`). Viewed by the worker.
  - Live: `pqdaw`; on a MIDI track select devices and press Ctrl+G (or the device menu's Audio Effect Rack / Instrument Rack). The strip on the rack's left: M / C / Z show the macros, the chain list, the zone editor; Map: click a macro (it gets the focus outline), then knobs inside the rack (a second click unmaps; Esc or Map ends); Rnd randomizes the visible macros not excluded; Var: store / recall / overwrite / delete variations, exclude macros from Rand, macros shown (1 … 16), per-voice chains (Instrument Rack). Drag a device's title bar onto a chain row (into that chain), onto the empty list below the rows (a new chain), between the shown chain's devices, or out to the track. Chain rows: activator, S (solo, exclusive), volume and pan boxes; right-click for duplicate / delete / move. Zone editor: drag a bar's ends (the fade moves with them), its body, or in its upper part the fade edges; Key tab: click "Hz" to switch to degrees of the track's tuning. Right-click a rack > Open in Circuit View: its lowered subcircuit (read-only).
- What was matched against: SPEC §8.2; Live 12's racks from memory (rack strip, macro knobs, chain list with chain mixer, zone editor with Key / Vel / Chain tabs and fades, Map mode, macro variations with Rand and exclusions, Ctrl+G).
- To judge (QUESTIONS Q140): the zone fade law (linear amplitude ramps; key fades linear in log frequency) — equal-power might suit crossfading unrelated chains better; Chain zones gate the chain's input (its tail rings out after the selector leaves) where Live may cut the output; macros 0 … 127 shown in whole steps; the chain selector as a knob in the macro panel (Live shows it only in the zone editor); a mapped knob shows the macro-driven value and turning it turns its macro (Live greys mapped controls out); the strip's look (text buttons, not Live's icons); chain mute / solo recompile (click-free crossfade) rather than being params.
- Known gaps: Drum Rack (M5); rack presets (M5 browser); chain and macro names can't be typed yet (the device view has no text-entry popup: renameChain / renameMacro exist in the document; T4.16c: now they can — double-click a chain's name, right-click a macro > Rename Macro); mapping ranges (min / max / curve) are edited through the document only (no mapping browser yet); Instrument Rack zones are per-voice gains, so an out-of-zone voice still runs its chain's instrument (the engine has no per-chain note routing), and a key zone dragged while notes sound may click (it follows the voice's pitch per sample; velocity and chain zones are smoothed); the circuit view of a rack is read-only (its devices open in the circuit editor from their own frames and fork in place; the rack's structure is edited in the Device view); it follows edits of the rack while open.

## T4.15 Circuit-view legibility · 2026-10-26 (👁)
- What to look at:
  - Goldens (`--project stdlib/devices/saturator.pqp`; regenerate: `pqdaw --screenshot <scene> out.png --project stdlib/devices/saturator.pqp`; viewed by the worker):
    - `tests/views/golden/circuit-inactive-hidden.png` — Saturator's curve (`sat_shape`, opened from the 1× path) at the defaults (Medium Curve): 13 of its 84 nodes — the inputs, Medium Curve's `fast_tanh`, the curve mux (its eight dead inputs as bare pins), the output gain and the soft-clip select. The other eight curves are hidden.
    - `tests/views/golden/circuit-inactive-shown.png` — the same with the title bar's Inactive on: all nine curves, the switched-off ones dimmed.
    - `tests/views/golden/circuit-tooltip.png` — zoomed in on Analog Clip with Inactive on, the pointer resting on its constant: "0.14814814814814814 · constant / = 4/27 / real · const · global / Inactive: …".
  - The five existing circuit-editor goldens changed only in the title bar (the new Inactive toggle; greyed when nothing is switched off).
  - Live: `pqdaw`, add Saturator (or Operator) to a track, right-click > Open in Circuit View. Only the active path shows (Saturator at HQ off: no 2× / 4× / 8× chains, no colour EQ; Operator at its defaults: one bank, operator A, Sine). Change Type / HQ / the algorithm on the device panel: the editor re-hides at once. Open a subcircuit (double-click `y1`, `bankL`, `wA`): the device's settings carry down. Rest the pointer on any node for its tooltip; Inactive (title bar) shows the switched-off branches dimmed and is remembered for the next editor.
- What was matched against: SPEC §15 2026-10-26 (tooltip on any node: what it is, a description, rate / poly, a constant's recognised form; branches a structural constant switches off hidden, shown again with a toggle; stock devices unchanged).
- To judge (QUESTIONS Q141): the dim level (alpha 0.3); the tooltip lines and wording; params and literals that only feed a dead arm hiding with it; the compact layout of the visible part vs the stored full layout (and that the first edit while hidden stores the compact one); one app-wide toggle state; the recognised-form table (which forms; nothing for values with ≤ 6 digits).
- Known gaps: at the Far zoom level (< 0.3) inactive parts are drawn undimmed; rate / poly in a tooltip is the canvas's local inference, not the compiled call site's; nothing is evaluated through a subcircuit's outputs (a constant computed inside a callee does not hide anything in the caller).

## T4.16c Interaction affordances: devices, racks, circuit editor, project patch · 2026-10-28 (👁)
- What to look at (live: `pqdaw`, a MIDI track with a few devices, Ctrl+G one into a rack; right-click a device > Open in Circuit View; Ctrl+Alt+P):
  - Cursors (each is what a press there does; tests hover every part with TestDriver and press it):

    | Part | Cursor | Hover feedback |
    |---|---|---|
    | Device / rack title bar (outside its buttons) | Move (drag to reorder); while dragging Move, NotAllowed where the drop would be refused (a rack into a rack inside it, an instrument into an Audio Effect Rack: no marker, nothing happens, the status line says why) | drop marker (existing) |
    | Activator, fold triangle | Pointer | fold triangle lit (existing) |
    | Export jacks | Crosshair (drag a cable) | jack ring lit (existing) |
    | Device knobs (panel knobs, macros) | ResizeNS | track lit (existing) |
    | EQ Eight / Auto Filter dots, Operator envelope points | Move | dot lit (existing) |
    | Operator algorithm cells | Pointer | cell outlined (existing) |
    | Operator partials display | Crosshair (click / drag draws) | bar lit (existing) |
    | Add slot, a rack's chain slot | Pointer (menu) | raised (existing) |
    | Rack strip buttons (M C Z Map Rnd Var) | Pointer; the strip's empty part Arrow | — |
    | Chain list + | Pointer | — |
    | Chain row (its name) | Pointer (shows the chain; double-click renames) | — |
    | Zone editor: bar ends, fade edges | ResizeEW | — |
    | Zone editor: bar body | Move | — |
    | Zone editor: tabs, Hz / Degrees | Pointer | — |
    | Zone editor: Chain tab header (selector marker) | ResizeEW | — |
    | Map mode: macros, knobs inside the rack, Map button | Pointer; the rest of the chain Arrow | the target under the pointer outlined in the focus colour (only the two outlines repaint) |
    | Cable badge | ResizeNS (drag the amount) | badge ring lit and its cable lit and thicker (only that cable repaints) |
    | Dragged cable | Crosshair over a knob it can wire, Arrow over the arrangement's rows (hover switches the track), NotAllowed elsewhere | target knob outlined (existing) |
    | Circuit editor: node | Move | node in the hover colour (existing) |
    | Circuit editor: pin | Crosshair (drag a wire; Crosshair all through the drag) | the hovered pin ringed in the hover colour (new, Mid / Near levels) |
    | Circuit editor: wire, empty canvas | Arrow | wire in the hover colour (existing) |
    | Any circuit canvas: middle / Alt drag | Move while panning | — |
    | Circuit viewer (read-only) | Arrow; Move while panning | as above |
    | Text pane | the code editor's own (T4.16a) | — |
    | Project patch: device block, band title strip | Move | — |
    | Project patch: device export pin, mixer out / send pin | Crosshair; dragging: Crosshair, NotAllowed over a refused drop (out onto a MIDI track, a send not onto its return, a device's main out) | pin ringed (canvas) |
    | Project patch: mixer M / S | Pointer | — |
    | Project patch: volume / pan / send bars | ResizeEW (also while dragging) | — |
    | Project patch: block being dragged | Move; NotAllowed off the bands | ghost (existing) |
    | Project patch: Σ, source node, wires | Arrow | hover colour (canvas) |
  - Keys (Device view focused; docs/HOTKEYS.md): Left / Right select the neighbouring device in display order — a rack, the devices of the chain it shows, then what follows the rack (so the arrows walk into and out of rack chains; a folded rack is stepped over); Shift+Left / Right extend the selection along the lead device's own list (then Ctrl+G); Home / End the first / last of that list; Ctrl+Left / Right move the one selected device a step (one undo step; the instrument stays first); Up / Down step the selected rack (or the rack around the selected device) through its chains. The selection scrolls into view. After Delete the next device (else the previous) is selected.
  - Discoverability: two or more devices of one list selected (Ctrl+click or Shift+arrows) → the status line says "N devices selected: Ctrl+G (or right-click > Group) groups them into a rack"; the device menu shows Group with Ctrl+G (already did); every add menu now lists both racks (the empty-rack slot's menu lacked them); the device's info text names the arrow keys and Ctrl+G.
  - Renaming: double-click a chain's name (or its menu's Rename) edits it in place; right-click a macro knob > Rename Macro. Enter commits (one undo step), Esc cancels.
- What was matched against: Live 12 from memory (arrow keys select devices left / right in the Device view, into a rack's shown chain and out; Shift extends; chain list Up / Down; double-click renames chains; system cursors: move over device title bars, resize over zone edges). Not checked against a running Live 12.
- To judge (QUESTIONS Q142): Ctrl+Left / Right to move a device (Live has no key for it; drag only); Shift-extend staying inside one list (Live's selection range is per chain as well, from memory); Home / End scoped to the selected device's list; Up / Down for chains even when the chain list is hidden (C off); NotAllowed rather than Arrow for a cable dragged over empty space; Move for the whole title bar (Live shows the arrow there and moves on drag).
- Known gaps: Ungroup (Ctrl+Shift+G) needs a document op (QUESTIONS); device renaming (devices have no name of their own yet); Alt held over a canvas does not switch the cursor to Move before the press (cursors are resolved without modifier state); the cable itself is not hoverable (its badge is: the cable layer is not hit-tested, by design).

## T4.16a Controls + shell affordances · 2026-10-28 (👁)
- What to look at (live: `pqdaw`, move the pointer over each part; no goldens changed — the cursor is not drawn):

  | Part | Cursor |
  |---|---|
  | Button, toggle (incl. track activator / solo / arm / Pre-Post, status-line Clip / Device, transport play / stop / loop), dropdown, output chooser, tuning chip, tunings swatch, palette colour | Pointer |
  | Knob, vertical fader, number box (tempo, signature, loop start / length, volume / pan / send boxes, tuning params, prefs test-tone boxes) | ResizeNS (horizontal fader: ResizeEW) |
  | Text field, a number box being typed into, code editor text | Text (code editor gutter: Arrow) |
  | Menu-bar title | Pointer (hover highlight already there) |
  | Splitters (detail view top edge, info / detail split) | ResizeNS / ResizeEW |
  | Track header bottom edge (height drag), during the drag anywhere | ResizeNS |
  | Track header fold triangle, automation-mode parameter chooser, lanes toggle | Pointer |
  | Track title, position display, CPU meter, labels, disabled controls (Record) | Arrow |
  | Scrollbar thumb / track | ResizeNS or EW / Arrow |
  | Meter clip lamps | Pointer only when a reset is wired (none is yet, Q143) |
  | MOS wheel popover title band | Move (and while moving) |
  | MOS chart: selected generator's axis / marker; a band; scrollbar thumb | ResizeEW; Pointer; ResizeNS |
  | MOS circle: mode / step buttons, parent / child arrows, All Intervals / Reset, tonic; hardness slider; other degree dots | Pointer; ResizeEW; Move |

- QoL added: the mouse wheel steps knobs, faders and number boxes (Shift fine; one undo step per run; Esc cancels; the arrangement headers' boxes leave the wheel to the track scroll); double-click returns a knob / fader to its default; typing a digit / '.' / '-' into a focused number box starts its type-in (click the tempo, type 128, Enter); the tunings swatch gets a hover ring.
- To judge (Q143): ResizeNS over knobs (Live keeps the arrow); the wheel adjusting controls in the mixer and device views (and not in the arrangement headers); double-click = default on knobs / faders; digits typing into a focused header box instead of reaching `0` / `-`.
- Known gaps: the deferred list in Q143 (knob type-in, drag across toggles, editable position, Alt+menus, panel fold buttons, width drags, multi-track height); device-panel knobs (T4.16c's area) show ResizeNS but get the wheel / double-click only once their own pointer code calls the base.

## T4.16b Interaction affordances: arrangement, piano roll, automation · 2026-10-28 (👁)
- What to look at:
  - Goldens: `tests/views/golden/arrangement-hover.png` — the pointer resting on Bass B's end: a 3 px light bar marks the edge a drag would trim (the cursor, ↔, is not in the image). `tests/views/golden/pianoroll-hover.png` — the pointer on the end of the C3 note: the note brightened, its end marked by a 2 px bar. `pianoroll-ratios.png` changed only in the hovered 7/4 note (its fill brightened). Regenerate: `pqdaw --screenshot arrangement-hover out.png --project tests/views/fixtures/arrangement` (and `pianoroll-hover` with `--project tests/views/fixtures/pianoroll-12edo`). Viewed by the worker.
  - Live: `pqdaw`; move the pointer over a note (body: four-way move cursor and the note brightened; within 4 px of either end: ↔ and that end marked), over velocity stems (↕), the keys (hand), the clip ruler (flags and loop-brace ends ↔, the brace Move, the lower strip ↕ for the zoom drag); press B: a crosshair over the whole note area. In the arrangement: a clip's title strip (Move, strip brightened), its ends (↔, edge marked), its body and empty lanes (arrow: a drag selects time, as in Live); the beat ruler's loop brace (drag its ends or the whole brace: one undo step; Esc while dragging cancels) and locator flags (drag moves, click jumps); track and lane header bottom edges (↕). Automation (A, or a track's lanes): a breakpoint (Move, handle enlarged), the line (hand: a click adds a point), hold Alt with the pointer still over a segment (↕: a drag bends it).
  - Keys: piano roll Shift+Left / Right (shorter / longer by a grid cell), Alt+Left / Right (a 1/128 note off the grid), Esc (deselect); arrangement Left / Right with clips selected (move them by a grid cell), Alt+Left / Right (fine), Shift+Left / Right (extend the time selection), Esc (deselect). Each edit one undo step. Full list: docs/HOTKEYS.md "Pointer affordances" and the keymap table.
- What was matched against: Live 12 from memory (the user's request 2026-10-28: "hovering … should change the mouse icon … clicking on notes doesn't show you can drag or at what points/corners/edges").
- To judge (QUESTIONS Q144): the highlight strength (note fill +16 % white inside its border, edge bars in the theme's primary text colour; a selected note's change is subtle); a clip body showing the arrow (it selects time) rather than a move cursor; ↕ for the rulers' zoom drag (no magnifier shape in the cursor set); the Alt-drag copy showing Move (no copy cursor shape); Left / Right moving selected clips instead of the marker; Esc deselecting (Live has no binding); 1/128 note for the fine nudges.
- Known gaps: no fade / clip-gain / clip-loop handles in the arrangement (MIDI clips have none; audio clips are M6); the velocity stem a press would grab is not highlighted (cursor only); the minutes ruler under the tracks has no interaction (arrow); Ctrl+arrows, Home / End, Up / Down moving clips between tracks and arrow-key nudges of breakpoints are not built (QUESTIONS Q144).

## T5.4 Clip player: the disk indicator · 2026-10-31
- What to look at: the control bar's CPU meter reads **DISK** (in the arm/red colour) for 2 s after the disk could not deliver a streamed sample in time (those frames played silence); the status line also names the burst ("Disk too slow: N streamed read(s) came late …", at most every 5 s). To provoke it: a project with a long (> 32 MiB decoded) sample on a slow or busy drive, play from a locate far into the file without stopping first.
- To judge: whether a separate small DISK lamp next to the CPU meter would read better than replacing the meter's text for 2 s; the colour.
- Known gaps: no overall disk-load percentage (only late reads are shown).

## T5.5 + T5.6 Waveform overviews; audio clips in the arrangement + the audio Clip View · 2026-10-31 (👁)
- What to look at:
  - Goldens: `tests/ui/golden/waveform-lod.png` (one stereo signal at 5000 / 1500 / 400 / 60 / 4 / 0.3 frames per px: the mip levels, the samples' min / max, the line between samples; row 4 with +4 dB of gain, row 5 reversed). `tests/views/golden/arrangement-audio.png` (fixture `tests/views/fixtures/audio`: Drums = three clips of a beat — fade-in and a curved fade-out, a crossfade X at the bar-2 boundary, the second clip at −6 dB, a reversed +7 st clip with its badges; Vox = a Re-Pitch clip at 100 BPM looping 2 beats, +6 dB; Keys = a MIDI clip between; Lost = a missing sample, red; the first clip selected: its fade and gain handles). `tests/views/golden/clip-view-audio.png` (the Vox clip in the audio Clip View: box with Gain / Transpose (greyed in Re-Pitch) / Detune / Reverse / Warp / BPM / Loop / fades, the whole sample with the clip's region lit, the start marker, the loop brace). Regenerate: `pqdaw --screenshot arrangement-audio out.png --project tests/views/fixtures/audio` (and `clip-view-audio`; `waveform-lod` needs no project). Viewed by the worker.
  - Live: `pqdaw --project tests/views/fixtures/audio`; hover an audio clip: the handles appear at the top of its body (fade-in at the fade's end, gain at the centre, fade-out); drag them (Alt for the curve), drag clip 1's fade-out past its end onto clip 2 (a crossfade), double-click the gain handle; trim the first clip's right edge outward (it stops at the file's end); select the Vox clip and edit it in the Clip View (type 7, 700c, +7st or 3/2 into Transpose after switching Warp to Off; Warp → Re-Pitch seeds the BPM from the file's length or tempo tag); zoom far in (Ctrl+wheel) until single samples show.
- What was matched against: Live 12 from memory (audio clips: dark waveform on the clip colour, fade handles at the top corners, crossfades as an X); the user said exact Live parity is not required.
- To judge (QUESTIONS Q155): handle sizes and where they sit (top of the body; shown on hover / selection only); the gain handle having no visible level (the value shows as a badge in the title strip: "−6.0 dB"); badges' text ("+7 st", "RP 100", "Rev", gain); the fade shading (a dark wash above the curve) and the white curve / X lines; the missing overlay (red wash + "Missing" badge); the clip view's layout (no zoom on the sample display; fades in ms).
- Known gaps: no warp markers (M6); the waveform of a warp-Off clip under a tempo ramp is drawn in 32-px linear pieces (exact at their ends); no loop-seam marks in Re-Pitch clips (the waveform restarts visibly); the sample display in the Clip View cannot zoom (it always shows the whole file); T4.17's clip keys (Up / Down to the next track, Home / End) were not done (T4.17 paused).

## T5.7 Drag in: files from Explorer and the browser · 2026-10-31 (👁)
- What to look at (live; a hand check of a real Explorer drop is part of this task):
  - `pqdaw`, then drag one WAV from Explorer over the arrangement: a ghost clip at its real length follows the pointer on the track under it (snapped to the grid); release on an audio track: the clip lands there (Ctrl+Z takes it back in one step). Over a MIDI track or a group: an orange insertion line under it and the ghost on a new track below; release: a new audio track named after the file.
  - Drag several files (stems): the first lands on the audio track you aim at, each other one on a new track below it; hold Ctrl while dragging: they line up one after another on one track.
  - Over the returns / master at the bottom, or with a .mid file: Explorer's "no" cursor; the status line says why. A folder: released anywhere on the arrangement or the browser it becomes a Place in the browser (which opens).
  - Press Play right after a drop: the sample sounds at once (it was loaded while you hovered).
  - Near the lanes' edges the view scrolls while you hold the drag there (left/right: time; top/bottom: tracks).
- What was matched against: Live 12 from memory; the user said exact parity is not required.
- To judge (Q157): the first file on the aimed-at track vs every file on a new track; folders added at once vs a confirmation; the ghost look (accent-coloured clip with its name, the insertion line).
- Known gaps: clip and device drags (T5.11 / T5.12); presets on a device chain (T5.11); MIDI import (M11).

## T5.10 Browser panel + preview · 2026-10-31 (👁)
- What to look at:
  - Goldens: `tests/views/golden/browser-panel.png` (the audio fixture's samples as the User Library: the Drums folder open, vox.wav selected with its waveform in the preview strip, the sidebar's Collections / Categories / Places) and `tests/views/golden/browser-search.png` ("vo" typed: vox.wav and Vocal Chop.wav, best first). `audio-prefs.png` / `audio-prefs-wasapi.png` were re-recorded: the new "Cue Out" row.
  - Live: `pqdaw`, Ctrl+Alt+B (or View > Browser). Add a folder of samples (drop it on the browser). Click a sample: it plays (Prev on); Up / Down walk and preview; Left / Right fold folders; Enter puts the sample on the selected audio track at the start marker; drag one onto the arrangement. Type to search (Ctrl+F jumps to the field). Click in the waveform: the preview jumps there. Sync: a file with a BPM (acid chunk or "120bpm" in its name) follows the project tempo (re-pitched). Right-click: Collections, Show in Explorer, Rename / Delete (User Library only). Preferences > Cue Out: put the preview on outputs 3/4 (open 4 Output Channels first).
- What was matched against: Live 12's browser from memory (sidebar sections, preview strip with Raw / Sync, colour collections); the user said exact parity is not required.
- To judge (Q158): the panel width (440 px, fixed) and its density; the list columns; the chips (collections only); auto-preview on by default at −6 dB; Delete without a confirmation (Recycle Bin).
- Known gaps: free-tag and filter chips (duration, BPM, rate) are not on the panel; no tag editing; no hot-swap mode (T5.11); the browser width cannot be dragged.

## T5.11 User library + hot-swap · 2026-10-31 (👁)
- What to look at:
  - Golden: `tests/views/golden/browser-hotswap.png` (hot-swap mode for an Operator: the accent bar "Hot-Swap: presets of Operator ×" over the device's presets). `browser-panel.png` / `browser-search.png` were re-recorded: the new filter / tag chip row under the colour chips and the width handle on the browser's right edge.
  - Live (`pqdaw`; the User Library is `Documents\pqdaw\User Library`): right-click a device's title → Save Preset: the browser opens on `Presets/<Device>/` with the new file's name selected for typing. Save as Default Preset, then add the same device from the + menu: it starts from those values. Edit a stock device in the circuit view, then Save as New Device: it appears under "User Devices" in the + menu and in the browser's Audio Effects / Instruments; a project using it opens without the library (the text is in the project).
  - Click the preset slot on a device's title bar ("Default", or the last preset loaded): the browser switches to hot-swap mode; Up / Down load each preset in place (wires and macro mappings stay; Ctrl+Z steps back through them); Enter or Esc leaves.
  - Browser → Audio Effects / Instruments: each device with a fold triangle and its presets under it; double-click a device to add it, drag a preset onto the Device view.
  - Right-click a tuning chip or a Tunings-panel card: Save to Library, Hot-Swap Tuning… (selecting a tuning gives the clip / track / main tuning that tuning).
  - Chips: Dur / BPM / Rate / Ch step through ranges on click (right-click: Any); right-click a file → Tags → New Tag…, then its #tag chip filters. Drag the browser's right edge to resize it (double-click: 440 px).
- What was matched against: Live 12 from memory (the hot-swap button and preset slot, presets under their device, Save as Default Preset); the user said exact parity is not required.
- To judge (Q160): the preset slot as the hot-swap button (no separate icon); hot-swap loading on every selection; user devices showing their stock name in the title bar; the chips' ranges.
- Known gaps: modulation wires inside a saved rack are not stored in the preset (only the rack's own chains / mappings); a preset renamed in Explorer keeps its old "name" inside (the browser shows file names).

## T5.12 Drag out: arrangement → browser, → Explorer · 2026-10-31 (👁)
- What to look at (live; a hand check of a real drag to Explorer is part of this task):
  - Drag an audio clip from the arrangement onto a browser folder: a `.pqclip` appears there, its sample copied into `<folder>/Samples/`; hold Alt while dropping: a WAV of the clip as it plays (gain, fades, transpose, reverse) instead. A MIDI clip saves as .pqclip; with Alt it is refused (status line).
  - Drag an audio clip (or a browser sample) out of the window onto an Explorer folder or the desktop: the WAV / the original file is copied there. A clip longer than 60 s renders only when Explorer asks for it (a short pause when the pointer enters Explorer). Play while dragging: the audio does not stop; meters and the playhead freeze during the drag and resume after it. Preference (settings "views.dragOut24Bit"): 24-bit instead of 32-bit float.
  - A MIDI clip dragged out of the window: refused, the status line says MIDI export comes with M11.
- To judge (Q161): the clip move turning into a drag once it leaves the arrangement (the clip snaps back home); the temp files' location; no in-window preference UI for the bit depth yet.

## T4.17 + T4.x-fix-ui M4 QoL leftovers and review UI fixes · 2026-10-31 (👁)
- What to look at:
  - Goldens (regenerated, viewed by the worker): `tests/views/golden/instrument-rack.png`, `audio-rack.png` (four macros, no selector knob; the zone editor's axis and bar ranges; the generic Basic Synth panel title-cased in three columns), `device-chain.png` and `device-wiring.png` (panels fill the Device view's height), `circuit-editor-device.png`, `circuit-editor.png`, `circuit-editor-error.png`, `circuit-editor-probe.png`, `circuit-editor-cost.png`, `circuit-inactive-*.png`, `circuit-tooltip.png` (opened at the readable zoom on the outputs; terminal name pills below Near), `circuit-symbols.png`, `circuit-svf*.png` (mux / select inputs numbered, wider mux, larger + / − signs), `menu-bar.png` (Create > racks), `project-patch-overview.png` / `-band.png` (the master's Out pill).
  - Live: `pqdaw`, a MIDI track: Ctrl+R on a device renames it in its title; group devices (Ctrl+G), then Ctrl+Shift+G ungroups; click a knob and type `250` Enter; in an Instrument Rack set the key unit to Degrees and put a clip with another tuning on the track (zones follow each note's own degree); hover a zone bar (info view); open a device in the circuit view (names readable at once; F fits all); Map a macro (status hint); drag from a jack (status hint).
  - Arrangement: select a clip, Up / Down (moves to the next track that takes it; audio clips skip MIDI tracks), Home / End (marker); select breakpoints and use the arrows (Shift+Up / Down: fine); drag in the empty loop row (a new loop); press a track activator and drag down across the others; select several tracks and drag one's bottom edge; hover velocity stems (the grabbed one is ringed).
- What was matched against: Live 12 from memory; the user said exact parity is not required.
- To judge (Q162, Q163): key zones decided at note-on; one undo step per toggle in a drag-across; the macro panel showing only used macros + a free column, and the selector living in the zone editor; the circuit editor opening at Near on the outputs instead of fitting everything; the generic panel's 2-row layout.
- Known gaps: Q163 item 9 (project patch overview L13 / UI 4, text pane soft wrap and error line, monospace face, live mux input highlight, reorder-drag auto-scroll, a circuit-view glyph in title bars); M7's tuning-automation-at-note-on case (Q162 item 2).

## T5.x-fix M5 review UI items 1–3 · 2026-10-31 (👁)
- What to look at (goldens re-recorded and viewed by the worker; regenerate with `pqdaw --screenshot <scene> out.png --project tests/views/fixtures/audio`):
  - `tests/views/golden/arrangement-audio.png`: the Lost track's missing clip is now a dark body (#242426) with light diagonal hatching and "Missing" in white, centred (the red "Missing" badge on the grey title strip measured 1.39:1); the title strip keeps the clip colour and its name. Fade curves are drawn in a dark shade of the clip colour (62 % towards black) over a lighter wash (black at 25 %); the crossfade window is shaded lightly and its X is drawn only while the clip is selected or hovered.
  - `browser-panel.png`, `browser-search.png`, `browser-hotswap.png`: the same arrangement change (the narrow missing clip is a hatched block).
  - `tests/views/golden/clip-view-audio.png`: the Clip View's properties in two groups side by side (Clip: Gain / Transpose / Detune / Reverse / Fade In / Fade Out; Sample: Warp / BPM / Loop), which halves the box's height; the sample is drawn at unity with the clip gain as a readout ("Gain +6.0 dB", top right; at +6 dB the waveform used to fill the box and look clipped); the start marker is an accent-coloured flag filling the strip and a 2-px line.
- To judge: the hatch density and the missing body's darkness; whether the X should also show when the left clip of a crossfade is selected (now only the right clip, which owns the crossfade); the Clip View's two-column widths (the box is 352 px).
- Known gaps: the selected clip's body still lightens (shared with MIDI clips; the review suggested keeping the body colour and marking selection by the title strip and outline only). The 200-px column at the left of the detail view is the Info View (hover help), not part of the Clip View; it is empty in the golden because nothing is hovered. No time ruler or zoom on the sample display yet. Warp-Off clips that a tempo increase made overlap their right neighbour (H7: the audio ends at the neighbour's start) are still drawn at their full length under it.

## T5.x-library-prefs Preferences → Library · 2026-10-31 (👁)
- What to look at: `tests/views/golden/library-prefs.png` (new: the Library tab with a moved User Library, three Places, the second selected); `audio-prefs.png` / `audio-prefs-wasapi.png` re-recorded (the tab column now lists Audio and Library; the highlight follows the selected tab). Live: `pqdaw`, `Ctrl+,` → Library: Browse… picks another User Library folder (the browser's User Library place re-points and re-indexes at once; Save Preset etc. go there; kept in `%APPDATA%\pqdaw\settings.json` → `library.userLibrary`); Add Folder… / Remove edit the browser's Places (`library.folders`, as before). The browser sidebar: right-click PLACES or a place → Add Folder….
- To judge: the plain-text path row (no path field / text box); the 9-row Places list (no scroll bar: further folders are listed in the browser and removable from its context menu); whether Browse… should offer to copy or move the old User Library's files (it does not: they stay where they were).
- Known gaps: `$PQ_USER_LIBRARY` still wins over the setting at the next start (the window does not say so).

## T5.x-samples-folder Preferences → Library: Samples Folder · 2026-10-31 (👁)
- What to look at: `tests/views/golden/library-prefs.png` re-recorded (a "Samples Folder" section between User Library and Places: the path, default `<User Library>\Samples`, and Browse…). Live: `pqdaw`, `Ctrl+,` → Library → Samples Folder → Browse… (applies at once; kept in `settings.json` → `library.samplesFolder`; `$PQ_SAMPLES_DIR` wins at start). A folder outside the User Library and every other place shows in the browser sidebar as "Samples", second under PLACES, and is indexed. New samples go there: clips Alt-dropped on the browser (rendered WAVs) with no folder under the pointer, and the sample copies of clips saved to the User Library's Clips/ (only when a folder is set; else Clips/Samples/ as in T5.11).
- To judge: whether the default should also take the clips' sample copies (now they stay in Clips/Samples/ until a folder is chosen); whether the Samples place should offer "Remove" (it does not: it is set in Preferences).
- Known gaps: no "reset to default" (choose `<User Library>\Samples` again, or clear the field in settings.json); a project's own `samples/imported/` (T5.8 Collect All) is unchanged on purpose.

## T5.x-circuit-chain The circuit view at the Track level; opening a band of the project patch view · 2026-10-31 (👁)
- What to look at:
  - `tests/views/golden/circuit-track-chain.png` (new): a MIDI track Keys = Operator → Auto Filter at the Track level, fitted: each device in its labelled boundary (the kind's accent bar: orange instrument, blue effect), MIDI on the left, Mixer on the right, Operator's `out` wired into the Auto Filter's `x`.
  - `tests/views/golden/project-patch-zoom.png` (new): the sketch project with its Keys band opened (Operator and Saturator opened to their atoms in frames inside the band).
  - `project-patch-overview.png`, `project-patch-band.png` re-recorded (M4 review L13: every block named, no pin stubs below Near, track-colour band tints); `circuit-editor-device.png` re-recorded (the Track button in the editor's title bar).
  - Live: `pqdaw`, a MIDI track with Operator → Auto Filter → EQ Eight (and an Audio Effect Rack with two chains, one holding a nested rack): right-click a device → Open in Circuit View (the chain, framed on it); double-click inside another device's boundary (its editor; Track goes back); Ctrl+Alt+C on the selected track; in the project patch view (Ctrl+Alt+P) double-click a band, then F.
- To judge (Q164): Open in Circuit View going to the Track level first; the Track level being read-only; a band double-click opening every device in place (dense with Operator); the boxes' look (accent bars, title strips, pills when zoomed out).
- Known gaps: inactive branches are not hidden inside the chain's boxes; cross-track modulation wires are not drawn at the Track level; the project view's modulation wires are not yet routed in the gutters between bands.
## T5.x-index-progressive Browser: tree first, then the indexing line · 2026-10-31 (👁)
- What to look at (live, no golden: the line only shows while indexing): `pqdaw` with a large Samples folder not indexed yet (or delete `%LOCALAPPDATA%\pqdaw\library\index.pqi`). The Samples place shows all its folders within about a second; Dur / BPM / Rate stay blank for files not read yet. Under the column header a one-row line "Indexing Samples: 12,345 / 118,842" with a 2-px accent bar along its bottom edge fills in (updated 4× a second) and disappears when done. While a rebuild has been listing for over 300 ms it reads "Listing Samples: n files" instead.
- To judge: its place (under the column header, full content width; the sidebar is too narrow for the counts); whether unprobed files should sort last by Dur / BPM / Rate (they sort as 0 now) and whether a duration filter should keep them (it leaves them out until they are read).
- Known gaps: MP3s without a Xing/Info frame count show an estimated length (bitrate × size) in the browser; the clip gets the exact length when loaded.
## T5.x-one-circuit The whole project is one circuit; lane windows · 2026-10-31 (👁)
- What to look at:
  - `tests/views/golden/project-circuit-device.png` (new): "Open in Circuit View" on Keys' Saturator in the sketch project, then zoomed out to the whole project (the canvas fit; the band stays open): the Saturator outlined (focus), Operator and Saturator opened in their labelled frames ("Operator  Instrument"), the group, Pad, Mod, the return and the master with Out around them. Note how much an opened Operator dwarfs the rest.
  - `tests/views/golden/project-patch-lanes.png` (new, `--project tests/views/fixtures/audio`): the lane windows' column at zoom 1.5 over 8 bars (twice the default span, so twice the default width): audio clips with their waveforms (stereo, mono, reversed, Re-Pitch), the missing sample's grey clip, a MIDI clip with its notes, bar numbers, bar / beat lines.
  - `project-patch-overview.png`, `project-patch-band.png`, `project-patch-zoom.png` re-recorded: the sources are lane windows (192 wide, 4 bars), all in one column; the opened frames name the device's kind. `circuit-track-chain.png` removed (the Track-level view is gone).
  - Live: `pqdaw`, a MIDI track with Operator → Auto Filter (and an audio track with a sample): right-click a device → Open in Circuit View (or double-click its title): the project patch view with the band opened, framed on it; Ctrl+wheel out to the rest of the project; double-click inside the Auto Filter (its editor; its Track button comes back here); double-click a frame's title strip (closes it). Over a lane window: wheel scrolls time, Ctrl+wheel zooms it (the windows widen, the chains move right); press Space (the playhead runs down the windows and pages them); double-click a MIDI clip (its piano roll), an audio clip (its Clip View). Ctrl+Alt+C on the selected track.
- To judge (Q165): opening without the morph from other views; double-click inside a device = edit, its title strip = close; one shared time window for every lane window and the aligned column; the width law (192 … 768 world units for 4 … 16 bars); the window look (title row, bar numbers only at Near).
- Known gaps: an opened band with Operator is so large that, zoomed out to see it in context, the other bands are slivers (semantic zoom shows atoms or blocks, nothing in between); the lane windows draw no automation, fades or loop braces (display of clips only); no deep-zoom sample reads in the windows; cross-track modulation wires into opened devices still take the target band's title strip, not the gutters between bands.

## TMM.4 Meta-module faces; the Phase accumulator face · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-phase-acc-z{0.05,0.25,1,3}-{1,2}x.png` (new): one `acc1 = meta_phase_acc(note, fm)` call on the circuit canvas at four zooms and two UI scales, with fixed values (440 Hz, phase 0.3, amplitude 2) and four still voices from a synthetic tap. Left arc = frequency (0 Hz at the bottom), right arc = amplitude, bottom arc = phase; the centre hub is the output, its lead running up through the top gap to the output jack; each voice is a glowing dot on the orbit with a spoke and the trail of the phases read during the last frame. At 0.05 the whole face is about 6 px: everything is still drawn (a miniature), nothing is swapped for a box.
  - `tests/views/golden/project-meta-faces.png` (new): the project patch view, whole project fitted: Lead, Bell and Sub start with a Phase accumulator face (Lead and Bell with still voices), Keys with Operator's plain block for comparison.
  - Live: `pqdaw`, View > Project Patch (Ctrl+Alt+P) on a project whose MIDI track has a chain Phase accumulator (no menu entry yet: TMM.10 adds the Meta Modules category; until then `ops::addMetaDevice` / a project file with `"patch": "meta:phase_acc"`). Drag the arcs (up / down for frequency and amplitude, left / right for phase; Shift fine, Ctrl snaps the amplitude), at any zoom; double-click an arc to reset it; double-click the hub or the face's corners to open it to its atoms, the opened frame's title strip to close it. In a device's circuit editor (Edit Device Circuit) type `acc1 = meta_phase_acc()` and use `acc1`: the call becomes a face that edits the device's state.
- To judge: the face's look at near / mid / far zoom (neon blue signal on the dark body, amber values like every other control, label-free); the drag law (relative, the arc's on-screen extent per full travel with a 150 px floor, so far zooms drag the same distance as 150 px); the output's lead through the top gap; double-click on an arc = reset vs on the frame = open; the voice look (dot + spoke + one frame's trail; TMM.2's real taps replace the synthetic ones).
- Known gaps: no voice dots in the app yet (TMM.2's voice taps are being built; the face's reader interface is ready and tested with synthetic voices, the app binds nothing); no menu to add a meta module (TMM.10); the face is not yet the chain device's panel in the Device view (TMM.10); a nested face edits state only in the circuit editor's root patch of a project device (deeper levels and standalone files show the defaults, read-only).

## TMM.11 Envelope meta module · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-envelope-z{0.1,0.5,1,2}-{1,2}x.png` (new): one `env1 = meta_envelope(x)` call (attack 30 ms bent up, decay 400 ms bent down a little, sustain 0.45, release 0.9 s bent toward a line, amount 0.8) with eight still voices in different stages: two rising, one at the peak, one decaying, one sustained, three released (one early, above the sustain; two on the release). Label-free: the shape filled in the accent, three white breakpoints (peak, decay's end, release's end), a small ring in the middle of each segment (its bend), the amount slider at the right; the signal passes through (`in` on the left at the output's height, `done` the second output).
  - `tests/views/golden/device-meta-envelope.png` (new scene `device-meta-envelope`): the Device view of "Pluck" = Phase Accumulator → Wavetable → Envelope, the Envelope's face as its panel (fitted to the height), its voice input and output sockets, six voices in every stage.
  - `tests/views/golden/project-meta-envelope.png` (new scene `project-meta-envelope`): "Shape" opened in place in the project patch view: acc1 → wt1 → env1 as faces, env1 a VCA on the Wavetable, its `done` wired to the instrument's.
  - Live: `pqdaw --screenshot device-meta-envelope out.png` / `project-meta-envelope`; in the app: a MIDI track, Device view, + → Meta Modules → Phase Accumulator, + → Wavetable, + → Envelope (continues the run, as a VCA); play notes and watch the dots ride the shape; release a chord and hear the Envelope's release (no longer the run's 5 ms ramp). In a device's circuit editor type `env1 = meta_envelope(sig)` and wire `env1.done` to the instrument's `done`.
- To judge (Q?-TMM.11-a): the time axis (log per segment by each time's control travel, fitted to fill the display, the fit frozen during a drag and re-fitted when it ends); the gestures (breakpoints drag their times ↔, the decay's end also the sustain ↕; the plateau ↕ = sustain; the rings — or the segment's line itself — ↕ bend it; Alt-drag is the canvas's pan, so the plan's "Alt-drag bends" became the rings); the curve law (the attack bends both ways from straight; decay and release from straight-ish (up) through msenv's exponential (middle) to steeper (down)); the release time meaning "from full level" when bent; dots for voices released above the sustain (drawn at the release's start, at their real level); amount 0–1; no Envelope instrument form (alone it would play DC).
- Gestures (each one undo step, never a compile, tested at zoom 0.1 and 1.5): drag a breakpoint, the plateau, a ring, the amount; Shift fine; double-click a control resets it (a breakpoint both its params, one step); Esc cancels a drag.
- Known gaps: no loop / trigger modes (msenv's modes are not exposed: the Envelope is mode None); levels are fixed (Initial 0, Peak 1, End 0: amount scales); nested params are not automatable (MM-wide).

## TMM.10 Meta modules as devices: chains, Device-view face panels, voice continuity, menus, presets · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/device-meta-chain.png` (new scene `device-meta-chain`): the Device view of "Meta Lead" = Phase Accumulator → Wavetable → Auto Filter. The two meta devices' panels ARE their faces (the same vector faces as the circuit view), fitted to the Device view's height (the Wavetable at ≈ 0.85, the Phase accumulator capped at 1.5 and centred in a panel ≥ 212 px wide so its name fits), the usual title bar (activator, name, preset slot). Sockets on the faces show the flow: the accumulator's output on its right edge, the Wavetable's voice input top-left and its output. Still synthetic voices (a four-note chord) on both faces.
  - `tests/views/golden/project-meta-chain.png` (new scene `project-meta-chain`): the same project in the project patch view, the Meta Lead band focused: the accumulator's output wired into the Wavetable per voice, then Auto Filter and the mixer; Meta Bass below (accumulator → saw Wavetable, nothing after it).
  - `tests/views/golden/browser-{panel,search,hotswap}.png` (regenerated): the browser sidebar's new category "Meta Modules" under Audio Effects.
  - Live: `pqdaw --screenshot device-meta-chain out.png` / `project-meta-chain`; in the app: a MIDI track, Device view, + → Meta Modules → Phase Accumulator (replaces the instrument), select it, + → Wavetable (continues its voices), + → Auto Filter; play a chord. Or the browser's Meta Modules (Enter / double-click / drag).
- To judge (Q?-TMM.10-a): the face as the whole panel (no labels, no knob row: values in the info view and tooltips); the height fit (scale range 0.5–1.5, the minimum panel width); the sockets in the Device view; the 5 ms release at the end of a meta voice run when no Envelope is in it (a declick; TMM.11's Envelope will shape the real release); a Wavetable added after a non-meta device replacing the instrument (until Shape mode, TMM.8).
- Gestures (each one undo step, tested): every face gesture works in the Device view as in the circuit view (drags relative in device px, Shift fine, double-click reset, keyframes, harmonic rows, draw tools, Esc cancels a drag); right-click on a face control → Show Automation; an automated face control carries the LED; presets save / load (a meta preset takes its slot's kind), Hot-Swap Presets keeps wires; copy / paste / duplicate keep the state.
- Known gaps: automation / wires / macros on a Wavetable's fold / warp / sync are still refused (baked only until TMM.8's live path: the Accept's "switches to the live path and back" waits for it); meta devices inside rack chains do not form voice runs (only a track's own chain does); the Device-level editor adds a meta module by typing `meta_wavetable` in Add (named `wt1`), there is no menu there.

## TMM.9 Wavetable face II: harmonic editor, draw tools, basic shapes · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-wavetable-harmonics-{1,2}x.png` (new): one Wavetable call at zoom 2, a drawn-looking keyframe (a saw with a formant bump and a quiet 61st harmonic), the harmonic rows zoomed out to 256 bars (Ctrl+wheel), harmonic 61 hovered (the column highlight in both rows; the info view reads "Harmonic 61 · Keyframe 1: 0.044 (−27.2 dB), phase …, showing 1-256"). Dense bars merge into columns of the loudest; the scrollbar under the rows shows the view (a quarter of 0-1023).
  - `tests/views/golden/meta-wavetable-draw-{1,2}x.png` (new): the pencil lit, the 16-column snap grid on, a stepped stroke drawn over the second half of the cycle (snapped to columns and 1/8 values), the snapped cursor ring with its cross hairs; the options in the display's corner (grid, normalise, remove DC); the harmonic rows follow the drawing.
  - The TMM.7 goldens (`meta-wavetable-z*`, `meta-wavetable-poly-z2-*`, `meta-wavetable-voices`, `project-meta-wavetable`) are regenerated: the draw tools sit between the mode switch and the (1 unit narrower) shape cells, the harmonic rows are 1 unit taller with a scrollbar below, amplitude bars are absolute (a saw's fundamental at 0.64 of the height, not full) and brighter (the slots are drawn under them now).
  - Live: `pqdaw --screenshot project-meta-wavetable out.png`; in the app, a project with a chain Wavetable (no menu entry until TMM.10), View > Project Patch.
- To judge (Q?-TMM.9-a): the Serum feel of the rows (paint across bars, Shift line, right-click / right-drag / double-click reset, wheel scroll, Ctrl+wheel zoom to all 1024 and back, Alt = dB view while held); absolute amplitude scale vs relative; quiet harmonics' phase ticks faded; DC as an outlined bar 0; the draw tools' glyphs (scribble, two points, S through three points); draw mode replacing the stacked display; the edited-keyframe rule (selected keyframe; after a position drag the one at the position, a hollow marker where the first edit makes one); grid as columns + 2/n value steps; normalise / remove-DC as the table's flags.
- Gestures (each one undo step, never a compile; tested): a paint / line / reset drag across bars (amplitude or phase row); a right-click or double-click on a bar; one stroke of the pencil / line / curve; the first stroke between keyframes (the new keyframe and the stroke together); normalise / remove DC; a basic shape on the edited keyframe. View state without undo: the tool, the grid, scroll and zoom.
- Audio: baked fold / warp / sync drags and strokes on baked tables are now heard per step (preview tables of 8 dense frames, ≈ 12 ms; the full 64-frame table 0.1 s after the drag pauses): no more ≈ 15 Hz stepping.
- Known gaps: no dB painting (Alt+drag pans the canvas); voice dots are not drawn in draw mode; the drawn cycle is shown raw (normalise / remove DC are applied by the table, the stacked display shows them).


## TMM.7 Wavetable face I: display, voice dots, position + keyframes, phase slider, knobs · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-wavetable-z{0.1,0.5,1,2}-{1,2}x.png` (new): one `wt1 = meta_wavetable(ph)` call on the circuit canvas, the demo table (saw at 0 → square at 0.5 spectral, → a vocal-like cycle at 1 crossfade; 64 dense frames), position 0.4, phase 0.3, warp 0.25 bend, no voices: the dashed line and dot at the read phase. Reference for the stacked look: Live's Wavetable display (the screenshot the user sent, `Screenshot 2026-11-01 010456.png`): frames as offset lines receding up-right, the current one in the accent.
  - `tests/views/golden/meta-wavetable-poly-z2-{1,2}x.png` (new): the same with eight synthetic voices, the pos input wired so each voice reads its own frame: a glowing dot per voice on its frame, a dotted bar, the faint glow of the phases it read during the frame, its frame drawn faintly in blue; the phase slider's per-voice ticks (the phase input is wired).
  - `tests/views/golden/meta-wavetable-voices.png` (new, `pq_tests_playback`): a chain Wavetable playing an eight-note chord through the engine (NullDevice-style blocks): every dot is the phase its voice read (checked against the engine's tap reader); at audio rate each voice's reads cover the whole cycle in one frame, so the glow density is a soft light along the curve — honest about 60 fps vs audio rate.
  - `tests/views/golden/project-meta-wavetable.png` (new scene `project-meta-wavetable`): the project patch view with "Pair" opened in place — `acc1 = meta_phase_acc()` wired into `wt1 = meta_wavetable(acc1)` — both faces with voices; the "Wave" band's chain Wavetable above.
  - Live: `pqdaw --screenshot project-meta-wavetable out.png`; in the app, a project with a chain Wavetable (`ops::addMetaDevice(..., "wavetable")`; no menu entry until TMM.10), View > Project Patch, play notes.
- To judge: the stacked display (density of 64 lines, the up-right offset, the highlighted fill); the dots / bars / glow ("polyphony should look dank"); the layout against the sketch (input top-left by the Phase/Shape switch, display, position slider right with markers and gap glyphs, phase slider below, fold / warp / sync with the warp-mode glyphs under warp); the output jack sits at the display's row on the right edge, not bottom-right as sketched (wires are orthogonal and leave beside the position slider; a chain device's output is at its band's pin row anyway); the harmonic rows' look (read-only until TMM.9; phase drawn relative to a sine); the label-free glyphs (fold, sync, modes).
- Gestures (each one undo step, never a compile; tested): drag position / phase / knobs (relative, Shift fine; double-click resets a knob or the phase); click a keyframe marker = select, drag = move between its neighbours (Ctrl: on the dense frames); double-click the position track = a keyframe there from the frame played there; Delete = remove the selected keyframe (never the last); a gap glyph toggles spectral ↔ crossfade; a Basic Shapes cell replaces the selected keyframe's cycle; the warp-mode switch (a setting: one recompile); Shape mode is refused with a status-line reason until TMM.8.
- Known gaps: baked knob drags update the face at once but the audio table at ≈ 15 Hz (the off-thread bake takes ≈ 63 ms): fast fold / warp / sync sweeps sound stepped (Q?-TMM.7-a 9 proposes a preview build); harmonic editing and draw tools are TMM.9 (their space is reserved: the rows, the gap left of the chooser); Shape mode arrives with TMM.8; 32 Wavetable faces fitted far away cost ≈ +0.9 ms per pan frame (ship, bench/RESULTS.md: the live layer is drawn at every zoom).

## T4.18 Device automation · 2026-10-31 (👁)
- What to look at: `tests/views/golden/device-automation.png` (new, 1600 × 900; regenerate with `pqdaw --screenshot device-automation out.png`): a MIDI track Keys = Basic Synth (folded) → Audio Effect Rack (Utility inside, macro 1 "Drive" mapped to its gain) → Auto Filter. Four lanes under Keys: "Auto Filter: Frequency" (a sweep drawn on the knob's log scale), "Audio Effect Rack: Drive" (overridden by hand: grey, with "Re-enable Automation" above the headers), "Chain 1: Volume" (a step to −12 dB) and "Utility: Width" (curved). The Device view shows the values at bar 3: Frequency 3.10 kHz, Width 276 %, the chain's volume box −12.0, each with a small red LED left of the control (Drive's grey).
- Live: `pqdaw`, a MIDI track with Auto Filter and a rack. Right-click a knob → Show Automation (the lane opens under the track; the first click on its dashed line makes the lane and a breakpoint, one undo step). A chain row's right-click menu → Show Volume / Pan Automation. The lane chooser (track header or lane header) lists a section per device in chain order (a rack: its visible macros and Chain Selector, then "<rack> | <chain>" Volume / Pan, then the devices inside), then "Modulation" (the amounts of wires into the track's devices). Play: automated knobs follow the envelope; turning one overrides it (grey LED, the arrangement's Re-enable Automation). Move the device to another track (drag in the Device view) or Ctrl+G / Ctrl+Shift+G: the lanes go with it; delete it: its lanes go too (one undo step each).
- To judge (Q166): the LED (4 px square left of the control, Live's is a small red dot on the control); a macro-mapped param not being offered for automation (its macro is); the chooser's section order and the "<rack> | <chain>" group names; the device view following the envelope at 30 Hz while playing.
- Known gaps: no Show Automation on a modulation ring (wire amounts only through the chooser); zone and chain mute / solo values are not automatable; no automation recording (arm + play) yet.

## TMM.12 Meta Operator · 2026-11-01 (👁)
- What to look at: `tests/views/golden/meta-operator-device.png` (1760 × 900; `pqdaw --screenshot meta-operator-device out.png`): the Meta Operator's panel — four operators A–D side by side, each a Wavetable face beside its Phase accumulator over its Envelope, the exact ratio boxes (A 1, B 2, C 3 ÷ 2, D 7 ÷ 4), the algorithm picker, Feedback and Quality on the left; B reads the three-keyframe demo table, D a saw. `tests/views/golden/meta-operator-circuit.png` (1600 × 900): the same device opened in the project patch view — one row per operator (D on top), each row ratio → accumulator → wavetable → envelope, the modulation switches at the row ends feeding the next row's phase (only algorithm 1's wires are shown), the carriers' sum × velocity on the right. Compare `project-circuit-device.png` (Operator opened: 466 visible nodes; the Meta Operator: 41).
- Live: `pqdaw`, a MIDI track, Add Device ▸ Instruments ▸ Meta Operator. Click an algorithm (the circuit's wires follow), draw in a Wavetable, drag an Envelope's amount (a modulator's depth), set ratios; Feedback on shows its amount; Quality HQ ×2 runs the operators oversampled (the circuit shows the ×2 wash).
- To judge (Q?-TMM.12-a): the panel's density (faces at ≈ 0.77 scale, 1502 px wide); modulation depth = the Envelope's amount (bright default); n = 0 as Fixed; the dropped `voices` / glide / spread; the circuit's row layout.
- Known gaps: the ≤ 20-node and ≤ 1.2× cost criteria are not met (41 nodes; 1.55× / 2.23× Operator without / with feedback, Q?-TMM.12-a 1 and 4); nested params are not automatable (MM's rule).

## TMM.10-fix1 Notes are a signal · 2026-11-01 (👁)
- What to look at: `tests/views/golden/project-meta-wavetable.png` and `project-meta-envelope.png` (regenerated): the forked synths "Pair" and "Shape" now show the note wire `voice.hz → acc1` (a Phase accumulator plays a note only because the note is wired into its frequency); the chain scenes (`device-meta-chain`, `project-meta-chain`, `device-meta-envelope`) are unchanged.
- Live: `pqdaw`, a MIDI track. Add Device ▸ Meta Modules: every module is offered in every slot of every track (an audio track too). A Phase accumulator first replaces the instrument (the note source reaches it: the project patch view draws the notes wire into it); appended after Basic Synth it follows it (FM by the synth's summed audio); on an audio track it takes the clip's audio on its frequency. Right-click a meta device ▸ Chain Input: which input the chain is wired into, or None (it runs freely: one dot on the face, the bar's frequency exactly; the face loses its input socket, the project patch view loses the notes wire). An Envelope first plays its envelope per note.
- To judge (Q?-TMM.10-fix1-a): the menu name "Chain Input" and "None (runs freely)"; whether a Phase accumulator appended after a stock instrument should follow it (now) or replace it (before fix1); item 2 (stock instruments sum their voices at their output).
- Known gaps: the MIDI source node's outputs (note Hz, gate, velocity) are not yet draggable as modulation wires onto device params (Q?-TMM.10-fix1-a, remainder); a chain device's non-chain inputs (the Envelope's gate) are not wire targets.

## TMM.10-fix2 Wires from the note source (Hz piano roll) · 2026-11-01 (👁)
- What to look at: `tests/views/golden/project-patch-notes.png` (new scene `project-patch-notes`; `pqdaw --screenshot project-patch-notes out.png`): Meta Lead framed — its lane window "Notes" with the note outputs Hz / gate / vel under the `notes` pin (their names in a column at the window's right), dashed modulation wires from them over the band's title strip: velocity → the Wavetable's position (per voice), Hz → Auto Filter Frequency (reducer: highest), gate → Drive, and Meta Bass's vel arriving from below into Resonance. Regenerated (the source title "MIDI" → "Notes", the names column, the outputs' pins): project-patch-overview / -band / -zoom / -lanes, project-circuit-device, project-meta-faces / -chain, meta-operator-circuit.
- Live: `pqdaw`, View > Project Patch, zoom onto a MIDI band, drag Hz / gate / vel from its window onto a device: a menu of its params (one undo step); onto a param pin a wire already drives: that param. Hover a note output or its wire: the info view names it.
- To judge (Q?-TMM.10-fix2-a): the outputs' layout (8 px apart in the window's lower right, names inside the window); the title "Notes"; a raw Hz wire saturates any param under the knob-travel law (item 2: a value-unit wire mode is proposed, not built).
- Known gaps: the Device view's cables and the chain circuit (Device level) do not draw note-source wires (they show device-to-device wires only); the Envelope's gate input is not a wire target (Q?-TMM.10-fix2-a 3).

## TMM.14 VCA meta module · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-vca-z{0.1,0.5,1,2}-{1,2}x.png` (new): one `vca1 = meta_vca(x)` on the circuit canvas, the default range and curve, the knob at 0.76 (×5.57), four synthetic voices whose knob positions a modulation spreads (dots on the track and on the curve, with their last frame's trail).
  - `tests/views/golden/device-meta-vca.png` (new scene `device-meta-vca`): the Device view of "Keys" — Basic Synth, then a chain VCA at ×0.60 as its panel.
  - `tests/views/golden/project-meta-vca.png` (new scene `project-meta-vca`): the project patch view with "Trem" opened — `acc1 → wt1 → vca1 = meta_vca(wt1 · env)` on a Bend curve 0 … 2 (bend 0.5, knob 0.75): the wedge fills from the low end since the range does not cross 0.
  - Live: `pqdaw`, a MIDI track, Add Device ▸ Meta Modules ▸ VCA (after Basic Synth: a VCA on its output). `pqdaw --screenshot device-meta-vca out.png`.
- What was matched against: the user's sketch (✕ above a circular knob with a pie indicator from 12 o'clock and a dotted line down, "−20 —— 20" under it, a curve in a box) and SeptaBee's Pomegranate (ring in, pie-wedge knob, out), in the meta faces' look (theme face tokens, vector at every zoom).
- To judge (Q?-TMM.14-a): the dial and wedge (opaque accent, from the value's zero to the pointer); the fine zone as a brighter band of the track with ticks at 10 and 2 o'clock, the decade ticks; the curve box's signed-log display (a flat middle = the fine zone) and the shaded fine-zone band; the four preset chips (linear, bipolar log, exp, log); text sizes (readout 10, range 8 world units); typing (double-click the readout or a range end; digits, '.', '-', k; Enter / Esc); double-click on the knob = ×1; `value` stored as the knob position (an automation lane shows 0 … 1).
- Gestures (each one undo step, tested; none compiles except a preset that switches between Log and Bend): knob drag (Shift fine), min / max drags (on the default bipolar-log scale, 3 significant digits, min ≤ max kept), the curve box's drag (Log: the fine zone's width; Bend: the bend), presets, typed values, double-click resets, Esc.
- Known gaps: no wheel on the knob; no knob snapping to nice values; an audio-rate `value` (ring modulation) is not oversampled (aliasing above Nyquist, Q?-TMM.14-a); typed entry reads key codes (US-layout digits / '.' / '-' / k), not IME text.

## TMM.15 Phase accumulator pitch slider · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-phase-acc-z{0.05,0.25,1,3}-{1,2}x.png` (regenerated): the face at 440 Hz, phase 0.3, amplitude 2 and now pitch +700 cents — the pitch on the right arc (a short fill up from 3 o'clock, octave ticks), the amplitude on the top arc, the output's lead leaving diagonally between them to the jack, "+7 st" in the bottom-right corner.
  - Regenerated because the face's layout changed (pitch 0, so no readout; the pitch handle sits at 3 o'clock, the amplitude on top): `device-meta-chain`, `device-meta-envelope`, `project-meta-faces`, `project-meta-chain`, `project-meta-envelope`, `project-meta-vca`, `project-meta-wavetable`, `project-patch-notes`, `meta-operator-device`, `meta-operator-circuit`.
  - Live: `pqdaw`, a MIDI track, Add Device ▸ Meta Modules ▸ Phase Accumulator (then a Wavetable after it); click the right arc and press Shift+Up / Up, or drag it.
- What was matched against: the user's words ("a pitch slider … on the right where amp is right now, amp will go above; cents, transpose by octaves and semitones; shift up goes to +12").
- To judge (Q?-TMM.15-a): "amp above" read as the top arc (the four controls in four quadrants); the pitch scale (±4 octaves over a 72° arc: a semitone is 0.75°, so the arc shows where you are, the readout and keys give precision); the readout only while transposed / hovered / dragged / typed (the face stays label-free at 0); drag speed (≈ 3 px per semitone, at least 300 px for the whole range); the amplitude arc now drags right or up.
- Gestures (each one undo step, tested at zoom 0.05 and 3): pitch drag in whole semitones from where it started (a cents offset stays), Ctrl single cents, Shift a tenth of the speed; after a press on the pitch arc Up / Down ±1 semitone, Shift ±12, Ctrl ±1 cent (clamped at ±4800); typing digits / '.' / '-' enters cents, an `s` / `st` suffix semitones, Enter commits, Esc cancels; double-click resets to 0.
- Known gaps: the pitch step is not smoothed (a frequency step keeps the phase continuous, so it does not click; glides wait for TX.smooth's general mechanism); typed entry reads key codes (US layout), not IME text; keys act on the pitch only after a press on its arc.

## TMM.16 Wavetable: the picture always matches the sound · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-wavetable-draw-{1,2}x.png` (regenerated): draw mode now shows the cycle as it sounds (bright) over the raw drawing (faint guide). The golden has a bend warp: the bright curve is the drawing bent, where it used to be the raw drawing; band-limited edges show as edges (Lanczos σ), not as ripples.
  - `meta-wavetable-z*`, `meta-wavetable-poly-z2-*`, `meta-wavetable-harmonics-*`, `project-meta-wavetable`, `project-patch-notes`, `project-meta-chain`, `device-meta-chain`, `device-meta-envelope`, `project-meta-envelope`, `project-meta-vca`, `meta-operator-device`, `meta-operator-circuit` (regenerated): the highlighted frame is the full-resolution sounding frame (sharper corners) instead of the 192-harmonic thumbnail; the stack behind changed where a saw → square spectral morph is drawn (see "Changed sound" below).
  - `meta-wavetable-voices` (regenerated, the face over a running engine): the stack and the highlighted frame are the published table read at the level the lowest of the eight voices plays (97 harmonics here, σ-smoothed).
  - Live: `pqdaw`, a MIDI track, Add Device ▸ Meta Modules ▸ Wavetable; add a few keyframes, turn up fold and warp, choose the line tool and drag slowly while a note plays: the sound follows the pointer the whole time, and the bright curve is the folded / warped shape (the faint one is your drawing). Then play a high note: the curve becomes the smoother shape that pitch actually plays.
- What was matched against: the user's words ("the visual of the wave must always match the sound, and vice versa. ALWAYS it should be accurate"; bug reports 2026-11-01_12-12-09 and 12-13-10).
- To judge (Q?-TMM.16-a): the curve follows the playing pitch's level (level 0 when silent) — with fold on a sharp wave the shape at middle C is visibly smoother than at the lowest notes, and changes when a note starts; the picture lags the pointer by one preview build (≈ 10–30 ms) because it is the table that plays, not the drawing; the raw drawing stays as a faint guide in draw mode always (not only while drawing).
- Changed sound: a spectral morph between keyframes whose harmonics are exactly opposite in phase (a saw → square, the default demo) turned each harmonic whichever way its float rounding fell (an incoherent, noisy wave in the gap); now all turn the same way (counter-clockwise, as documented). `tests/golden/audio/wavetable_morph.wav` regenerated.
- Known gaps: with the pos input modulated, a preview is exact around the position param only (other frames keep the previous table until the full build 0.1 s after the drag pauses); an automated / wired fold / warp / sync is drawn at its knob value, not the modulated one; without an engine (the circuit viewer of a standalone file) the face renders from its own model, which equals the table except for a baked fold / warp / sync at pitches above the lowest level (the live-band rule band-limits the source per level).


## TX.patching Free patching: wires add in units, any output onto any input / param at audio rate, free devices · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/project-patch-free.png` (new): the Meta Lead band with two FREE devices on a row under its chain — a Phase accumulator (2 Hz) whose output is wired onto the Wavetable's position, and a Utility whose audio input takes the Lead accumulator's main output. The free accumulator shows both its inputs (hz, pm) as open sockets: nothing feeds them.
  - `tests/views/golden/device-wiring.png` (regenerated): the badges of new wires are a plus (they add in the knob's units; no amount arc, no drag); the LFO-into-its-own-rate wire is built as a migrated (Travel) wire and keeps its amount arc and z-1 tag. The width / balance rings have no faint static span any more (an added wire's reach is its signal's): only the live sweep lights.
  - Live: `pqdaw`, View > Project Patch. Right-click a band ▸ Add Free Device ▸ Meta Modules ▸ Phase Accumulator: it lands under the chain, unconnected. Drag its output socket onto another Phase accumulator's phase arc (or a Wavetable's position slider, a VCA's knob): the wire lands on that control, one undo step. Drag any device's main output onto another device: its menu now lists its parameters and "Input: …" entries (an audio input adds to the chain's signal: parallel routing). Drag a block of the chain down below its band's row: it leaves the series (free); drag it back onto the row: it goes back in. The block menu has Take Out of Chain / Put Into Chain; so does the Device view's (a free device's title bar says "◌ free").
- What was matched against: the user's words (SPEC §15 2026-11-01 "a wire adds its value in the target param's own units", "free patching in the circuit": "dragging the cable onto a frequency or phase slider should just audio rate modulate that param").
- To judge (Q?-TX.patching-a): the free row under the chain (vs. free placement only by nudges); "Input: …" entries in the drop menu; a dragged-down block becoming free (vs. a modifier); the plus badge for added wires; the readout "adds in the target's units · moved +x / −y" in the param's own units.
- Known gaps: two wires can share one vertical routing channel in the band (in the golden the free accumulator's wire to the Wavetable and the Lead accumulator's wire to the Utility run down the same channel and read as one net); face sliders do not draw the live modulation of a wired param yet (the Device view's knob rings do); the Device view draws free devices in list order like the others (only the title marker and the menu tell them apart), and its cable drag targets params only (knobs and face controls: inputs are wired from the project patch view).

## TMM.17 Phase accumulator: colour by octave, radius by frequency · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/meta-phase-acc-chord-z3-{1,2}x.png` (new): an eight-note chord C1 … C8 (32.7 Hz to 4.2 kHz), each voice in its frequency's colour on its own orbit — C1 red and widest (its trail an arc: one frame is half a cycle), G2 rose-red, E3 / C4 purple, G4 blue, E5 cyan, E6 / C8 yellow and small (C8 circles over the hub's ring).
  - Regenerated (the dots changed colour and orbit; synthetic voices there have no engine rate, so they show the module's own frequency — 440 Hz +7 st = 659 Hz, cyan, 0.71× in `meta-phase-acc-z*`; 0 Hz, red and wide, in the scenes): `meta-phase-acc-z{0.05,0.25,1,3}-{1,2}x`, `device-meta-chain`, `device-meta-envelope`, `project-meta-faces`, `project-meta-chain`, `project-meta-envelope`, `project-meta-vca`, `project-meta-wavetable`, `project-patch-notes`, `meta-operator-device`, `meta-operator-circuit`.
  - Live: `pqdaw`, a MIDI track, Add Device ▸ Meta Modules ▸ Phase Accumulator, play a chord across several octaves.
- What was matched against: the user's words ("above 1khz it turns yellow, between 0-100hz its red, 100hz to 300hz its purpleish, then blue, etc. … higher frequencies should get a smaller radius … up to 0.25x the current radius and … infrasonic low notes … 1.25x").
- To judge (Q?-TMM.17-a): the in-between stops (cyan ~620 Hz, green ~820 Hz before yellow); the radius endpoints (20 Hz → 1.25×, 10 kHz → 0.25×), and that voices above ≈ 2.6 kHz circle inside the hub.
- Also fixed (same reports): the engine error "voices: the patch has no voice stages" — deleting a MIDI track's instrument (or undoing its addition) kept the old instrument sounding, and adding an instrument to an empty MIDI track while the project ran stayed silent; and the false "Device 'meta:phase_acc' is not available: it is bypassed" status.
- Known gaps: phase modulation shows as instantaneous frequency (audio-rate pm makes the colour flicker); the static orbit ring stays at 1× as the reference.

## TX.panel-faces Device panels as their circuit block · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/project-patch-panels.png` (new, 1600 × 900): the bug report's case — a "Keys" band whose default synth (its generic panel), Auto Filter and Utility (Bass Mono on: Freq and Audition shown) are drawn as the panels the Device view shows, at zoom ≈ 1; an LFO on "Mod" wired onto the Utility's gain (a socket on the Utility's left edge). Compare with the same devices in the Device view: same controls, same layout, same values.
  - Regenerated, every one looked at: `project-patch-band` (Keys: Operator → Saturator, Pad: Basic Synth → EQ Eight, Mod: LFO, all panels), `project-patch-overview` (the sketch fitted: the project is wider, so the fit is now the Far level — the panels are drawn from their colour-layer tiles as miniatures, wires 1 px), `project-patch-zoom` (the band opened to atoms: unchanged but for one routing channel), `project-circuit-device`, `project-patch-lanes` (the Keys synth's panel beside the lane windows), `project-patch-notes` and `project-patch-free` (the Auto Filter and the free Utility as panels; note-output wires and the accumulator → Utility input wire end on sockets on their edges), `project-meta-faces`, `project-meta-chain`, `project-meta-wavetable`, `project-meta-vca` (the stock devices beside the meta faces).
  - Live: `pqdaw`, View > Project Patch. Turn a knob on a block (vertical drag: one undo step), click a toggle, open a chooser (its menu opens under the control), click a panel's activator; press a knob and type a value (Enter). Drag a block by its title bar (or its body between controls) to move it; double-click the title bar to open the device to its atoms, double-click the atoms' title strip to close them again. Drag an export or an LFO output onto a knob: the wire goes straight to that param. Zoom far out: the panels stay drawn (miniatures) and their knobs still turn.
- What was matched against: the user's words in bug report 2026-11-01_12-15-15 ("the utility in the circuit should just look like the utility ui in the device list below, unless the circuit view is expanded on. this should be the case for all devices with a gui").
- To judge (Q?-TX.panel-faces-a): generated (autoPanel) panels count as "a gui" (Basic Synth is a panel too); the exports' jack strip is replaced by sockets on the block's right edge; the panel's fold triangle is gone in the circuit (blocks keep their size); the wheel over a panel pans the canvas (it does not turn the knob under the pointer); a pressed control keeps the keys (Delete / digits go to it, as in the Device view) until a press elsewhere; far out (below 0.5 device px per unit) the panel is a four-colour miniature (panel, fields, ink, accents; text as bars).
- Known gaps: knobs show no modulation ring and no automated position in the circuit yet, and EQ Eight's display shows no output spectrum there (the Device view's do); the panels make bands much wider, so `focusBand` frames some bands below the canvas's Near level (the panels draw their own text; the canvas's labels need Near); wires still route through the old channels and may cross a panel's edge region (they pass under the panel, which hides them); the "◌ free" glyph renders as a box at small sizes (as in the Device view).


## TX.mod-all Every knob audio-rate modulatable; cables land on the knob · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/project-patch-panels.png` (regenerated): the LFO's wire onto the Utility's Gain now runs along the band's title strip and drops straight onto the Gain knob, stopping at its rim with a plug dot (it used to end on a made-up "gain" socket on the Utility's left edge).
  - `tests/views/golden/project-patch-notes.png` (regenerated): the note outputs' wires end on the Wavetable's position handle (from below), the Auto Filter's Frequency knob (from above) and Resonance knob (from below, under the chain row); the wire into the Auto Filter's Drive — a knob the Clean circuit hides — ends on a socket dot on the panel's top edge where the knob appears.
  - `tests/views/golden/project-patch-band.png` (Keys: the LFO onto the Saturator's Drive, entering from the left at the knob's height), `project-patch-free.png` (the free accumulator onto the Wavetable's position handle, from below), `project-patch-overview.png` and `project-circuit-device.png` (far out: the legs are thin lines into the miniatures' knobs) — all regenerated and looked at.
  - Live: `pqdaw`, View > Project Patch. A MIDI track with Phase Accumulator → Wavetable, a free Phase Accumulator: drag its output onto the Wavetable's warp knob (bottom middle): the wire lands on the knob, and the sound changes (also in Shape mode, e.g. a Wavetable after Basic Synth: before, the drop was refused). Drag knobs and sliders: the wire follows a slider's handle. Hover the wire's outside part: it lights, the leg over the face too; click it and Delete: gone.
- What was matched against: the user's words (TASKS TX.mod-all: "make sure every knob is able to be audio rate modulated … the cables actually touch on / go directly to the location of the knob or slider they are modulating itself instead of added made up input ports").
- To judge (Q?-TX.mod-all-a): the plug dot at the rim; top / bottom entries that cross a panel's title bar or a knob's label / value readout on the way in; the socket on the edge for a control on another tab / band or hidden by a setting (vs. keeping a side pin for those); Shape mode's live path (no ADAA while a fold / warp / sync is wired, ≈ 1.7 samples later than the baked curve).
- Known gaps: the leg over the face is not hoverable itself (the face's control under it is); after switching an Operator section that holds the other of a param's two controls, the leg draws a long L inside the panel until the next rebuild; face sliders still draw no live modulation.

## TX.spectrum Spectrum + response display (reusable), EQ Eight / Auto Filter spectra, the Spectrum module · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/device-meta-spectrum.png` (new): an audio track "Mix" in the Device view — EQ Eight (−4 dB at 250 Hz, +6 dB at 1 kHz, −5 dB at 6 kHz) over the spectrum of a music-like test signal through those bands, with "Measured" on: the measured response (violet) lies on the exact curve; then the Spectrum module's face (the reusable display filling it: Ice-coloured curve with fill and glow, the peak-hold line, 12 dB rules labelled −12 … −60 on the right, frequency labels on dark pads, the PEAK / FREEZE chips).
  - `tests/views/golden/project-meta-spectrum.png` (new): the same in the project patch view — EQ Eight's panel as its block now shows the spectrum too (TX.panel-faces' gap), and the Spectrum face as a block (labels left out at this zoom; the curve stays).
  - `tests/views/golden/device-auto-filter.png` (regenerated): Auto Filter now shows the output spectrum behind its curve, and the measured response with the chip on (it coincides: the scene's signal goes through a linear filter of that response). `device-eq-eight.png` (regenerated): the spectrum follows the bands, the chip offered (off).
  - Regenerated (frequency labels now on PQ Meter's backing pads, placed by priority so they never overlap; looked at): `device-automation`, `device-meta-chain`, `project-meta-chain`, `project-meta-faces`, `project-patch-overview`, `project-patch-band`, `project-circuit-device`, `project-patch-notes`, `project-patch-free`, `project-patch-panels`.
  - Live: `pqdaw`, a track with EQ Eight or Auto Filter, play something: the panel shows the spectrum of the device's output (Device view and the project patch view). Click "Measured" (top-left of the display): the violet curve is what the device does to the signal now (with Auto Filter's LFO on it moves; on silence it fades out). Add Device ▸ Meta Modules ▸ Spectrum anywhere in a chain: a pass-through analyser; point at it for the frequency, the nearest note and the level; PEAK toggles the peak line, FREEZE holds the picture.
- What was matched against: the user's words (SPEC §15 2026-11-01 "analysis modules") and PQ Meter's spectrum (pq meter/src/modules/spectrum.cpp: its draw path — band tint, grid and dB labels, Ice colormap by level, gradient fill, level-weighted 3-pass bloom, body + core, the floor fade, peak hold through the knot spline with its lead fade, label priority / occupancy / backing pad, the cursor readout; analysis behaviour from T4.6's port: FFT 2048 / hop 512, 4× window below 500 Hz, tone-peak / noise-level reader, attack 25 / release 350 ms, hold 1.5 s then 12 dB/s, tilt 4.5 dB/oct, −78 … 0 dB, the 45 ms ease).
- To judge (Q?-TX.spectrum-a): exact curve + measured on demand (vs measured by default, at least on Auto Filter); the violet for measured; the Spectrum face's size and its two chips; the hover readout's 12-EDO note names.
- PQ Meter features not ported: channel modes (L / R, M / S overlays, side), the colour-bar styles (Bars / Both), colour modes other than Ice-by-level and the palette track, the slope guide line, the tracked-note readout (fundamental / loudest), the hybrid 0 Hz axis option, the freeze badge text, settings UI (FFT size, window, smoothing, ballistics, tilt controls). The analyser itself supports smoothing, tilt and the hybrid axis (dsp::SpectrumConfig); the displays use the defaults.
- Known gaps: a Spectrum module nested inside a device's circuit has no tap of its own (it shows its grid); a display added while the view is open gets its feed after the device's unit compiles (the views are woken then), but an EQ panel in the project patch view gets it only at its next re-record; the measured overlay needs a few hundred ms (1.2 s below 400 Hz) to appear after the chip is clicked.

## TX.resize S-drag resizes a module · 2026-11-01 (👁)
- What to look at:
  - `tests/views/golden/project-patch-resize.png` (new, 1600 × 900): the Meta Lead band with its Wavetable face at 1.5× and its Auto Filter panel at 1.25× (every control, label, socket and line in proportion and crisp: laid out at the scaled size, not stretched), Meta Bass's Wavetable at 0.6× below; the Lead's note velocity wired onto the scaled Wavetable's position handle (from below) and the scaled filter's Frequency knob (from the title strip): the cables end on the scaled controls. The blocks after the scaled ones moved right, the band grew to hold them, the chain wires stay straight on the band's spine.
  - Every existing golden is unchanged (an unscaled project lays out exactly as before).
  - Live: `pqdaw`, View > Project Patch. Hold S over any device block (a meta face, a stock panel, a plain block): the cursor turns ⤡. Drag: the bottom-right corner follows the pointer, the top-left stays, a "150 %" readout at the corner; Shift snaps to 25 % steps; there is a detent at 100 %; Esc during the drag puts the size back. S + double-click, or right-click > Reset Size, gives the block its own size. Turn a knob on a scaled panel, drag a handle on a scaled face, drop a cable on a scaled knob. Save, reopen: the sizes come back. Undo does not touch sizes (like nudges).
- What was matched against: the user's words ("holding down s while hovering over a module should let you resize it") and the decision with the user: a uniform scale of the module (face, stock panel or plain block; everything in proportion), stored per instance.
- To judge (Q?-TX.resize-a): the anchor (top-left; the band's spine moves down when a block's main pin goes below it, so its top meets the title strip and the blocks beside it move down a little); neighbours moving right (vs overlapping); the 0.5× … 3× range, the detent and Shift steps; sizes not undoable and kept by Reset Layout; S working without a click on the canvas first; plain blocks keep their label size.
- Known gaps: opened devices, mixers, lane windows and Σs do not resize; the circuit editor's atoms do not resize (their layout is the patch text's); a resize step re-lays out the whole project (≈ 1–2.5 ms at 64 tracks / 158 panels, measured).

## TX.scope Oscilloscope module · 2026-11-02 (👁)
- What to look at:
  - `tests/views/golden/device-meta-scope.png` (new): an audio track "Scopes" in the Device view with three Oscilloscopes. Left: PITCH, locked to the note (its tap carries the voice's pitch: 220 Hz), Tracking 2 cycles of a bright wave (three rising zero crossings per period, held still), the readout "220.0 Hz 2 cyc 9.1 ms 1.38x auto" and "A2 +0 note" (the note name in the spectrum's C3 = 261.626 Hz naming; "note" = the voice's own pitch, not an estimate). Middle: FIXED 12 ms with the rising-edge trigger, L/R in two lanes (L a 110 Hz bright wave in green, R a 165 Hz sine in salmon, lane letters on pads). Right: BEAT over one bar (a kick on each beat, noise ticks on the off-beats): the min / max envelope against project time, beat rules, the playhead, "1 bar 120.0 bpm 2000 ms".
  - `tests/views/golden/project-meta-scope.png` (new): the same three faces as blocks in the project patch view (smaller: the text stays, the chips too).
  - Live: `pqdaw`, Add Device ▸ Meta Modules ▸ Oscilloscope after anything. Click PITCH / MID to cycle the timebase and the channel (Shift: back); FREEZE holds the picture; SET opens every option as rows (click a choice, drag a number up / down, Shift fine, double-click resets, RESET); Ctrl+drag over the trace measures (Δt, the frequency of a cycle that long and its note, peak / RMS / crest / p-p / DC / zero crossings; Esc clears); Alt+wheel zooms time, drag pans while zoomed, double-click resets. In a meta voice run (Phase accumulator → Wavetable → Oscilloscope on a MIDI track) the PITCH timebase locks to the lowest sounding note exactly. Options are saved with the project and undoable.
- What was matched against: the user's words (SPEC §15 2026-11-01 "analysis modules": "as featureful as PQ Meter's oscilloscope") and PQ Meter's oscilloscope (pq meter/src/modules/oscilloscope.cpp, read in full): its timebases (Fixed / Pitch tracked / Beat synced), pitch lock modes (Stable / Tracking / Constant) and defaults (Pitch, Constant 52.2 ms, 20 … 7770 Hz, clarity 0.80, line 1.4 px, glow 0.35, auto gain), the McLeod NSDF detector with its octave walk, adaptive window, retry, jump gating and hold, shape alignment with the polarity anchor, the edge trigger with hysteresis, channels, auto gain (0.72, eased 0.08; beat 0.85), log amplitude, persistence trails (24, faded), glow passes, the Catmull-Rom trace / min-max envelope switch at 4 samples per px, grid, readouts, note readout faded by clarity, lane letters, freeze, zoom / pan, the measure tool and its level statistics.
- To judge (Q?-TX.scope-a): the in-face settings sheet (rows over the plot) instead of a menu; Alt+wheel for the time zoom (wheel and Ctrl+wheel belong to the canvas); the note-locked period from the lowest sounding voice; the face size 260 × 160; options as saved data.
- PQ Meter features not ported (reasons in Q?-TX.scope-a): custom trace colours (pqdaw's signal palette is fixed), "Match MiniMeters" (a competitor preset; Constant + 92.9 ms is two clicks), the measure card's corner setting and level-stats toggle (docked top-left, always full), the per-section Reset buttons (one RESET), a DAW link / fallback tempo for Beat (pqdaw taps its own transport, so there is no link to make).
- Known gaps: a scope nested inside a device's circuit has no tap of its own (as the Spectrum's); the note-locked period needs the module to run per voice (a scope after an instrument detects the pitch); the Beat spans assume 4 beats to a bar in their names.

## TX.groups Ctrl+G groups modules into one chain device · 2026-11-02 (👁)
- What to look at:
  - `tests/views/golden/project-patch-group.png` (new, 1600 × 900): Keys plays Basic Synth → Group; the group's capsule (opened) holds In → Phase accumulator (110 Hz) → Wavetable → Phase accumulator (3 Hz) → Out, its series as solid wires; the free LFO outside the capsule still drives the Wavetable's position (dashed, under the capsule, up into the slider). Bass plays Basic Synth → Group (Saturator → Utility, closed: a block with a miniature).
  - `tests/views/golden/device-group-panel.png` (new): the Device view of Keys — Basic Synth, the group's panel (the circuit of its contents, embedded: In, three faces, Out), the free LFO; the LFO's cable ends on the group's title bar.
  - `tests/views/golden/project-patch-free.png` (re-rendered): the accumulator's wire into the Utility's audio input is now solid (a signal path), the LFO's into the Wavetable's position stays dashed.
  - Live: `pqdaw`, View > Project Patch. Select blocks of one band (click / Ctrl+click / a box), Ctrl+G: the group appears where they were; it sounds the same. Wire inside (drag from In or any output onto inputs, knobs, Out), drag blocks around inside, drag one out (it leaves the group), drop a free block in (it joins). Double-click the capsule's title strip to close it, the closed block to open it. Click its frame and press Ctrl+Shift+G: back to the series. In the Device view the group is one device; zoom (Ctrl+wheel), pan, wire and turn knobs inside its panel; drag its right edge to resize it.
- What was matched against: the user's words (SPEC §15 2026-11-01 (2)) and the decisions with the user (In / Out terminals the user wires; grouping a series keeps its wires; the Device view panel is the circuit embedded).
- To judge (Q?-TX.groups-a): refusing to group at the note source / switched-off devices / nesting; the capsule's look (rounded frame, title strip, terminals as the circuit's input / output symbols), the closed miniature; solid wires into inputs; Ctrl+G making a rack in the Device view but a group in the circuit.
- Known gaps: see Q?-TX.groups-a "Not done".

## TX.spectrogram Spectrogram module · 2026-11-02 (👁)
- What to look at:
  - `tests/views/golden/device-meta-spectrogram.png` (new): an audio track "Spectra" in the Device view with three Spectrograms over 3 s. Left: a bright A-minor pentatonic melody with hat ticks (Magma, log axis from 0 Hz): each note's six harmonics as thin reassigned lines stepping at the onsets, the hats as vertical streaks, the last note's vibrato wiggling, the grid labels 5k / 1k / 100 on pads, the seconds ruler along the bottom. Middle: a minor-seventh pad over a pitch-dropping sub kick every half second (Inferno, the piano keyboard on the left): the pad's partials as horizontal lines, each kick a curve falling from ~110 Hz into its 45 Hz tail with a vertical onset streak. Right (cut off by the panel width; whole in the next golden): the Loop playhead.
  - `tests/views/golden/project-meta-spectrogram.png` (new): the same three faces as blocks in the project patch view; the third is the Loop playhead over one bar (Pastel, coloured by frequency): a 16th-note arpeggio placed by the transport's beat, the beat rules, the write head.
  - Live: `pqdaw`, Add Device ▸ Meta Modules ▸ Spectrogram after anything and play. Chips: MID / L / R / SIDE, LOG / MEL / LIN, the colormap (click to cycle, Shift back), FREEZE, SET (every option as rows: span, window, reassignment, max deviation, consensus, playhead + loop span, floor, ceiling, gamma, fade, tilt, the visual gate's depth / threshold / knee / expand, scale, min / max frequency, colormap, colour by, grid, ruler, note readout, keyboard, scale lines; click a choice, drag a number, Shift fine, double-click resets, RESET). Point at the picture for Hz, the note and (with Scale lines on) the nearest degree of the track's tuning. Options are saved and undoable.
- What was matched against: the user's words ("look at the pqmeter to see how its implemented as thats an effective and visually really cool implementation") and PQ Meter's spectrogram (src/modules/spectrogram.cpp / .h, read in full): its reassigned analysis (three FFTs, Kaiser 6.2, the 85 ms low chain, the leakage mask, max deviation, consensus, the tent splat by max), its level mapping and visual gate with their MiniMeters-calibrated defaults, its colormaps (the ten ramps), colour sources, axes (log from 0 Hz, mel, linear), grid ladder, time ruler, keyboard, hover readout, freeze, the Scroll / Loop playheads, the smooth-scroll servo, and the upload-only-what-changed texture path.
- To judge (Q?-TX.spectrogram-a): the face size 300 × 170; Span in seconds (default 6 s) instead of a speed multiplier; the chips chosen; Scale lines off by default; a stopped transport scrolling the picture away (FREEZE holds it); the gate applying its floor row by row (a cost fix; should look the same as PQ Meter's).
- PQ Meter features not ported (reasons in Q?-TX.spectrogram-a): the DAW link and its bar lines (pqdaw taps its own transport), click and kick-sub detection (their own detectors and corpora), custom / saved colormaps and the palette track (no colour pickers on faces yet), the keyboard's width / opacity / C-colour settings (fixed at PQ Meter's defaults), see-through box opacity, right-click quick settings (chips instead). The Stereo Spectrogram and the Waterfall are separate 3D instruments: not part of this module.
- Known gaps: a Spectrogram nested inside a device's circuit has no tap of its own (as the Spectrum's and the Oscilloscope's); two displays of one instance at different sizes share the analysis of the larger (the smaller shows the same span at its hop); the Loop spans assume 4 beats to a bar in their names; the feed keeps 512 columns, so a face shown again after being hidden starts with at most that much history.

## TX.free-rack The free-device rack over the Device view; cables of the signal path · 2026-11-02 (👁)
- What to look at:
  - `tests/views/golden/device-free-rack.png` (new, 1600 × 900): "Lead" — Basic Synth → Saturator → Auto Filter → Utility — under its expanded rack: three free LFOs (panels) and a free Phase accumulator (its face), the first LFO wired into the accumulator's frequency inside the rack; cables from the LFOs' pins down to the Saturator's drive, the Auto Filter's frequency and the Utility's width (scrolled off to the right: the cable ends at the edge), the accumulator's audio into the Auto Filter's sidechain socket (left edge, second row); along the frames' feet the chain's own path (amber notes into the synth, green audio on).
  - `tests/views/golden/device-free-rack-collapsed.png` (new): the same with the rack collapsed to its tab; the cables drop from the tab.
  - Re-rendered for the tab over the chain (20 px less chain height) and the chain's path at the frames' feet: device-chain, device-wiring, audio-rack, instrument-rack, device-automation, device-group-panel (the free LFO left the chain: it is in the rack, its cable comes from the tab to the group's title bar), device-meta-chain, device-meta-envelope, device-meta-vca, device-meta-scope, device-meta-spectrum, meta-operator-device.
  - Live: `pqdaw`, a track with free devices (circuit: band menu > Add Free Device, or a device's menu > Take Out of Chain), Device view. Click the tab to expand (the arrangement moves up), drag the rack's bottom edge, zoom / pan / wire / turn knobs inside it, S-drag a block. Drag a chain device's title bar onto the rack (out of the chain), a rack block onto the chain (in, where the marker shows). Drag a rack block's output pin down onto a chain knob or onto an input socket. Hover the cables' badges and joints.
- What was matched against: the user's words (SPEC §15 2026-11-01 (3), TASKS TX.free-rack) and the decision with the user (the rack shows the selected track's free devices, the circuit's free row).
- To judge (Q?-TX.free-rack-a): the always-there tab and its look; one global open state and height; the path along the frames' feet (joints, colours), sockets only where a cable ends; cables from the collapsed tab.
- Known gaps: see Q?-TX.free-rack-a "Not done".

## TX.lane-edit Edit clips and automation in the circuit's lane windows · 2026-11-02 (👁)
- What to look at:
  - `tests/views/golden/project-patch-lane-edit.png` (new, 1280 × 800): the sketch's Keys and Pad windows at zoom 2 over 8 bars. A time selection dragged over both (bars 2 … 3.5: lighter, the two clips it touches outlined), automation mode on: Pad's volume automated (a ramp up to bar 2.5, a curved fall to bar 4, the selected breakpoint white) over its clip, Keys' unautomated volume a dashed line; each window names the parameter drawn ("Volume", red) in its title row.
  - Re-rendered (the windows now drawn by the arrangement's own clip painters: the arrangement's title strip / border / badges / missing-sample hatch / fades and crossfade X, names cut at the clip edge instead of an ellipsis): project-patch-lanes (the audio fixture: Re-Pitch and gain badges, crossfade shading, the hatched missing clip), project-patch-overview, -band, -zoom, -notes, -free, -resize, -group, project-circuit-device, project-meta-faces, project-meta-chain, meta-operator-circuit (tiny windows at mid zoom: a few px each).
  - Live: `pqdaw`, View > Project Patch, zoom onto a MIDI track's Notes window. Drag over empty lane: a time selection (also across windows); `Ctrl+Shift+M` (the arrangement's Insert MIDI Clip; the bug report guessed `Ctrl+Shift+T`, which stays New MIDI Track) or right-click > Insert MIDI Clip. Drag a clip's title strip (Alt: copy; into another window of its kind), its edges (trim), `Delete`, `Ctrl+D`, `Ctrl+C` / `V`, `Esc`; an audio window's fade / gain handles. Press `A` (or right-click > Automation Mode / Draw Automation ▸ a parameter): click the line for a breakpoint, drag it, double-click it away. Double-click a clip: its piano roll / Clip View, as before. Ctrl+Alt+P to the arrangement: the same selection and edits there.
- What was matched against: the user's words in the bug report ("highlight sections … make midi clips … with ctrl shift t, or rightclicking … this is basically just a window to that exact same track; should also be able to draw automation here as well. same deal with audio tracks") and the arrangement's own behaviour (it is the arrangement's editor running here).
- To judge (Q?-TX.lane-edit-a): automation drawn OVER the clips in automation mode (the arrangement's mode, shared) rather than lanes under each window; the canvas giving its keys to the window after a press there; the parameter name in the window's title row; the windows' small size at the default zoom for editing.
- Known gaps: see Q?-TX.lane-edit-a "Not done".

## TX.knob-curves Knob curve toggle; wires add before the curve · 2026-11-02 (👁)
- What to look at:
  - `tests/views/golden/device-knob-curves.png` (new, 1600 × 900): "Keys" — a Phase accumulator (frequency bar on Linear: its 100 Hz / 1 kHz / 10 kHz ticks move to their linear places; amplitude on Exponential; small curve glyphs at those controls) → Auto Filter (Frequency on Linear at 1 kHz: the knob near its start, a straight glyph under it; Resonance on Exponential) → Utility (Gain on Logarithmic, −6 dB). Every other knob is unchanged (no glyph).
  - Live: `pqdaw`, right-click a knob in the Device view (or a panel / face control in the circuit) ▸ Knob Curve. Wire an LFO into a filter cutoff: on Octave (its default) the LFO sweeps evenly in octaves (+1 = the whole range); switch the cutoff to Linear and the same wire adds Hz. A wire into a dB knob adds dB.
- What was matched against: the user's words (SPEC §15 2026-11-01 "answers to Q186" + clarification).
- To judge (Q?-TX.knob-curves-a): the curve shapes (Exponential / Logarithmic K = 4.8), the glyph (only when switched), the menu's place and labels, the VCA's exception.

## TMM.13-fix2 MM review UI pass · 2026-11-02 (👁)
- What to look at (every golden re-rendered and looked at; `tests/views/golden/`):
  - Cables and wires: `project-patch-notes` (the note wires amber, entering Frequency / Resonance / the position slider from the gap beside them), `project-patch-panels` (LFO → Utility Gain, mint, down the gap between Width and Gain), `project-patch-band`, `-resize`, `-free`, `-group`, `-lanes`, `-zoom`, `-overview`, `project-circuit-device`, `circuit-symbols` (the "modulation (dashed)" sample is mint); Device view `device-free-rack` (cables at 35 %, the rack left-aligned, the accumulator named), `device-free-rack-collapsed` (no fan from the tab: badges beside the Drive and Frequency knobs; hover one to see its cable), `device-wiring`, `device-group-panel`, and the chain path as a line along the frames' feet in `device-chain`, `audio-rack`, `instrument-rack`, `device-automation`, `device-meta-*`, `meta-operator-device`.
  - Titles: `project-patch-resize` ("Notes" at zoom 0.7), `project-patch-group` ("Notes" off the border, bar numbers after it; In / Out under their terminals; the capsule's round corners; the closed group naming Saturator / Utility; the "free" ring), `project-patch-overview` / `project-meta-faces` / `project-circuit-device` (band names as pills, nothing covers them), `project-meta-envelope` (acc1 / wt1 / env1 on their faces).
  - Faces: `meta-phase-acc-z*` and `-chord` (pitch arc: semitone comb in its middle half, "+7 st" now a visible stretch; leads onto the arcs; chord colours; at z0.05 / 0.25 no pills), `meta-wavetable-*` (lighter glyphs, crossfade glyph, thinner stack, the lead off the gap glyph), `meta-wavetable-voices` ("os" in its cell), `meta-vca-*` (✕ and range rule lifted), `meta-envelope-*` (handles over the voice dots, "done"), `device-meta-envelope` (fills the body), `device-meta-chain` (the accumulator's plate), `device-meta-scope` / `-spectrum` / `-spectrogram` and `project-meta-*` (sockets on the frame's edge, scope readout, solid chips right of the keyboard), `device-knob-curves` (the curve icon beside the Frequency knob).
  - Live: `pqdaw`, a group in the Device view: select inside its panel, Delete or Ctrl+Shift+G (no crash), Ctrl+G with nothing selected inside (the Device view's own Ctrl+G). Hover a dimmed cable's badge in the Device view; collapse the free rack and hover a knob's badge.
- Contrast (WCAG, measured on the goldens: brightest glyph core vs the element's background): scope readout 2.62 → 6.39; spectrogram chips 2.92 → 7.87; group count 2.79 → 5.08; lane "Volume" 2.70 → 5.19; Wavetable glyphs 2.57 → 5.06 on the body (3.92 on the cells' fill); VCA ✕ 2.57 → 5.06, range rule 1.69 → 5.06; face titles 4.35 → 6.37.
- What was matched against: docs/reviews/MM.md (H1, H5, H6, M5, M9, M10, L14, L21–L23, "UI and aesthetic" 1–11 and its contrast table) and SPEC §15 2026-11-01 / 02.
- To judge (Q?-TMM.13-fix2-a): the palette (mint vs the boolean green, amber vs the selection); wires beside controls instead of through them; 35 % cables in the Device view and hover-only cables from the collapsed rack; the chain line along the frames' feet; the pitch arc's ±12 st middle; the capsule radius; faces up to 2× in the Device view.
- Known gaps: no knock-out halo where a circuit wire still crosses text; Device-view cables are not routed around panels; the Wavetable's toolbar stays ≈ 8 px in the Device view; stock panels at fit zoom remain miniatures.

## TX.node-menu The node menu: Tab, drop-to-spawn, insert on a cable · 2026-11-02 (👁)
- What to look at: `docs/reviews/TX.node-menu/node-menu-1280.png` (= golden `tests/views/golden/project-node-menu.png`): the menu over the patch view, "filter" typed — tabs down the left, the search field focused (caret, magnifier), the list grouped by category (AUDIO EFFECTS first: the best match's group), the port dots (in → out, hollow: none), the preview (kind chip, "19 params, 2 in", description, PORTS, PARAMETERS in two columns).
- Live (`pqdaw`, Ctrl+Alt+P):
  - Tab over empty canvas: type `sat`, Enter — a Saturator lands at the pointer as a free block; Tab again on top of it: the two push apart (≈ 0.3 s, then still). Type `0.5` or `* 2`: "Place …" first; Enter places a one-node device.
  - Drag a device's output to empty space: the menu (connectable first, the rest dimmed under "NOT CONNECTABLE"); the pick arrives wired. Hold W and drag out of a param pin or a knob: a backwards cable (onto an output, or empty space: sources first).
  - Hover a chain cable and press Z: a VCA (×1) in the chain; over a wire: a free VCA between its ends. Tab over a cable: insert anything (an output-only `0.5` connects only its output).
  - Shift-drag a free block over a wire (the wire shows selected), release: spliced. Select it, Ctrl+Delete: dissolved, the wire back.
  - Drag an output onto an input with Ctrl held, release: a cable stays on the pointer; click more targets (Ctrl+click keeps it), Esc drops it.
  - The circuit editor (Edit Device Circuit): Tab at the pointer; a wire dragged from a pin into empty space.
- To judge (Q?-TX.node-menu-a): W as the backwards-cable key; chain blocks standing still in the push-apart (only free blocks move); a stock instrument / rack from Tab going into the chain (not free); the menu's size (720 × 440) and the descriptions' wording; Tab inside the menu cycling categories.
- Known gaps: Recent lasts the session (not saved); the User Library entries show no params in the preview (the file is read only when placed); the push-apart re-lays out the whole patch per frame (≈ one relayout: see bench/RESULTS.md); TX.cables' curves are used for the cable hit tests once that task merges (the code asks the canvas's hit test).

## TX.cables Hanging, simulated, glowing cables · 2026-11-02 (👁)
- What to look at:
  - Captures (`docs/reviews/TX.cables/`): `cables-meta-patch-1920.png` (your meta patch from bug 2026-11-02_18-21-54 at rest), `cables-meta-patch-2x.png` (the same at UI scale 2: tube shading, specular line, shadow, plugs), `cables-glow-1920.png` (playing: the track's level lights the audio cables, the VCA's sweep lights the modulation cable; light flows source → target), `cables-sketch-band.png` (the sketch project's band: chain cables, the LFO's cables over the panels to Saturator Drive and the group's Utility).
  - Goldens (`tests/views/golden/`): `project-cables`, `project-cables-far` (far out: thin one-colour curves in the cached chunks), `project-cables-glow`; every project-patch / free-rack / group-panel golden now shows cables.
  - Live: `pqdaw --project tests/views/fixtures/meta-cables` → Project Patch view. Ctrl+drag a block (the nudge) or drag a free block: its cables follow the outline and swing, then settle (≤ 2 s; no frames after). Play: the cables glow and pulse along. Hover a knob with a cable over it: the cable fades to 30 %; a press there turns the knob, a press on the cable's plug selects the cable. Zoom far out: thin, still lines.
- To judge (Q?-TX.cables-a): the slack (6 %: long cables hang ~15 % of their length low), the width (6 units), the swing (damped, about one swing), the glow strength and the flow speed; whether chain cables between adjacent blocks should be cables at all (they are short: mostly plugs).
- With TX.node-menu: its cable gestures (Z / Tab on a cable, Shift-splice target, cable drop, W backwards cable, Ctrl-release) hit the hanging curve; blocks gliding apart after a spawn swing their cables. `project-node-menu` re-rendered (cables under the menu). During a Shift-splice drag the block's own cables stay put (they would cover the cable it is dropped on).
- Known gaps: the glow of a chain / notes / terminal cable is its whole track's level (the engine meters tracks, not each device's output); a cable onto a control's moving handle follows it rigidly (no swing); cables do not avoid blocks (they hang straight, over them, as asked).

## TX.node-menu-fix1 The node menu and new cables, after the user tried them · 2026-11-03 (👁)
- The crash ("using tab to place a module crashed the thing"): a CLICK on a menu row placed the node and closed the menu inside its own press; the tree then captured the press for the closed menu, which was freed at the next frame, and the next cursor query called through it. Fixed in the tree (a widget that leaves it in its own handler is never captured); clicks, Enter, Z, Tab on a cable, splice, dissolve, Ctrl-release, W, drop → menu all run under poisoned frees in the tests.
- What to look at: `docs/reviews/TX.node-menu-fix1/node-menu-1280.png` and `node-menu-2x.png` (= golden `project-node-menu`): the menu in the Phase accumulator's look — near-black body with a faint cyan halo, hairline strokes, rounded geometry, the tabs as glyph + name (the current one lit: bar, glow, cyan glyph), the search borderless with a thin underline lit under the typed text, the selected row's soft glow and bar, a mini port diagram with jacks and cable stubs in the signal colours; the spawn point marked (cyan ring) above-left of the menu. `cable-drag-1280.png` (= golden `project-cable-drag`): a new connection drawn out as the real cable, snapped onto an input (halo, ring on the pin).
- Live (`pqdaw`, Ctrl+Alt+P):
  - Tab, then CLICK a row (the crash): it places; the menu fades in (~0.12 s); Esc returns the keys to the canvas.
  - Drag out of an output: the cable comes out of the port and trails the pointer, swinging; over an input or a knob it snaps (halo, ring); release: the cable swings on into place, no pop. Drop on empty space: it hangs to the menu; pick something: the node arrives with its input where you dropped the cable.
  - W + drag out of a knob or a param pin: the same cable, backwards (snaps onto outputs and blocks). Ctrl-release: connected, and a new cable from the same port stays on the pointer.
  - Hover a cable: its halo, and the info view says what Z / Tab / Shift-drag do there; Tab on it: the cable stays selected while the menu is open. Tab over a note / route / send cable: the add menu (was: nothing).
- To judge (Q?-TX.node-menu-fix1-a): the menu's look (the face tokens reused, no new theme tokens), the 12 px gap from the pointer, how much the cable on the pointer trails (`kLooseCableCarry` 0.45), the snap halo in the selection amber.
- Known gaps: in the atom-level circuit editor a new wire's drag preview stays orthogonal (traces there, as specified); a wire dragged out of the Device view's free rack is handed to that view's cable layer, which draws its own preview.

## TX.all-free Everything is free; the chain is just cables · 2026-11-03 (👁)
- What changed: a track's devices are a set of free blocks; the series is ordinary cables (source → … → mixer). There is no chain row, order or rule any more. The Device view lists the MAIN PATH (follow the main ports from the source to the mixer); blocks off it are only in the circuit and the free rack. Old projects (schema ≤ 16) open with their chain wired in series and sound bit for bit the same (every fixture project: interpreter and JIT, the same render hashes as before the change).
- What to look at: `docs/reviews/TX.all-free/patch-band-1920.png` (= golden `project-patch-band`: every band's path drawn as its cables, source → … → mixer; the Mod track's notes now visibly cabled into its LFO, as the migrated document says), `device-view-1920.png` (the Device view: the path as the list, the blocks off it in the free rack), `broken-path-1920.png` (= golden `device-path-broken`: the cable into the Utility deleted — the list ends at the Auto Filter, the Utility is in the free rack, nothing reaches the mixer).
- Live (`pqdaw`):
  - Device view: drag a device's title bar left / right: it moves along the path (the cables are rewired; one Ctrl+Z puts them back). Delete: the device goes and its neighbours are joined. Drag a block from the free rack onto the list: it is spliced in at that place; a title bar onto the rack takes it off the path.
  - Project patch view (Ctrl+Alt+P): drag any block anywhere — nothing is rewired (only cables decide the path). Draw a cable from a block's main output onto another's main input, or onto the band's mixer: that is a path link. Delete the cable into the mixer: the track goes silent past the break and the Device view lists what is still on the path.
  - Block menu: Take Off Path (keep the block, join its neighbours), Dissolve (delete it, join its neighbours).
- To judge (Q?-TX.all-free-a): which link the path follows at a branch (the oldest that reaches the mixer), that a broken path is silent rather than auto-repaired, the band layout (path in signal order on the spine, off-path blocks on the row below until moved).
- Known gaps: a stock instrument or rack placed off the path is not played (it shows as missing); a MIDI track's notes wired by hand into a block off the path do nothing (Inactive); a cable into another track's mixer is refused (Invalid); racks' own chains are still ordered lists.

## TX.cross-track Loops and notes cables across tracks · 2026-11-03 (👁 small)
- What changed: tracks no longer restrict wiring. A cable that closes a loop between tracks (a block of a group / return cabled back into the track that feeds it, a modulation between tracks, a looping send) is drawn and played: it gets the z⁻¹ badge on its cable (the 1-sample delay at the wire that closes the loop, as in the circuit editor) and the loop runs per sample. A track's notes can be cabled onto an instrument (or a meta module's input) of ANY track: that block then plays the source's notes with the source's voices, beside its own track's.
- Live (`pqdaw`, Ctrl+Alt+P): put a MIDI track in a group, add a Utility to the group, drag the Utility's output onto the MIDI track's mixer — the cable shows z⁻¹ and the status line says it closes a loop (it used to say "not played"). Drag a MIDI track's notes (its source's first output) onto another MIDI track's synth's notes input — it plays the first track's clips (it used to be refused). Nothing else looks different.
- To judge (Q?-TX.cross-track-a): that a loop through two instrument tracks is still refused (named in the status line), that a modulation of a block from its own track reaches the other track's voices as one (global) signal, that instruments still go only on MIDI tracks.
## TX.block-drag Live block drag, blocks never overlap, tiny resize · 2026-11-03 (👁)
- What changed (your words: "clickdragging a module … makes an outline move around with the cables attached to the outline rather than the module itself"; "if i drop a module on top of another module it's supposed to have physics and repel"; "make modules way way way way way smaller"):
  - A dragged block is the block itself at the pointer every frame — its panel / face drawn there over everything, its cables plugged into its real ports and swinging; no outline. Also a selection of blocks (drag one of the selected), an opened group capsule (with its contents), a band by its title strip (its window, blocks and mixer), a Shift-splice drag, and the atom-level circuit editor's node moves. Esc puts it back. The drop is the edit, as before.
  - Blocks never overlap, one rule for every block: after any drop, spawn, resize, nudge or layout change, overlapping blocks push each other apart (the one just dropped / spawned gives way most; a just-resized one holds its place) and glide (~0.3 s) until each has its space with a 12-unit gap; bands and capsules grow to hold them; then no frames. Chain blocks, capsules and opened devices are pushed too now (every block is free); the band's window, mixer and the capsules' In / Out stand.
  - S-resize goes down to 0.05× (was 0.5×). Below 0.25× a block is a miniature: drawn (a panel as its colour-layer miniature), but a press anywhere on it is the block's (select, move, S-resize back up), not its knobs'. Tiny blocks are hit at least 8 px wide, and their pins only take their edges. A cable's plugs follow the size of the block they plug into (tiny on a tiny block).
- What to look at: `docs/reviews/TX.block-drag/block-drag-1600.png` (= golden `project-block-drag`): the Auto Filter panel held mid-drag over the Wavetable and the band below — the panel itself, on top, its input cable and the note-velocity cable onto its Frequency knob plugged in where it is now; Meta Bass's Phase accumulator at 0.05× (a speck between Notes and the Wavetable, its cables' plugs as small). `project-patch-resize` re-rendered: the plugs on the 1.5× / 1.25× / 0.6× blocks are now in proportion.
- Live (`pqdaw`, Ctrl+Alt+P):
  - Drag a panel by its title bar, a face by its frame, slowly and fast, over other blocks and over another band; Esc mid-drag. Select two blocks (click, Shift+click) and drag one. Drag a band by its title. Ctrl+drag (nudge) and Shift+drag (splice) too.
  - Drop a block on top of another: they part and settle. Tab-spawn a node onto a block: the same. Grow a block with S over its neighbour: the neighbour moves away.
  - S-drag a block down as far as it goes; grab the speck and move it; S-drag it back up.
- To judge (Q?-TX.block-drag-a): the push's feel (who moves how far, the 12-unit gap, that it happens on release rather than while dragging), the miniature threshold (0.25×), the plug scaling, that a band dragged onto another band does not push bands apart (only blocks within a level are separated).
- Known gaps: neighbours do not move while you drag (only after the drop); a band dragged by its title onto another band leaves the two bands overlapping (bands are not pushed); a selection dragged out of the Device view's free rack hands over only the block you grabbed; route / send traces with one end on a dragged block are drawn as a straight Z until the drop re-routes them.
## TX.orbit-ports Orbiting main ports, a round VCA, Delete on a cable · 2026-11-03 (👁)
- What changed (your words: "let's make it so that they rotate freely around the device on the perimeter … the input position to look uniquely different from the output one, but they should be circular … and by default move to create the shortest path"):
  - Every block's main input and main output sit just outside its outline — round around a round face (the VCA, the Phase accumulator), along the rounded edge of a panel or plain block — pointing at their cables (several cables: their mean direction; none: left / right). They turn and slide while you drag a block (its own ports and the ports of the blocks it is cabled to), then settle; idle afterwards. Every other pin keeps its place; ports keep clear of each other and of the other pins.
  - Input: a hollow ring; output: a filled disc with a bright core and a soft glow, the same size, in the cable's colour. The cable's plug sits in them.
  - Drag a port along its block's edge to pin it there (saved with the project, not an undo step, like moving a block); double-click it to let it follow its cables again. An output dragged away from its block still draws a new cable; dragged along the edge it slides (and pulled away from the edge again mid-slide, it is the cable after all).
  - The VCA is a circle: the value at the top (where the ✕ was), the knob, minimal ticks (the end stops and the fine zone's ends), a small chevron under the knob. The chevron opens a floating panel under the VCA with the min / max range, the curve box and the four presets (the old lower half, in the face's look); it floats over the canvas, nothing moves, it follows the VCA at any zoom and while it is dragged; the chevron, the panel's caret, Esc or a click anywhere else closes it. In the Device view the panel opens over the face (the device row has no room under it).
  - Delete with the pointer on a cable deletes that cable (one undo step), even with a block selected; off the cables Delete deletes the selection as before.
- What to look at: `docs/reviews/TX.orbit-ports/orbit-ports-1600.png` (= golden `project-orbit-ports`: your meta patch framed on the VCA — rings and discs on each block's edge facing their cables), `vca-panel-open-1600.png` (= `project-vca-panel`: the panel open under the VCA, over the Master band), `vca-closed-z2.png` (= `meta-vca-z2-1x`: the closed round VCA with four voices), `meta-patch-1600.png` (= `project-cables` re-rendered). Every project-patch golden with blocks was re-rendered (the ports moved) and looked at.
- Live (`pqdaw`, Ctrl+Alt+P; `--project tests/views/fixtures/meta-cables` is your meta patch):
  - Drag a block around another it is cabled to: both blocks' ports turn to face each other as you move. Drop it; nothing keeps animating.
  - Press a port and slide it along its block's edge; let go (pinned). Move the block: the pinned port stays. Double-click it.
  - Press an output port and pull straight out: a new cable, as before.
  - Click the VCA's chevron; drag min / max, the curve box, click a preset; Esc / click away; zoom while it is open; drag the VCA while it is open.
  - Select a block, point at a cable, press Delete.
- To judge (Q?-TX.orbit-ports-a): the port size and look (ring vs disc, the glow), the ease (70 ms), the spacing, how an output tells a slide from a new cable, that pins are view state, that a port with cables on both sides falls back to its default side, the panel's place under the VCA (and over it in the Device view).
- Known gaps: an opened group capsule's In / Out chain pins, mixers, lane windows and Σ do not orbit (only device blocks' main ports); inside a block's outline a port is hit only on its disc (far out the block wins); the Device view's cable layer reads the ports where they settled (not mid-slide).
## TX.vca-knob The VCA knob fills the circle, goes all the way round, six draggable markers · 2026-11-03 (👁)
- What changed (your words: "knob should be the vast majority of the circular space" · "20k at 6 o'clock, −20k at 6 o'clock from the other direction" · "i also want to be able to clickdrag on the +1 and −1 marker to adjust the knob curve independently" · "also add a ±10 marker and a ±100 marker as well that can be adjusted"):
  - The knob fills the circle (its track to ≈ 0.85 of the radius, the ticks to 0.9); the value sits inside the dial at the top on a dark pill, the chevron inside the dial below the hub.
  - The travel is a full circle: min at 6 o'clock, clockwise round through 0 at 12 o'clock to max at 6 o'clock. Dragging (up / down, as before) stops at each end; it never wraps round.
  - Six markers: −100, −10, −1, +1, +10, +100, each where it plays — a tick outside the track (±1 longer and brighter) and a dot on the curve in the panel's curve box. Drag a tick round the track, or a dot left / right in the box, and only that marker moves (one undo step), clamped a little short of its neighbours; the curve between its neighbours stretches to meet it, the value there is exactly that marker's. Double-click a marker: back to its default. A marker whose value lies outside min … max is hidden and does nothing.
  - Dragging the curve box's body still widens / narrows the fine zone symmetrically; moved markers keep their offsets. Double-click the box (or the bipolar-log preset) puts every marker back.
  - Old projects sound exactly as before (the markers' defaults are the old curve).
- What to look at: `docs/reviews/TX.vca-knob/vca-closed-z1.png`, `vca-closed-z2.png` (= goldens `meta-vca-z1-1x`, `meta-vca-z2-1x`: the closed VCA at 0.76 with four voices), `vca-panel-open-1600.png` (= `project-vca-panel`), `vca-markers-moved-1600.png` (= new golden `project-vca-markers`: +1 and −10 moved — the fine zone asymmetric, the ticks and the box's dots where they are now), `vca-device-view.png` (= `device-meta-vca`).
- Live (`pqdaw`, Ctrl+Alt+P; `--project tests/views/fixtures/meta-cables`):
  - Turn the VCA all the way up and down: it stops at 6 o'clock both ways.
  - Drag the +1 tick (just above 3 o'clock) round toward 4 o'clock; then the −1 tick on its own; the +10 / +100 ticks. Open the chevron's panel and drag the dots in the curve box. Double-click a tick. Undo.
  - Set min to −50: the −100 tick disappears.
- To judge (Q?-TX.vca-knob-a): the marker offsets + warp design (instead of log-linear segments), the tick sizes and how legible six ticks are at small zooms, the 0.01 minimum gap, that a tick drag follows the pointer round the circle while the knob drag stays vertical.
- Known gaps: the curve box shows the ±10 / ±100 dots close together near the fine zone's ends at the default range (the box's signed-log scale); the markers cannot be typed in (drag only).

## TX.vca-knob2 VCA markers paired, typed and cheap; a more logarithmic curve box; real presets · 2026-11-04 (👁)
- What changed (your words: "normal clicking controls both the + and − value simultaneously unless you ctrl click which does it individually" · "make the curve editor a bit more logarithmic" · "make the presets at the bottom much better … one of them to scale 0→1, one of them −1 to +1, one of them to be default"):
  - **Paired markers.** A plain drag of a marker (a tick on the track or a dot in the curve box) moves the marker of the opposite value with it, mirrored: +10 out by some travel moves −10 out by the same travel (an asymmetric pair keeps its asymmetry). Ctrl+drag moves one alone. The pair stops together when either one reaches a neighbour (a small gap short of it). A marker whose partner is outside min … max moves alone. While a pair moves, both are lit.
  - **Typing a marker.** Double-click a marker to type its place in % of the knob's travel (Ctrl+double-click: that marker alone, else with its pair). The entry shows on the readout (panel closed) or over the curve box (panel open): "±10: 80|". Enter commits, Esc cancels, an empty Enter puts the marker (or the pair) back at its default place. Double-click no longer resets a marker directly.
  - **The curve box** is drawn on a symmetric-log value scale: linear inside ±1, one equal step per decade beyond, so ±1, ±10 and ±100 sit at equal heights apart and the outer curve reads as decades. Display only: the sound is bit for bit the same (tested).
  - **Presets**: six chips, each a glyph of its own curve (value against the knob on a linear scale; a faint zero line where the range crosses 0; a dot at ×1), with a tooltip; the one the state matches is lit. Default (bipolar log ±20k), 0 → 1 (linear), −1 → +1 (linear, an attenuverter), ×0 … ×2 (linear gain, unity at 12 o'clock), Fader (0 … 1 on an audio taper, −18.5 dB at 12 o'clock), 20 Hz → 20 kHz (octave curve). Each sets curve, range, shape and markers in one undo step.
  - **Cost.** The marker placement runs only when the range, zone or a marker changes. Moving the knob by automation or a macro every block no longer re-places the markers: 9.0 → 3.2 ns/sample. The static VCA is now +0.08 ns/sample over a hand multiply (it was +0.70). This uses a general JIT mechanism, not a VCA rule: any device's param math reruns only the parts whose params changed.
- What to look at: `docs/reviews/TX.vca-knob2/vca-panel-presets-2x.png` (the open panel, Default lit, the six chips), `vca-markers-log-scale-2x.png` (moved markers on the new box scale), `project-vca-panel.png` (= golden `project-vca-panel`; `project-vca-markers` re-rendered too).
- Try it: `pqdaw --project` on a project with a VCA (e.g. the orbit-ports scene's), then:
  - Drag the +1 tick: −1 follows, mirrored. Ctrl+drag it: alone. Drag +10 out toward +100: both stop together.
  - Double-click +10, type 80, Enter. Ctrl+double-click −10, type 20, Enter. Double-click a marker, Enter on an empty entry.
  - Open the chevron's panel and hover each chip (tooltips), click them (one undo step each), and watch which one is lit.
- To judge (Q?-TX.vca-knob2-a): typing in % of travel, mirrored delta vs mirrored absolute offset, the chip glyphs (0 → 1 and ×0 … ×2 differ only by the ×1 dot), the preset set (no "invert": the law cannot run max below min).
- Known gaps: the ±10 / ±100 dots still sit close together in x at the default range (left as you asked: "except for crowded dots").

## TX.mixer-look The mixer as a face, at the top right of its track · 2026-11-05 (👁)
- What changed (your words, bug report 2026-11-03_22-37-50: "mixer needs to also look heady and cool, and be positioned always at the top right general area of a track when decomposed into the circuit view, though you should be able to move it / adjust it"):
  - **The look.** The mixer is no longer a plain box with bars: it is a face in the same family as the VCA, Phase accumulator and Wavetable faces — a dark rounded body with a quiet frame and a soft header sheen; the track's colour and MIXER (MASTER on the master) in the header with the **M** (the track activator: lit amber while the track plays) and **S** (solo: lit blue) pills, each with a small halo when lit; a **pan knob** (±135°, its arc from 12 o'clock in the accent); a **volume fader** on Live's fader law with a cap, a glow at the level's end and ticks at +6, 0 (long), −6, −12, −24, −48 dB; a **stereo level meter** over the fader on the same scale (RMS bright, peak lighter, the part over 0 dB in amber; it moves while the transport plays); the volume and pan readouts; a **row per send** (the return's letter in a chip, a blue send fader; expanded: longer, with the level in dB), the send's pin level with its row. A deactivated track's mixer is veiled.
  - **Controls**: M / S click (Ctrl+click S: additive); volume and send faders drag sideways, pan drags up / down (Shift: fine); double-click a fader: 0 dB, the knob: centre. One undo step each. Double-click the mixer's frame: expanded (longer send faders with their levels).
  - **Where it sits.** The mixer is the track's output, so the layout puts it at the band's **top right**: at the top (under the band's title), right of every other block of the band — the chain, the free blocks under it, and any block dragged further right (the mixer moves right with it). Opening the band (devices to atoms) keeps it there.
  - **Moving it.** Drag the mixer by its frame (not a control): it is drawn at the pointer and stays where you drop it in its band — stored from the band's corner, so it travels with the band and nothing else (moving blocks, adding devices, opening the band, reopening the view or the project) moves it. Saved with the project; not an undo step (like a block's place). Dropped on another band it goes back (a mixer is its track's). Right-click → **Mixer to Top Right** (or the band menu's Reset Layout) puts it back.
- What to look at: `docs/reviews/TX.mixer-look/project-mixer.png` (= new golden `project-mixer`: Keys's mixer close up, expanded, 25L at −4.5 dB, soloed, the meter lit with the right channel over 0 dB), `bug-project-mixer-top-right.png` (your bug project: the mixer at the top right of "1 MIDI"), `project-patch-group.png` (mixers and the master's at the usual zoom). 29 project-view goldens re-rendered (every one with a mixer in it) and reviewed.
- Try it (`pqdaw --project bug_reports/fixed/2026-11-03_22-37-50`, Ctrl+Alt+P): the mixer at the band's top right; drag a block past it (it moves right); drag the mixer somewhere else in its band, move blocks around, save, reopen; right-click it → Mixer to Top Right. Play: the meter moves.
- To judge (Q?-TX.mixer-look-a): the face's look and size (120 × 72; 168 wide expanded), the meter over the fader (vs a vertical meter), that a placed mixer cannot leave its band, that an unplaced mixer moves right with blocks dragged past it, that the mixer sits at the band's top even when a scaled block lowers the band's spine.
- Known gaps: no type-in on the mixer's values (drag and double-click only); the meter has no hold tick or clip lamp (the mixer view's meters keep those).

## 👁 TX.pan-laws · the pan law tag on the mixer face (bug report 2026-11-05_21-34-42)
- Every mixer face in the project patch shows its pan law above the knob (BAL / -3 dB / -6 dB / STEREO); click it, or right-click the mixer → Pan Law ▸, to pick Balance, Constant Power, Linear or True Stereo (one undo step). The project-patch goldens show the tag (`project-mixer`).
- Try `pqdaw --project bug_reports/2026-11-05_21-34-42`: its MIDI track loads as Constant Power (the old law, kept); set Balance and pan hard R: no louder than the centre.
- To judge: the tag's size and place; whether the mixer view's strips need the selector too (only the face and its menu have it now).

## 👁 GU.2 Groups in groups, the instrument group's look, copy / paste of blocks, group presets · 2026-11-07
- What changed:
  - **Groups nest.** Select blocks inside a capsule and press Ctrl+G: they become a group inside it (its own capsule, a lighter body, drawn inside the parent's); Ctrl+Shift+G takes them back out. Drag a block (or a whole group) into any opened capsule, at any depth; drag it out into the capsule around it. Closed nested groups are blocks with their miniature, like a closed group anywhere.
  - **The instrument group reads as an instrument.** Only the outermost group fed notes is the instrument: its capsule has the instruments' orange accent, a heavier frame and "Instrument · 16 voices" in its title strip (· mono when mono). A group inside it is a plain group (it runs per note because its parent does; it never voices again).
  - **Atom and value blocks.** An atom from the node menu (Tab) is now an atom block — the atom itself, no generated patch text. "Value" (Atoms tab) is one control as a signal; its curve sets its range.
  - **Copy / paste.** Ctrl+C copies the selected blocks (a group with everything inside it) and the cables among them; Ctrl+V pastes a fresh copy at the pointer — into the capsule under it, else free on the band. One undo step.
  - **Group presets.** A group's block menu → Save as Group Preset (User Library / Groups / <name>.pqpreset). Tab → type its name → Enter spawns a copy, at the pointer, into the capsule under it.
- What to look at: golden `project-patch-nested` (Keys' instrument group holding the opened "Osc" capsule and the closed "Level" block; Bass's plain "FX" group holding "Tone"). Re-rendered for the instrument look (only the capsule's frame, strip and label changed): `project-cables`, `project-cables-far`, `project-cables-glow`, `project-orbit-ports`, `project-vca-panel`, `project-vca-markers`, `project-patch-lanes`, `project-patch-panels`.
- Try it: a new MIDI track (Ctrl+Shift+T), Ctrl+Alt+P; Tab inside the instrument group → "phase acc", "wavetable"; select both, Ctrl+G (a capsule in the capsule); Ctrl+C on it, move the pointer onto another band, Ctrl+V; right-click the nested capsule's frame → Save as Group Preset, then Tab anywhere → its name → Enter.
- To judge (Q?-GU.2-a): nesting by membership only (no cables rewired through the nested group's In / Out); the instrument capsule's orange and label; nested bodies a step lighter per level; that the pasted copy's inside is laid out afresh (its blocks' places are not copied).
- Known gaps: no panels yet (GU.3); the node menu lists group presets with the audio effects' presets (no "Groups" category); voice sources (voice.hz …) are not atom blocks yet.

## 👁 GU.3 Group panels: elements, a closed group drawn as its panel, the instrument group's inspector · 2026-11-07
- What changed:
  - **Every group has a panel** (stored with the group: saved, copied, pasted and kept in group presets). Empty, the group looks as before (its miniature). With elements, a CLOSED group is drawn as its panel in the circuit, and the Device view shows the panel in the group's frame. Panels are authored as data in this phase (preset files, tests); the editor that places elements is GU.5.
  - **Generic elements**: knob (pointer arc / pie / dot / line, track width, sweep, colour token, readout below / above / inside / none, label), slider (horizontal / vertical, bar or dot handle), number box (drag; double-click to type a value), toggle (switch or button look), button (on while held), menu (choices of a setting, or "items"), XY pad (two controls), label, shape (rect / round / circle / line), tabs (show / hide other elements), curve editor (drag points, drag a segment's handle to bend it, double-click to add / remove a point, right-click for the shape and presets), mod source (an output's handle; dragging it to a control is GU.5). Each edit is one undo step; a setting is committed once at the end of a drag (one recompile).
  - **The instrument group's inspector** (Device view, left of the panel): Voices, Mono, Legato, Glide, Steal — the group's polyphony as panel elements (what IG.4's group panel was to be).
- What to look at: goldens `panel-elements` (the Curve tab), `panel-elements-xy` (the XY tab), `panel-elements-2x`, `project-patch-group-panel` (Keys' closed "Synth" group drawn as its 480 × 220 panel), `device-group-panel-elements` (the Device view: inspector + panel). The scenes: `pqdaw --screenshot project-patch-group-panel …`, `device-group-panel-elements`.
- Try it (no editor yet): the scene projects above; in them drag the knobs, click the tabs, drag the curve's end point, right-click the curve, open Steal's menu, double-click the Cutoff box and type 440.
- To judge (Q?-GU.3-a): the element look (the meta faces' family: dark body, accent values, theme tokens); a closed group's panel shows no title (the panel is the user's design); the inspector's look and place (a column at the frame's left); unbound tabs remember their tab per view (not saved, not undoable); a straight curve segment becomes a Power segment when its handle is first dragged.
- Known gaps: no in-app panel editor, send-to-panel, link lines or floating panel window (GU.5); no embedded child panels (GU.6); no rich elements (GU.7); wires into a control on a closed group's panel end at the block's edge pins, not on the element; mod-source handles do not drag yet.

## 👁 GU.4 The Phase Accumulator and the VCA as group presets with panels; Meta Operator deleted · 2026-11-07
- What changed:
  - **The Phase Accumulator and the VCA are group presets** made of atom and value blocks, each with a panel of generic elements. Open one (it is a group): the Phase Accumulator is In → hz + Frequency → × 2^(Pitch/1200) → phasor → + Phase → frac → × Amplitude → Out; the VCA is In → × ← Value → Out. Closed, each is its panel: the PA four knobs (Frequency, Amplitude, Pitch, Phase), the VCA a big 360° knob with its value inside and a curve editor under it (the VCA's law is the Value block's curve: drag its points, right-click for a shape or "VCA (fine zone)").
  - **Old projects convert on load**: a saved Phase accumulator or VCA becomes its module in place; wires and automation lanes move to the value blocks; an unwired VCA becomes one Value block. The sound is the same (PA bit-exact; VCA within −110 dB).
  - **Meta Operator is gone** (its patch, panel, browser entry and tests).
  - The node menu (Tab → "phase acc" / "vca"), Add Free Device and the browser's Meta Modules spawn the modules; Z over a cable inserts a VCA module.
- Old face vs new panel: `docs/reviews/GU4/vca-old-vs-new.png`, `docs/reviews/GU4/phase-acc-old-vs-new.png`, `docs/reviews/GU4/orbit-ports-old-vs-new.png` (the meta-cables patch: the VCA and the PA as panels in the instrument group). The old goldens are kept beside them (`docs/reviews/GU4/old-*.png`).
- What to look at: goldens `module-phase-acc-panel`, `module-vca-panel` (2x), `project-vca-panel`, `project-orbit-ports`, `project-meta-faces` (Phase Accumulator panels heading Lead / Bell / Sub), `project-meta-chain` / `device-meta-chain` (the Wavetable at the notes, a free PA ramping its warp); re-rendered because the sketches changed: `project-cables*`, `project-patch-*`, `project-node-menu`, `project-cable-drag`, `project-block-drag`, `device-free-rack`, `device-group-panel`, `device-knob-curves`, `device-path-broken`, `*-meta-envelope`, `project-meta-wavetable`.
- Try it: `pqdaw --project tests/views/fixtures/meta-cables`: the PA and VCA load as modules (open capsules: right-click → Close Group to see the panel); Tab → "vca" on a cable; drag the VCA knob and its curve's end point.
- To judge (Q?-GU.4-a): the VCA panel (knob + curve editor; the old markers, presets chips and ✕ are gone), the PA panel (the old arcs, phase orbit and voice dots are gone until GU.7), that modules spawn OPEN like any group (closed they are their panels), that a module at a MIDI track's notes is the instrument group itself.
- Known gaps: no markers on the VCA knob; no phase orbit / voice dots on the PA; a cable into a value block inside a closed module ends at the block's edge, not on its knob (GU.5's link lines); the modules are not editable as presets in the library (they are built in).

## 👁 GU.5 The panel window and send-to-panel · 2026-11-07
- What changed:
  - **A group's panel window**: the small window button at the right end of an opened capsule's title strip (or the block menu's Panel Window) opens it, floating over the circuit. Drag its title to move it, its corner grip to resize it (the panel zooms to fit), – to minimise (title bar only), × to close; the button reopens it where it was. Place, size, mode and minimised are saved with the project (view state, not undoable).
  - **Send to panel**: click a control in the circuit (a face's knob, a value block, a param pin; a ring marks it) and press **P**, or the window's **+**, or drag a block onto the window (its controls land where dropped; the block stays put), or drag an output's cable onto it (a mod source). The element is the control's default kind (knob / toggle / menu / number / mod source); it and the circuit's control are the same control. The control goes to the innermost group around it with an open window, else its outermost group.
  - **Edit / Play** (the title bar's Edit toggle): edit selects (click, Shift+click, frame), moves, resizes (8 handles), snaps edges and centres to the others and the panel (4 px on screen, guides; Alt: free), aligns / distributes / reorders (right-click), deletes, duplicates (Ctrl+D), nudges (arrows), sizes the panel (its corner). The **inspector** on the right: kind, binding (a menu per block), visibility (shown while a tabs / menu / toggle has a value), X / Y / W / H, every style field of the kind, and a control's curve editor. Every gesture is one undo step.
  - **Mod sources**: in play mode drag a mod source onto a knob of the panel: the real cable; the knob (or slider) shows a modulation ring.
  - **Link lines** (dashed, in the circuit, under the window): every element's while the window is the active one (clicked) or its group is selected; else the hovered element's alone.
  - A wire into a control inside a **closed** group now ends on that control's panel element (no edge pin), and a cable dropped on such an element drives the control inside.
- What to look at: goldens `panel-window-closed` (the capsule's header button), `panel-window-open` (play, link lines), `panel-window-links` (the hovered element's line), `panel-window-edit` (a drag with the snap guide), `panel-window-inspector`. Re-recorded (the header button / cables ending on panel elements): `project-cables(-far, -glow)`, `project-orbit-ports`, `project-patch-group`, `-lanes`, `-nested`, `-panels`, `project-vca-panel`.
- To judge (Q?-GU.5-a): the window's look and placement (top right, over the canvas, not a popup); edit mode on open for an empty panel and after a send; the inspector's generated rows; link-line style.
- Known gaps: no embedding of child panels / break apart (GU.6); no rich elements (GU.7); the W-drag of a control onto the window is wired but not tested; circuit selection still does not scroll the Device view to its group.
## 👁 GU.5b Modules look as before; an opened group is a circuit · 2026-11-07
- What changed:
  - **The Phase Accumulator and the VCA spawn closed and look as before.** Their panels are the old faces rebuilt from three new element kinds: the VCA is one `dial` (round 360° knob, value inside, ±1 / ±10 / ±100 markers on the track, the chevron's floating range / curve / presets popup under it); the PA is its body circle, four `arc`s (Frequency up the left, Amplitude over the top, Pitch down the right with its semitone comb, Phase along the bottom) and the `orbit` in the middle (hub lit by the amplitude, voice dots). Both panels are round: the module's ports orbit the circle again.
  - **VCA markers edit the curve.** Each marker is a point of the knob's curve: drag a tick round the dial (or its dot in the popup's curve box) and that point moves, the opposite marker mirrored (Ctrl: alone); one undo step, no recompile. Double-click a tick to type its place in %.
  - **Opened, every group is a circuit.** Double-click a closed module (its rim) to open it: its blocks laid out left to right by signal flow (In at the left edge, Out at the right), atoms drawn as circuit symbols (×, +, the phasor, frac, cents_to_hz …), value blocks as small knobs, the wires among them as straight circuit traces. Double-click the title strip to close it. The same for every group (instrument groups, nested groups, the user's meta patch).
- Old face vs new panel (side by side): `docs/reviews/GU5b/vca-old-vs-new.png`, `docs/reviews/GU5b/phase-acc-old-vs-new.png` (with three voices), `docs/reviews/GU5b/project-vca-panel-old-vs-new.png` (the popup open), `docs/reviews/GU5b/project-orbit-ports-old-vs-new.png` (the meta patch: now a circuit).
- Differences from the old faces: no caption ("vca1" / "acc1": a closed group's panel has no title); the PA's voice dots appear only where a voice reader exists (in the app once GU.7 taps a panel's signal); the PA's output lead and input leads to the old jacks are gone (the ports orbit); pitch drags follow the arc continuously (no whole-semitone steps, no Up / Down or typed pitch); the VCA's presets are curves (Fader is an exponential taper close to the old one); the VCA's voice dots (knob position per voice) are not shown; blocks inside an opened group keep their ports on their edges (no orbiting there).
- What to look at: goldens `module-vca-panel`, `module-phase-acc-panel` (2x), `project-module-circuits` (both modules opened), `project-patch-nested` (nested groups as circuits), `project-vca-panel`, `project-orbit-ports`, `project-cables*`, `project-patch-group`, `project-meta-*`, `panel-window-*`, `project-patch-free` (free PAs as their old faces).
- Try it: `pqdaw --project tests/views/fixtures/meta-cables`; Tab → "vca" / "phase acc": they appear closed; drag a VCA marker; open the chevron; double-click a module's rim to see its circuit.
- To judge (Q?-GU.5b-a): closed-by-default rule; markers as curve points (7-segment default VCA curve); traces instead of cables inside groups and no orbiting ports there; value blocks drawn as knobs everywhere.

## 👁 GU.6 Embed and break apart · 2026-11-07
- What changed:
  - **A child group on its parent's panel is part of that GUI.** Click a closed group inside another (on its panel's frame, not a control) and press **P** (or the window's +, or drag it onto the window): its whole panel appears on the parent's panel, embedded and live: its knobs are the child's controls, its popups and round outline come with it. Embeds nest (a child whose panel embeds a grandchild's).
  - **Break apart** (panel window, edit mode: right-click → Break Apart, or **Ctrl+Shift+G**): the embed becomes copies of its elements at the same places, bound to the same controls, each movable, restylable, removable on its own; one undo step. A nested embed inside comes out as an embed (break it again for the next level).
  - The embed follows renames; moving the child out of the group takes its embed off (undo brings both back).
- What to look at: golden `panel-embed` (Tone embedded in Synth's panel window, its plate and two knobs; below it a broken-apart copy: the same knobs, no plate).
- Try it: `pqdaw`, an instrument group with two value blocks; select them inside the group, Ctrl+G, open the new group's window and send both knobs to it; then click the closed inner group and press P: it lands on the outer group's window. Edit → select it → Ctrl+Shift+G.
- To judge (Q?-GU.6-a): an embed keeps the child's plate (frame and body), a broken-apart copy does not; a group without a panel cannot be embedded (P says nothing to send); embedded panels scale with the element's rect (aspect kept).
- Known gaps: a mod-source cable cannot be dragged from an embedded panel to a control of the parent's (only within the same panel); a group without a panel is not embeddable.

## 👁 GU.7 Rich elements; Wavetable, Envelope and the analysers as modules · 2026-11-07
- What changed:
  - **Wavetable, Envelope, Oscilloscope, Spectrum and Spectrogram are modules**: groups around their native engine (the engine is the one block inside). They spawn closed and look like the old faces; double-click opens the circuit (In → engine → Out, the engine drawn as its face).
  - **Their faces are elements** you can place on any panel: `harmonics` (harmonic editor), `drawtools`, `wavetable` (table display with the position slider and keyframe markers), `warpmode`, `envelope` (envelope editor), `scope`, `spectrum`, `spectrogram`, and a new `meter`. The plain controls are generic: the Wavetable's phase slider and fold / warp / sync knobs, the Envelope's amount slider. Elements bound to the same engine share one state (select a keyframe on the display, the harmonic editor edits it).
  - **Displays on a signal**: a scope / spectrum / spectrogram / meter bound to any block's output gets a tap from the lowering while it is placed (placing it = one recompile). The Phase Accumulator's orbit uses the same tap: **its voice dots now show in the app** with a note playing.
- Old face vs new panel (side by side): `docs/reviews/GU7/wavetable-old-vs-new.png` (old: a sawtooth table with a voice; new: the default sine), `envelope-old-vs-new.png` (old with voices), `scope-old-vs-new.png`, `spectrum-old-vs-new.png`, `spectrogram-old-vs-new.png` (old with signal; new with none).
- Differences: generic knobs (warp fills from its start, not from its centre), the generic phase slider (no fill, no per-voice ticks), no caption, no leads to the old jacks (the group's ports instead), plate outline 1.2 vs 1.25.
- What to look at: goldens `module-wavetable-panel`, `module-envelope-panel` (2x), `module-scope-panel`, `module-spectrum-panel`, `module-spectrogram-panel`, `panel-rich-elements` (each rich element alone).
- Try it: `pqdaw`; Tab → "wavetable", "envelope", "oscilloscope": closed modules. Drag the harmonic bars, the envelope breakpoints. PA → Wavetable → Envelope in an instrument group, play: the PA orbit's dots, the Wavetable's and Envelope's dots. Open a panel window and send a scope bound to a block's output (P on the output pin's block, then set the kind / binding in the inspector).
- To judge (Q?-GU.7-a): sections of the old face classes as rich elements (not rewritten); the position slider kept inside the table display; display state of a signal-bound display not saved; a Wavetable module directly at the notes hears Hz, not phase.

## 👁 GU.9 v2 Racks are parallel groups; the Device view shows them as the rack · 2026-11-07
- **What:** racks are now sets of parallel groups (derived from their wiring; nothing stored). The Device view's rack is the
  same as before — the `audio-rack` / `instrument-rack` goldens render within tolerance of the T4.8 images (unchanged) —
  but every row, knob and zone bar edits blocks: a chain is a group, its volume / pan its Mixer group's value blocks, its
  zones groups made while on, a macro a value block wired into the mapped knob.
- **Look at:** the circuit of a track with a rack (Create > Audio Effect Rack, + a chain): the chains are group capsules
  stacked under the one on the path, fed from the same block and summed into the same one; open a chain to see its Mixer
  (and a zone group after dragging a zone). Edit a chain's volume in the Device view, then its Volume knob in the circuit:
  the same value. Map a macro (Map, macro, knob): a value block "Macro k" appears beside the chains with a cable into the
  knob.
- **Differences to judge:** a macro that maps nothing has no block (its knob waits for a mapping; renaming it asks to map
  it first); variations are named "Variation k"; the rack's activator switches every chain; a muted chain still runs (its
  Gate is 0) instead of being left out; "Open Lowered Rack Patch" is gone (the circuit is the rack); the stacked chains'
  layout in the circuit is plain (no rack frame drawn around them). QUESTIONS Q?-GU.9b-a.

## 👁 GU.8 The example instrument (Wavetable Synth), style schemas · 2026-11-07
- What changed:
  - **Wavetable Synth** (browser → Instruments, or Tab → "wavetable synth": an INSTRUMENT entry). An instrument group built only from the modules: Phase Accumulator ("Osc") → Wavetable → Envelope per note, plus two LFO pairs (each a free Phase Accumulator → Wavetable at ×2 oversampling → × Depth): LFO 1 on the wavetable position (rate 0.5 Hz, depth 0.25), LFO 2 on the pitch (5 Hz, depth 0 c: turn it up for vibrato). Its panel: tabs **Osc / Env / LFO 1 / LFO 2** with the child modules' panels embedded (Osc: the Wavetable; Env: the Envelope; LFO n: its PA, with the rate on its Frequency arc, its shape Wavetable and its Depth knob) and the **Pitch** knob always shown. Spawned on a MIDI track whose path is empty it takes the notes (plays at once); elsewhere it lands off the path like any module. Double-click the rim to open its circuit and rewire anything.
  - **Style schemas** (panel window, edit mode, inspector): "Schema" applies a named style set to the selected elements of that kind (one undo step; labels and texts kept); "Save as" + Enter saves the selected element's style under a name. Built-ins: knob Classic / Minimal / Pie, slider Classic / Minimal. User schemas are saved to `<User Library>\Styles\schemas.json`.
- What to look at: goldens `wavetable-synth-osc`, `-env`, `-lfo1`, `-lfo2` (2x).
- Try it: `pqdaw`; new MIDI track, delete its instrument, browser → Instruments → Wavetable Synth; play a chord; click the tabs; on LFO 2 raise Depth. Open its panel window (header button), Edit, click the Pitch knob → Schema → Minimal.
- To judge (Q?-GU.8-a): the panel layout (embedded module panels scaled down on the LFO tabs); LFO rates / depths; LFOs restart per note (they run inside the voice); spawning at the notes only when the path is empty.
- Known gaps: the tab is not saved (an unbound tabs element is view state); schemas do not follow a User Library moved in Preferences until restart; no schema delete / rename UI.


## 👁 GU.10 Stock devices as group presets; Auto Filter and EQ Eight retired · 2026-11-07
- **What changed:** Utility, Saturator, the LFO and Operator are group presets (Tab / browser / Create: "Utility" …),
  spawned closed as panels laid out like their old faces; double-click opens the circuit of atom and value blocks (and
  PA / Wavetable / Envelope modules). A new MIDI track's instrument is the group "Basic Synth": Phase Accumulator →
  Wavetable → Envelope. Auto Filter and EQ Eight are gone from the app (kept in `retired/` until a Filter module exists).
- **Old face vs new panel** (side by side, 2x): `docs/reviews/GU10/utility-old-vs-new.png`, `saturator-old-vs-new.png`,
  `operator-old-vs-new.png`, `lfo-old-vs-new.png` (the LFO had no golden; its old layout is
  `retired/stdlib/devices/lfo_device.panel.json`). Goldens: `stock-utility-panel`, `stock-saturator-panel`,
  `stock-lfo-panel`, `stock-operator-panel`.
- **Differences:** Utility — no Bass Mono / Freq / Audition, no DC (no filter yet); no title strip or Default chip (a
  closed group's panel has none). Saturator — only the left half: no transfer display, no Oversampling menu, no Color, no
  Waveshaper knobs; Type lists seven curves. LFO — no audio passes through; a jack (`out`) on the right to drag cables
  from. Operator — rows of Coarse / Fine / Level number boxes (Coarse shows 1.00), the A … D tabs over each operator's
  Envelope panel; no Osc / LFO / Filter / Pitch / Global tabs, no algorithm picker, no waveform menus, no partials.
- **Try it:** `pqdaw`, a new MIDI track plays the new Basic Synth; Tab → "Operator" places it closed; wire it (notes in,
  out to the mixer), raise B's Level and Coarse: FM. Tab → "LFO", drag from its jack onto a knob.
- **To judge** (QUESTIONS Q?-GU.10-a): the Operator rebuild's scope; the Saturator computing every curve (a switch block
  would make it structural); the tests' stand-in devices.


## 👁 GU.11 One view, one panel system · 2026-11-07
- **What changed:** every block is a group, an atom block, a value block or a native engine. Stock faces (the
  `.panel.json` panels and their displays), the device preview (Developer > Preview Device File), the per-device circuit
  editor ("Edit Device Circuit", Revert to Stock, Save as New Device, `.pqdevice`) and "Open to Atoms" of a leaf are
  gone. Double-clicking a block opens it only when it is a group. The Device view's menus, the browser's Instruments /
  Audio Effects and rack chains offer the modules (Utility, Saturator, LFO; Operator, Wavetable Synth; the rest under
  Meta Modules); an effect module dropped on the chain lands ON the path. A leaf on the path (an engine, an atom or value
  block) gets a generated frame (its face, or one control per param). Knobs on a module's panel in the Device view are
  cable and Map-mode targets.
- **Goldens re-recorded (36, `tests/views/golden/`):** audio-rack, browser-hotswap, circuit-inactive-hidden /
  -shown, circuit-tooltip (now on `stdlib/envelopes/msenv.pqp`), device-automation, device-chain, device-free-rack
  (+ -collapsed), device-group-panel, device-knob-curves, device-meta-chain, device-meta-spectrum, device-path-broken,
  device-wiring, instrument-rack, project-block-drag, project-cable-drag, project-circuit-device, project-meta-chain,
  -envelope, -faces, -spectrum, -wavetable, project-mixer, project-node-menu, project-patch-band, -free, -group,
  -lane-edit, -lanes, -nested, -notes, -overview, -panels, -resize. Deleted: circuit-editor-device. Audio:
  project_playback, project_tuning_automation, gu9_racks/*, new gu10_utility / gu10_saturator_type0 / _type3.
- **Look at:** device-chain (Basic Synth → Saturator → Utility, all group panels), device-wiring (the default
  instrument's frame is wider than 1280 px: the Utility is off-screen), project-patch-panels, instrument-rack.
- **To judge** (QUESTIONS Q?-GU.11-a): modules on the path from the Device view vs off it from the circuit; a group
  frame repaints whole on any document change; group-panel knobs in the Device view have no wheel / Show Automation /
  Knob Curve / ring; an engine appended to a path holding only the instrument group goes inside the group.

## 👁 GU.13 One panel system for leaves too; group-panel knobs at parity (GU.f2 + GU.f3) · 2026-11-07
- **What changed:** a leaf on a track's path (a native engine, an atom or value block) is drawn in the Device view as a
  panel of the group-panel system — its engine module's panel (the Wavetable's, the Envelope's, an analyser's) or one
  knob / toggle / number element per param and setting — inside the same Live-style frame (jacks, title bar, activator,
  fold, preset slot, rename). A rack's macros are knob elements too. The old `DevicePanel` is deleted. Every knob of every
  panel (leaf, module, rack macro) now takes the same gestures in the Device view and the panel window: the wheel (a run
  of notches is one undo step; the circuit's wheel still pans / zooms), type a number after a click (Enter commits),
  Delete / Up / Down, double-click default; right-click Show Automation and Knob Curve on a module's knob too; the
  automation LED and the envelope at the playhead on a module's knob; the live modulation ring (range faint, sweep
  bright, a dot) instead of the static driven ring; Map mode on any knob; a small curve glyph on a knob switched off its
  default curve (not on value blocks: their curve is what they are). A value change repaints only that control.
- **Goldens re-recorded (6):** device-automation (the Utility's Width shows its envelope at the playhead and the LEDs),
  device-meta-chain, device-meta-scope / -spectrogram / -spectrum (the face's own in/out jack dots are gone: the frame's
  sockets remain), instrument-rack (the macros as panel knobs on a panel plate).
- **Look at:** instrument-rack (macro labels are the panel system's small 7.5-unit labels now: GU.f6 covers minimum text
  size), device-meta-chain (the Wavetable leaf).
- **Try it:** `pqdaw`, add an Audio Effect Rack with a Saturator inside, wheel over Drive; right-click it → Show
  Automation; Map → macro 1 → click Drive.
- **To judge** (QUESTIONS Q?-GU.13-a): wheel and typed values in the panel window too; the generic leaf panel's look.

## 👁 EQ.4 The EQ's response and phase displays, the band strip · 2026-11-08
- **What changed:** the EQ's placeholder is now the `response` display (mint total curve with glow and fill on a teal
  grid, each band's own curve faint in its colour, numbered nodes, the analyser behind) and a `phase` strip under it
  (unwrapped phase, or group delay: click its PHASE chip). The band columns: a filter glyph + code (LP / HP / PK …) menu,
  Hz and Q boxes, a vertical gain slider; the selected band's column lights up. Two new theme tokens:
  `device.response` (#7DF0C6) and `device.responseGrid` (#4FD8B21C).
- **Goldens (new, 2x):** eq-default, eq-eight-bands (a 16-stage low cut, a Q 40 bell, a notch, a fake spectrum behind,
  the bell selected), eq-lr-mode (chain B translucent behind A), eq-phase-delay (group delay strip), eq-band-response
  (the same element on a lone EQ Band's panel).
- **Try it:** add an EQ to a track; double-click the curve to add a bell, drag nodes (Shift: fine), wheel = Q,
  Alt + wheel = stages, right-click a node, Mode → L/R and the L | R tabs.
- **To judge** (QUESTIONS Q?-EQ.4-a): the colours (mint / teal against the app's amber controls), the node size and
  numbers, the strip column look, the phase strip's height (40 units), the Stages box still reads "16.0" (EQ.3's number
  format).

## 👁 EQ.4b EQ review fixes · 2026-11-08
- **What changed:** the phase strip shows phase wrapped to ±180° by default (a fixed scale: a 16-stage cut no longer
  flattens it); a WRAP / UNWRAP chip beside PHASE / DELAY switches to unwrapped (auto-scaled). Strip boxes read
  "Q 0.71" and "×16" (Stages). A lone EQ Band's own panel (and a band drawn closed in the circuit) now has the response
  display with its analyser and the phase strip above its controls (240 × 228). The curves come from the app's own
  compile: after adding a band the curve stays as it was until the compile arrives (a few tens of ms), instead of a
  stall on the UI thread.
- **Goldens re-recorded (2x):** eq-default, eq-eight-bands, eq-lr-mode (wrapped phase strip, Q / Stages labels),
  eq-phase-delay (labels only: the strip is in delay), eq-band-response (the band's stock panel).
- **To judge:** "×16" vs "16 st"; "Q 40.00" (two decimals at any Q); the wrapped phase of a deep cut (many wrap
  lines at low frequencies); the band panel's size in the circuit (four of them inside an opened EQ).
- **Not confirmed:** the "no curve after opening and closing the circuit" bug did not reproduce here (see PROGRESS).

## 👁 EQ.4c wrap markers on the phase strip · 2026-11-08
- **What changed:** in wrapped phase (the default), each wrap now has a thin dotted vertical line in the curve's colour
  (faint) joining its end at one edge (±180°) to its continuation at the other, at the interpolated crossing; the
  selected band's faint curve gets fainter ones. Unwrapped and group-delay views have none.
- **Golden re-recorded:** eq-eight-bands (only the markers moved; the other eq-* scenes have no wrap in view).
- **To judge:** dot size / alpha (0.7 px, 1 on / 2 off, 40 % alpha); whether it reads as "continues here" and not as
  a grid line on a deep cut with many wraps.

## 👁 EQ.4d magnitude, phase and delay as three views; delay from 0 ms; the delay fold fixed · 2026-11-08
- **What changed:** the EQ (and lone EQ Band) display is a stack of three areas — MAG, PHASE, DELAY — each opened and
  closed by its title chip (a closed one is a thin bar with its chip; click anywhere on it to open). Defaults: magnitude
  and phase open, delay closed. The open areas share the display's height 3 : 1 : 1, so the panel itself never moves.
  The PHASE / DELAY toggle is gone; phase keeps WRAP / UNWRAP.
- **Delay:** 0 ms at the bottom, scaled up to the largest delay + a little headroom (1-2-5 ms steps, "ms" beside the top
  label). Real negative delay (a cut bell near its centre) is drawn honestly: the floor lifts into a shaded band, at most
  a quarter of the strip.
- **The fold:** the delay was the difference of neighbouring display points' phase; a 23-stage Q 5 allpass turns more
  than half a turn between points, so it aliased negative (−36 ms drawn for a 59.6 ms peak). Now every point is exact.
- **Goldens re-recorded:** eq-default, eq-eight-bands, eq-lr-mode, eq-band-response (the MAG chip, the DELAY bar, the
  magnitude area 17 units shorter), eq-phase-delay (now magnitude + delay open, phase closed). New: eq-all-views (all
  three open: the bug report's 23-stage allpass and a −12 dB cut).
- **To judge:** the 3 : 1 : 1 split (the magnitude area gets small with all three open in the band panel); the closed
  bar's look; the wrapped phase of the 23-stage allpass near 1.27 kHz is still a thicket of short segments and wrap
  markers (several turns per point: wrapped phase cannot show that at this resolution; unwrapped is correct).

## 👁 TX.detent the feel of detents; PA Amplitude ×1 at the centre · 2026-11-08
- **What:** a curve point can be a detent. Dragging a knob, slider, arc, number box or the VCA's dial onto one holds it
  for 12 px of travel when crossing (±6 px when the drag starts on it; the zone scales with the drag length: 4.5 … 9
  px), then it moves on with the held travel subtracted (no leap). Shift ignores detents; a wheel notch or arrow key
  across one lands on it. The curve editor draws a detent as a ring round the point and a notch on the floor;
  right-click an inner point → Detent toggles it.
- **Phase Accumulator:** Amplitude is ×1 at the centre of its arc (0 … 1 over the first half, 1 … 4 over the second,
  both straight), a detent; the default sits there. Pitch 0 c is a detent too.
- **Elsewhere:** VCA ×1 and ×−1; Utility Gain 0 dB, Balance and Mid/Side centre, Width 100 %; Saturator Drive and Output
  0 dB; LFO Offset 0; EQ Band Gain 0 dB; EQ Output 0 dB.
- **To judge:** whether 12 px is sticky enough (too sticky?) at 1× and on the small PA arc (150 px per range); whether the
  Amplitude's kink at ×1 (the upper half is 3× steeper) feels uneven.
- **Goldens re-recorded:** every view showing a Phase Accumulator (its Amplitude arc / knob now at the centre): 28.

## 👁 TX.group-oversample Oversample menus and the group inspector · 2026-11-08
- **What changed:** every group in the Device view has an inspector column on its left: OVERSAMPLE (1× / 2× · 3.6 smp /
  4× · 4.7 smp / 8× · 5.2 smp: the factor and its uncompensated latency); an instrument group keeps POLYPHONY above it.
  The EQ panel has "Oversample" under its Output knob (the knob is shorter: 64 px); the EQ Band panel has the menu
  right of Stages with its caption under it.
- **Goldens re-recorded:** eq-default, eq-eight-bands, eq-lr-mode, eq-phase-delay, eq-all-views, eq-band-response (the
  menus); device-chain, device-path-broken, device-automation, device-knob-curves, device-free-rack,
  device-free-rack-collapsed, device-group-panel, device-group-panel-elements, device-meta-chain, device-meta-envelope,
  device-meta-spectrum, device-wiring, audio-rack, instrument-rack (the inspector column on every group frame).
- **To judge:** whether a 96 px column on every plain group is worth it (Q?-TX.group-oversample-b), the latency text in
  the menu items, the band panel's caption under the menu.

## 👁 TX.mod-bands Modulated EQ bands move with their modulation · 2026-11-08
- **What changed:** a cable (an LFO, an envelope, anything) into a band's Frequency / Q / Gain no longer blanks the EQ
  display. The band's curve, the total and the band's node are drawn where the modulation has the control right now
  (the knob's live ring, polled at 30 Hz), so they move while it plays; stopped, they sit at the knob. The swept-range
  line stays, and a small faint ring marks the knob's own place while the node is displaced.
- **Goldens:** none changed (no golden has a modulated band).
- **To judge:** in the app with an LFO on a bell's Frequency: whether the motion reads well at 30 Hz, and whether the
  knob marker is useful or noise. Polyphonic modulation shows the ring's voice (the tap's newest).

## 👁 TX.cable-look Cables inside groups hang; the notes land on the Phase Accumulator's Frequency · 2026-11-08
- **What changed:** every wire between blocks of an opened group (instrument groups, opened modules, the Device view's
  capsules, In / Out terminals included) is a hanging cable like the rest; the only rigid traces left are routes, sends
  and mixer outputs. A closed group's miniature draws its wires as small curves. A cable into a closed module's main
  input whose signal inside is only added (an `add` atom) to one value control on its panel lands on that control: the
  notes (gold) into the Phase Accumulator now end on its Frequency arc. Unwired, the PA keeps its orbiting input port.
  The opened group's layout puts the In terminal level with that control, so the band's spine can sit lower.
- **Goldens re-recorded (32):** audio-rack, device-automation, device-chain, device-free-rack(-collapsed),
  device-group-panel, device-knob-curves, device-path-broken, device-wiring, instrument-rack, panel-embed,
  panel-window-closed/-edit/-inspector/-links/-open, project-cables(-far, -glow), project-circuit-device,
  project-meta-envelope/-faces/-wavetable, project-module-circuits, project-orbit-ports, project-patch-band/-group/
  -lane-edit/-nested/-overview/-panels, project-vca-panel.
- **To judge:** blocks inside an opened group keep their pins on their edges (no orbiting ports there yet); cables over
  the dense opened Wavetable Synth crossing faces; the very short In → Frequency cable when the PA sits right after In.

## 👁 TX.drag-grow A dragged block grows its band and capsule live · 2026-11-08
- **What changed:** dragging a block (a selection, an opened capsule, a mixer) in the project patch view now grows the
  space it is in every frame, as the drop will: a band's strip grows down (or shrinks back when the block that grew it
  moves up), the bands under it slide down with everything on them, a capsule's frame grows with its Out / In terminal
  and its band, an unplaced mixer follows its band's blocks right. Release lands exactly on what was shown; Esc puts it
  all back. Cables plugged into an opened capsule's edge now follow the capsule when it moves (they stayed behind).
- **Not previewed:** push-apart (an overlap at the drop still glides apart after the release); onto another band only
  that band grows (the band the block leaves closes up at the drop); routes / sends between a moved and an unmoved band
  are drawn as a Z while dragging (re-routed at the drop, as for the dragged block's own traces).
- **Goldens:** none changed.
- **To judge:** drag the free LFO in the group project down past Keys' bottom and back; a capsule member past the
  capsule's corner; whether the band jumping back when the pointer crosses into the next band reads clearly.

## 👁 TL.1 Track lanes in the circuit view · 2026-11-08
- **What changed:** the Notes / Audio window is gone; every band of the project patch view ends in its track's lane,
  inside the band, as wide as the widest band (all lanes share one x range), with one time ruler pinned along the top
  of the view. The time range IS the arrangement's: zoom / scroll in either view moves both (Ctrl+wheel, Shift+wheel
  over a lane or the ruler; the arrangement's Z / X / + / − after a click in a lane). A click on empty lane space puts
  the insert marker and (stopped) the start marker and playhead there — Space plays from it, in both views. Drag a
  lane's bottom edge to resize it; the ▼ in a band's title folds its circuit away (band menu: Fold All for an
  arrangement-like view). Cables from a track leave the lane's top edge: each at its own spot (drag its end along the
  edge; double-click: back under its block), a new one by dragging up from the edge; a MIDI lane's notes / Hz / gate /
  vel chips sit at the edge's left end. Group / return / master lanes are empty strips for now (automation: TL.2).
- **Goldens:** every project-patch / project-* scene, panel-window-*, panel-embed, instrument-rack (bands and lanes).
- **To judge:** the lanes' look inside the bands (colour frame, grid), the chips' place, the cable sag from the lane up
  into an instrument's left input, the ruler covering the canvas's top 40 px, whether lanes as wide as the whole
  project (returns and master on the far right) read well.

## 2026-11-09 · TL.2 · automation sub-lanes under the band lanes
- Look at: `project-patch-lane-edit` golden (Pad's volume sub-lane under its lane, the same envelope and selected point as
  over the clips), the new automation toggle after each band's fold triangle (lit while its sub-lanes show), the sub-lane
  label (parameter name on a dark pad at the left), `panel-window-*` goldens (the controls the scene presses now open
  their value blocks' sub-lanes).
- Try: press a knob / the mixer's pan in a band → its sub-lane opens under the lane (and in the arrangement); draw a
  point there, undo; drag a sub-lane's bottom edge; the master's toggle; fold a band (the sub-lanes stay).
- Known: every newly pressed control adds a lane (Q?-TL.2-a: a "follow" lane may read better); a band dragged by its title
  draws its sub-lanes empty until it lands; no auto-scroll to a sub-lane off screen.

## 2026-11-09 · TL.3 · the automation wire
- Look at: `project-patch-auto-wire` golden (new: Operator's envelope Attack handle pressed, a thin red lead with a soft
  bloom down to its "Envelope: Attack" sub-lane, a ring round the handle, a landing dot and tick on the lane's edge);
  `panel-window-*` goldens (the pressed Cutoff knob's lead down to its sub-lane, over the Drive / Mix knobs below it).
- Try: press a knob / a mixer's pan or fader in a band → the lead; drag the block, pan / zoom, fold the band, resize the
  sub-lane, drag the mixer's fader (the lead follows its cap); Esc, a press on empty canvas or on another block, hiding
  the sub-lanes or deleting the device → gone. Editing the envelope in the sub-lane keeps it.
- To judge: red = the envelope colour (`automation.line`); the lead's sag is the cable look's catenary at 75 % slack,
  eased to a straight drop as it turns vertical (a vertical catenary is a loop) — and the nearest point is nearly always
  straight below, so it is mostly a straight drop. Whether it should instead curve to the sub-lane's label at the left;
  whether crossing the blocks under the control is too busy. Closed group: anchored at the group panel's element showing
  the control, else at the group block's edge. Floating panel-window presses draw no lead (TL.2 does not open sub-lanes
  from there).

## 2026-11-09 · TL.6 · automated controls move by themselves in the band view
- Look at: play a project with automation in the project patch view — a lane on Keys' volume / pan / a send, on a
  closed module's knob (Saturator drive), on a value block, and on a meta face's control (open a module down to its
  Wavetable / Envelope face). Each control should turn with the envelope while playing and jump to it when the playhead
  is located while stopped; grabbing one overrides it (it stays where you put it until Re-enable Automation).
- Judge: whether the motion reads smoothly at 30 Hz; whether the band view should also carry the Device view's red /
  grey automation LED on these controls (not added: the sub-lane and TL.3's wire mark automation here).
## 2026-11-09 · TL.4 · lanes look like the arrangement, a scrub ruler per lane, Play from the click, the wire, 2× mixer
- Look at: `project-patch-lanes`, `project-patch-auto-wire`, `project-patch-lane-edit` goldens: each lane now has the
  arrangement's background (alternate-bar shading, dashed grid), a dark inset frame, its track's colour bar at its left,
  and a thin bar-number ruler along its top (under the cable tap edge); the red lead is thin, half transparent, bowed, and
  lands ON the envelope line beside the control; mixer faces are twice the size. App screenshots (process I launched):
  before C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\shots\p1.png (old lane), C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\shots\c12.png (the bug: a click into the clip at bar 2, Play starts at bar 6);
  after C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\shots\h_p2.png (lane + rulers), C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\shots\cmp2.png (arrangement row over the lane), C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\shots\w1.png (wire),
  C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\shots\f.png (click into the clip → Play from there; click while playing → next Play there).
- Try: click into a MIDI clip in a lane, Space / Play → plays from the click (both views); click while playing, Play;
  click / drag a lane's ruler; press a knob (lead to its sub-lane's line); S-drag a mixer face, S + double-click.
- To judge: ruler strip height (16 units; numbers hide below ~9 px); the frame / colour bar; mixer 2× makes bands taller
  (fits zoom out further). Mixer resize is view state like a block's (no undo step: Q?-TL.4-a).

## 2026-11-09 · TL.5 · one follow automation lane per track 👁
- What: pressing controls in a band (or a knob's Show Automation in the arrangement / Device view) re-points ONE follow
  lane per track instead of stacking a lane per press. A pin on each lane (arrangement lane header, left of + / −; in the
  band view at the start of the sub-lane's name): outlined = the follow lane, click to keep it; filled red = pinned,
  click to unpin. Pinned lanes stack above the follow lane. Also "Pin Lane" / "Unpin Lane" in the lane menus.
- Try: press knob A then knob B in a band (one lane, B); pin it; press A (B pinned + A below); unpin B.
- To judge: the pin glyph / its size (13 px); that a just-pinned lane shows no separate follow lane until the next press
  (Q?-TL.5-a). Goldens moved: lane headers gained the pin; panel-window-* now show one sub-lane where two were stacked.

## 2026-11-09 · PF.2 · far-zoom stand-in for tiny group panels
- What: zoomed out over a whole big project (panels under 6 px across), a group panel is drawn as its plate, its
  elements' static layers and one swatch per element of its live layer's mean colour (knob arcs, labels averaged),
  instead of every live primitive (64 tracks: 9 ms → under 1 ms a frame). No golden moved.
- Look at (8× nearest-neighbour crops of the fitted 64-track project): before
  C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\wide0_z.png,
  after C:\Users\Luke\AppData\Local\Temp\claude\C--Users-Luke-Desktop-programming-pqdaw\49ea863e-4f0e-4ff8-ae23-6093af5e19d4\scratchpad\wideS_z.png.
- Judge: the speckle of a 4-px panel becomes flat tone patches of the same average colour; whether 6 px is the right
  threshold (above it the panel is drawn in full; at ~8 px its symbols are still readable, so it stays).

## 2026-11-10 · T6.4 · MIDI input, computer MIDI keyboard 👁
- What: MIDI controllers (RtMidi, WinMM) play armed MIDI tracks live, in each track's tuning (Keys) or as raw Hz (Hz);
  `M` turns the computer keyboard on (A W S E D … ; = degrees 0 … 16, Z / X equave, C / V velocity). Preferences → MIDI
  lists the ports (Track switch, bend range). The mixer view's MIDI strips gained MIDI From / channel / Keys-Hz /
  Monitor choosers. Goldens moved: `mixer-view` (the input section), `audio-prefs`, `audio-prefs-wasapi`,
  `library-prefs` (the MIDI tab label); new `midi-prefs`.
- Try with a real controller: plug it in (or start pqdaw with it connected), check Preferences → MIDI shows it with
  Track on; arm a MIDI track (a 31-EDO track, then a MOS track whose generator is automated while you hold a key: the
  held note glides with the tuning in Keys, stays put in Hz); play fast runs (timing should feel like Live: constant,
  about one buffer of latency, no flamming between notes); pitch wheel (±2 st default; try ±12 in the prefs); sustain
  pedal; unplug the controller while holding keys (notes must stop); set a track's MIDI From to the controller only and a
  channel. Computer keyboard: `M`, hold A then press X and release A (A's note ends), C / V velocity, `M` again while
  holding keys (all stop); typing in the browser search while M is on types letters.
- To judge: the strip's four new rows (they shorten the fader); "Mon Auto" wording; whether new ports should default to
  on (Q?-T6.4-a 3); real-device timing jitter (WinMM's callback jitter is what remains; QPC stamps + a constant period).

## 2026-11-10 · T6.6 · Metronome, count-in, Track Delay (👁)
- Control bar: a metronome switch (drawn metronome icon) and a ▾ beside the signature; the menu holds Count-In
  None / 1 / 2 / 4 Bars, Level −18 / −12 / −6 / 0 dB and Play on Cue Output. Record is enabled: count-in then play
  (nothing is captured until T6.7); lit while counting in, the position reads "-1. 3. 1". Hover the CPU meter for the PDC
  total. Check: the icon reads as a metronome at 1x; the ▾ is small.
- Mixer view strips (not the master): a Track Delay box ("0.0 ms") and a "Lat 0.0 ms" readout under the tuning chip.
- 86 goldens re-recorded: every full-window scene moved only in the control bar (y 26–46), plus mixer-view (the strips'
  two new rows).

## 2026-11-10 · T6.8 · Warp UI, tempo detection, auto-warp 👁
- What: the audio Clip View's Warp chooser lists all seven modes (Off, Re-Pitch, Beats, Tones, Texture, Complex,
  Complex Pro) with each mode's settings under Loop (Beats: Preserve / Loop Mode / Envelope; Tones: Grain Size;
  Texture: Grain Size / Flux; Complex Pro: Formants / Envelope), :2 / *2 under BPM. A warped clip is drawn in its own
  beats (the waveform stretched between warp markers, a beat grid), with a strip of yellow warp markers under the ruler
  and faint lines at the sample's transients. Preferences → Warp: Auto-Warp Long Samples (off) and Default Warp Mode
  (Beats). The arrangement's clip badge names the mode ("Beats 120", "Pro 96", …) instead of "RP" for every warped mode.
  Goldens: new `audio-clip-warp-beats`, `audio-clip-warp-markers`; moved `clip-view-audio` (strip, grid, :2 / *2 row),
  `audio-prefs`, `audio-prefs-wasapi`, `library-prefs`, `midi-prefs` (the Warp tab label).
- Try: drop a drum loop, set Warp to Beats; double-click the waveform near a hit (the marker snaps onto the transient
  within ~5 px), drag a marker left / right (the audio between its neighbours stretches; 1/16 snap, Shift free), Ctrl-drag
  a marker (the audio slides under it), click + Delete or double-click a marker to remove it, Esc mid-drag; right-click →
  Warp From Here, Warp as N-Bar Loop. Turn Auto-Warp on and drop a loop longer than 8 s (it should come in warped at
  its tempo; one Ctrl+Z takes the drop back). Switch modes on a vocal (Complex Pro, change Formants while transposed).
- To judge: **marker drag feel** — the view's axis is frozen while you drag (it re-fits on release, so the view can jump
  when the sample's ends move), the 1/16 snap of content time, whether the snap should rather pull to transients as
  Live's does; the yellow pin size (9 px); the mode rows' order and labels; the transient lines' faintness; the
  extrapolation before the first / after the last marker (the nearest segment's slope: the sample's start can land
  before the clip's start, as in `audio-clip-warp-markers`) — Live instead pins the sample's start; say if you want
  that. Tempo detection was checked on synthetic loops only; please try real loops and report octave errors (:2 / *2
  fix one).

## 2026-11-10 · TU.1 · Tuning menu: live retune, temperament search, DAW colours (👁)
- What: the MOS wheel (tuning chip, Wheel… in the Tunings panel, Ctrl+Shift+W) now applies every change as you make it:
  drag the generator in the chart, the hardness slider or a MODMOS dot and the notes that are sounding retune while
  you drag (one Ctrl+Z per drag; Esc mid-drag puts it back). The footer is **Revert** (the tuning it had when you opened
  it) and **Done**; the Temperament dropdown is gone — type a name ("meantone", "porc", "magic") in the
  "Temperament…" field and press Enter (several matches open a short list). The Tunings panel's EDO **Steps** box
  retunes at each step of a drag (not on release), and the clip box's Generator box is live too. Colours: region bands
  and temperament bars use Live's muted clip colours, the selected band is outlined in the amber accent, the marker /
  pill / tonic are amber, the circle's L / s slices use the piano roll's key colours (so the wheel and the roll's
  gutter match), and the hardness slider looks like the other sliders.
- Try: put a long note (or hold a MIDI / computer-keyboard key on an armed track) on a track following a MOS main
  tuning, press Play, open its wheel and drag the generator across the chart; drag the Generator box in the Tunings
  panel; drag an EDO card's Steps box from 12 upward while a chord sounds; automate the generator and drag it while it
  plays (the drag takes over, Re-Enable Automation brings the lane back).
- To judge: whether Revert / Done reads right (Esc now closes and keeps, it no longer discards); the step-slice
  contrast in the circle (L and s are the roll's key colours at 25 % — s is only a little darker on soft scales); the
  muted band colours; the search field's place in the header. Clip-chip edits still make that clip's tuning private
  (Q?-TU.1-a); a MOS *shape* change on a main tuning can sound a short wrong pitch until the recompile lands.
- Goldens moved (meant to): mos-chart-default, mos-chart-zoomed, mos-circle-5L2s, mos-circle-modmos,
  mos-wheel-popover, mos-wheel-popover-1.5x.

## 2026-11-10 · T6.7 · Recording (👁 + a hand check)
- **Real ASIO multi-input** (cannot be tested here): with an ASIO interface, Preferences → Audio inputs ≥ 2; add audio
  tracks, mixer view → "Audio From" = In 1, In 2 (or In 1/2), arm them. Stopped: the inputs are heard (Monitor Auto).
  Record (F9) with a click track or a hand clap against the metronome: the recorded clap should sit on the beat (the
  record latency = the driver's reported in + out latency + PDC; a driver that misreports shows a constant offset).
  Loop 2 bars, record 3 passes: 3 take lanes, the last in the main lane, files under <project>/samples/recorded.
- Arrangement while recording: the armed tracks show a red-tinted region growing with the playhead, a waveform for
  audio, note bars for MIDI; at Stop it is replaced by the committed clips (one Ctrl+Z removes the whole take).
- Audio tracks now have the arm button in their headers and strips (8 goldens re-recorded for that column only:
  arrangement-audio, clip-view-audio, browser-panel, browser-search, browser-hotswap, device-meta-scope,
  device-meta-spectrogram, device-meta-spectrum). Mixer view: an audio strip shows "Audio From" and "Monitor".
- To judge: the overlay's tint / waveform contrast; whether the Record button should blink while recording (it is lit).

## 2026-11-10 · T6.10 · Take lanes and comping 👁
- Loop-record a few passes on an audio or MIDI track (or open a project with takes): each pass is a take lane under the
  track, with a header (name, speaker, ×). The ▼ in the track's title bar folds them away.
- Drag across a take: that range replaces the main lane there (short crossfades on audio); the parts of each take the
  main lane uses stay bright, the rest is veiled. Click a take to swap it in for the whole main-lane clip under the click.
- After a comp or a click, `Up` / `Down` pull the same range from the take above / below; `Esc` drops that selection.
  Each step is one Ctrl+Z.
- The speaker auditions a take in place of the main lane (blue, main lane grey) — check it switches instantly while
  playing, with no glitch or recompile pause. × deletes a take lane.
- Goldens: `arrangement-takes`, `arrangement-comp` (tests/views/golden). Does the veil read clearly as "not used"?

## 2026-11-10 · T6.7b · Recording leftovers (hand check)
- WASAPI input (real hardware only; the tests use a fake device and a loopback capture): Preferences → Audio → WASAPI
  shared, pick an Audio Input Device (e.g. the interface's "Analogue 1 + 2"), set an audio track's input to In 1 and
  arm it: the status line shows the stream with 1 input; record a click played out of the speakers into a mic (or a
  cable output → input) against the metronome — the recorded click should sit on the beat within ~1 ms. If it is
  consistently early / late, Preferences → Record → Record Latency Offset corrects it (positive = earlier).
- Inputs by use: with ASIO, set a track's input to In 3 → the driver reopens once (a short gap) with 3 inputs; arming /
  Monitor do not reopen; changing inputs while recording reopens only after Stop.
- Untitled project with a recording → File → New → "Don't save": `%LOCALAPPDATA%\pqdaw\Unsaved\<pid-time>` is gone.

## 2026-11-10 · T6.11 · M6 review: hand checks only you can do (docs/reviews/M6.md)
- **ASIO multi-input recording** (your interface, buffer 64): arm 4+ tracks on different inputs, record 2 minutes with a click into one input looped back from an output. Check that each take lines up with the metronome (zoom to samples; Preferences → Record offset should only need a small trim), that a punch region records exactly between the markers, and that loop recording gives one take lane per pass with no gap at the wrap (with punch = loop region the reviewer measured `latency` frames missing per pass, M6).
- **Save while recording** (C1, do it on a throwaway project): new untitled project, record, press Ctrl+S during the take, stop, then New and Quit. Reopen the saved project: today the take is missing. Confirms the fix later.
- **Real MIDI controller**: Keys and Hz modes on a 31-EDO track; play, bend, Capture MIDI (Ctrl+Shift+C). Then unplug the controller while holding the pitch wheel off-centre, plug it back in (or another device) and play: today the first notes keep the old bend (L1). Check no stuck notes after unplugging mid-chord.
- **WASAPI microphone on a different device than the output**, 10+ minutes of continuous recording: listen for a jump or a short silence at some point (clock drift, M7).
- **Complex clips at 96 kHz** (or a Complex clip transposed −12 st) at buffer 64: listen for clicks / crackle and watch the CPU meter (C2).

## 2026-11-10 · T6.x-fix-ui (M6 review UI fixes) — please look at
- **MOS wheel** (Ctrl+Shift+W, or a clip's tuning chip): it never covers the control bar any more, also when dragged up. A MODMOS (raise a degree with the dot) reads "L s L L s M s" under the mode buttons and in the centre, the slices say the same; the footer's "Mode 3" matches the header. L / s slices are a little more apart in opacity.
- **Capture MIDI button**: new glyph (an arrow turning back over three notes). Does it read as "get back what I played", and is it distinct enough from Loop?
- **Audio Clip View**: "0 st" / "0 ¢", "Reverse" / "Loop" switches without row labels, Complex Pro's Envelope in "bins", a dark clip-colour tint behind a clip-coloured waveform (outside the played part veiled), bar numbers (warped) / seconds (Off) at the top of the waveform. The Info View column on the left now shows a hint when nothing is hovered.
- **Take lanes**: audition a take — the main lane stays in its colour, dimmed (no longer the missing-sample grey); take names brighter; the comp veil a little stronger.
- **Mixer** (Ctrl+Alt+M): sends, pan and volume line up across track, group, return and master strips; "In: Keys"; "Delay" in the delay field; the latency row appears only when some track has latency.
- **Crash recovery**: record into an untitled project, kill pqdaw in Task Manager, start it again: a "Recordings from an earlier session" box offers Open as Project / Show in Explorer / Discard / Later. Nothing is deleted unless you choose Discard.
- **Tuning, by ear**: hold a note on a 5L 2s main tuning and click another MOS size in the wheel (e.g. 2L 3s): the note should go straight from the old pitch to the new one, no odd pitch in between (L4). A held note played in Hz input mode keeps its pitch while you drag the Generator (L3).
- **WASAPI capture from a second device (T6.x-fix-ui-b, M7)**: WASAPI output on one device (e.g. laptop speakers), input on another (a USB mic); record a steady tone or a metronome into an armed track for 10+ minutes. The take should have no jumps or silent gaps anywhere, and its clicks should stay lined up with the grid from start to end (within ~1 ms). Same-device input/output should behave exactly as before.

## 2026-11-10 · KB.1 · The computer keyboard plays the tuning's layout, takes its keys first, has a button 👁
- **Button**: top right of the control bar, a small piano icon (lit while on, same as `M`); beside it `E+1 V100` while
  on; hover: the layout ("Piano (12 degrees)" / "1Row (22 degrees)"); right-click or ▾: 1Row / Continuous, Equave,
  Velocity.
- **Keys first**: open the patch view or a circuit, click its canvas, press `M`, then `F` / `S` / `P`: notes, no fit.
- **Layouts**: select a 12-EDO MIDI track: A S D F … = white keys, W E T Y U O P black (as the piano roll's rows). Select
  a 22-EDO or a MOS track: home row = degrees from A, Z row an equave down, Q row up, number row two up; Page Up / Down
  shift the equave, Home / End the velocity. Try Continuous from the menu.
- **Arm on select**: with nothing armed, clicking a MIDI track lights its arm button and `M` + keys play it; arming a
  track by hand stops it.

## 2026-11-10 · TU.2 · MOS circle: the explorer's colours back, smooth colour morphing, notes light up 👁
- **Colours**: open the MOS wheel (Ctrl+Shift+W or a clip's tuning chip) on a 5L 2s: the slices, slider, tonic, JI
  ticks and arrows are the mos-explorer's again (region colour for L, s toward its complement as it hardens).
- **Morphing**: drag the hardness slider or the chart's generator, or click ◀ gen ▶: the slice colours glide to the new
  ones (about a quarter second) instead of snapping, and stop moving once they arrive.
- **Notes light up**: with the wheel open on a clip, press Play: each note of that clip (and of any clip playing in the
  same tuning) lights its degree while it sounds — spoke and dot glow and the dot grows — then fades over ~1.5 s after
  it ends. The colour follows the note's frequency like the Phase Accumulator's dots (low = red/violet, ~440 Hz blue,
  high = green/yellow). Same with the computer keyboard (`M`, on the track whose clip the wheel edits), clicking notes
  in the piano roll, and clicking the tonic. Does it read as clean as the explorer? Brightness / halo size OK?
- Not lit: MIDI keys from a hardware controller (no UI-side feed of them exists yet).

## 2026-11-10 · TL.7 · The mixer at the band's right edge, lane cables from the left end, tighter cables 👁
- **Empty track**: add an audio track in the circuit view: one long cable from the lane's left end up to the mixer at
  the right end, nearly straight. Hover it and press Z (or Shift-drag a block onto it, or Tab): the effect lands between.
- **Mixers**: every unplaced mixer sits at the lanes' right end, its input level with the band's blocks; drag one and it
  stays where you put it. Routes from the mixers now run down the right edge; a group's / return's Σ stays where its
  chain starts (so a member's route comes back left to it) — say if you'd rather the group / return chains moved too.
- **MIDI lanes**: the notes / Hz / gate / vel cables leave just right of the port chips, side by side.
- **Tension**: short cables droop as before; long ones (LFO across bands, the empty-track cable) are almost straight with
  a shallow hang (≈ 40 units at most). Check device-view cables still look right.

## 2026-11-10 · TX.group-resize · S-drag shrinks / grows an opened group and everything in it 👁
- Open a group (or an instrument group) in the circuit view, hold S over its frame (not on a block inside): ⤡ and
  "Resize group" in the info. Drag up-left: the frame, its blocks, their spacing, faces, panels and cables shrink
  together; a nested group inside scales too (composed with its own size). Shift steps 25 %; Esc mid-drag restores;
  S + double-click (or Reset Size) gives it its own size. Not an undo step (saved with the project, like block sizes).
- The same stored size is the group's block / panel size when closed (Q?-TX.group-resize-a): close a shrunk group and it
  stays small — say if the open and closed sizes should be separate.

## 2026-11-10 · TU.3 · Tunings are shared project objects 👁
- **Linked edits**: two tracks on the same tuning (or both inheriting the default): open the MOS wheel from one track's
  or clip's chip and change it — the other track retunes too. The wheel title says which tuning you edit
  ("Clip “Riff” · Tuning B").
- **Picking**: right-click any tuning chip (clip box, track header, mixer strip, control bar): Inherit (it names what
  it inherits), every project tuning with its colour dot and summary, **New Tuning** (a copy of the current one as
  "Tuning C", assigned there — the way to give one clip / track its own tuning), then MOS Wheel… and the library items.
- **Project default**: right-click a card in the Tunings panel → Set as Project Default (the card then reads
  "Default"), or the control bar chip's Project Default submenu (with no track selected its list sets it directly).
- Chips now always show a colour dot; a name that does not say what the tuning is gets its short form ("Tuning B ·
  5L 2s"). Is the right-click menu discoverable enough, or should a left click open it (and the wheel move to an item)?

## 2026-11-10 · AR.1 · Automation recording for every automatable parameter 👁
- **Automation Arm**: a new button right of Record in the control bar (an envelope icon, lit red = on; on by default,
  saved with the project). Hover it for the info text.
- **Try**: arm a MIDI track, press Record, play a few notes and meanwhile drag the Tunings panel's Generator (or the MOS
  wheel's chart, a device knob, a mixer fader / pan / send, a macro, a cable amount). Release, then Stop. The parameter
  now has an automation lane holding what you did (a tuning's lane lands on the selected track), and the knob / generator
  moves by itself when you play it back. Ctrl+Z once removes the take and the automation together.
- **Touch**: while you hold a control over existing automation you hear your hand; on release the lane plays again (its
  old shape resumes after the point you let go). A single click / typed value latches until the lane's next point.
- **Arm off**: the same pass records only the notes. Not recording: edits behave as before (they override the lane).
- Known limits: the recorded automation appears in the lane at Stop, not live while recording (with loop recording the
  next pass still plays the old automation; the knob's static value is its own undo step before "Record").
## 2026-11-11 · TU.2b · MOS wheel follow-ups
- **Region chart colours**: the bands and temperament ranges are the mos-explorer's colours again (TU.1's muted clip
  palette reverted, as TU.2 did for the circle), and the chart's surfaces (`mosChart.*`: EDO labels, marker, band
  text) are back to their pre-TU.1 values. The circle's L slice is its region's band colour in the chart (collapsed
  when hard, moving to the equalized colour toward L = s).
- **MIDI keyboard lights the circle**: a hardware MIDI note on a listening (armed / auto-armed / Monitor In) track
  whose live clip plays in the wheel's tuning lights its degree in its frequency colour, as the computer keyboard
  does. Try: open the wheel on a clip, play your controller.
- **Default tuning name**: a new project's tuning is "Tuning A"; New Tuning names the next free letter (Tuning B, C, …).
  By TU.3's chip rule the control bar reads "Tuning A · 12" and the narrow track-header / mixer chips only "12" (they
  used to read "12-EDO"): is "12" too terse there? (Q?-TU.2b-a)
## 2026-11-12 · DT.1 · Delay Tap
- **The module**: node menu / browser → Meta Modules → Delay Tap. One input, one output, the input delayed (0 … 5 s),
  nothing else. For echoes wire its output back into its input through a VCA (0.5 decays by half per repeat).
- **The face**: a slider (500 ms in the middle, 5 s at the end) with the note values marked above it at the tempo
  (1/32 … 1/1 labelled; dotted and triplet values as short ticks); the time below. Drag near a marking: it sticks (the
  zones shrink where markings crowd, so you can stop between them); Shift drags finely without sticking; the magnet
  button (right) turns sticking off. The ms / ♪ switch picks sync: the same slider then steps through the note values
  (the readout says "1/8.  375 ms"), following the tempo. Both lanes and the switch are automatable; changes glide
  (20 ms), no clicks. Is the magnet glyph readable, and is the sticking strength right? (Q242 5)

## 2026-11-12 · DT.3 · Delay Tap face: move, stretch, fraction names, more markings 👁
Goldens: `tests/views/golden/module-delay-tap-panel.png`, `-sync.png` (re-recorded), `-stretched.png` (new, 640 wide).
- **Move**: press-drag anywhere on the face except the slider's groove and the two buttons moves the module (the
  slider used to take the whole face). Plain panel sliders likewise take only their groove now (their label and readout
  move the block, as a knob's already did).
- **Stretch**: hover the module's left or right edge (↔ cursor) and drag: it widens (height stays), the slider fills it,
  the buttons stay at its right end. One undo step; Esc while dragging puts it back. Any panel face can opt in.
- **Names**: every marking and the sync readout is a whole-note fraction: 1/12 (was 1/8T), 3/16 (was 1/8.), 1/6, 3/8 …
- **Markings**: by simplicity and screen room: powers of two, then dotted / triplets, then fives, sevens, other
  numerators. At the default size you see the straight, dotted and triplet ticks; stretch it or zoom the circuit in and
  1/5, 1/7, 2/7, 3/7, 5/16 … appear and get labels. Gravity only pulls to markings you can see.
- Look at: is the default size's tick density right (a few close triplets near 0 are hidden)? Is 2/1 labelled at the
  right end too busy? Is the left-edge drag pleasant (the right edge stays put)? (Q243)

## 2026-11-12 · NZ.1 · the Noise module (task/NZ.1-noise)
- Look at: tests/views/golden/module-noise-panel.png (default: Rate at its top = plain white noise) and
  module-noise-panel-sync-trace.png (Sync clock: the note-value menu replaces the Rate knob; Colour −3 = the pink slope
  line; a random-walk trace with two voices' dots).
- Try: Add Free Device → Noise, wire its Out to a mixer: white noise. Turn Rate down (a stepped random value), Smooth
  up (it glides), Colour to −6 (brown: at a slow rate a drifting walk). Clock Sync steps on the song's 1/16 grid;
  Note draws per note-on (inside an instrument group). Wire a clock into its In: it steps on the clock's rising edges.
- Judge: the panel's density (eight knobs, four chip rows) and the chip labels (Rate/Sync/Note, Uniform/Gauss,
  Play/Free/Note, Voice/Shared); whether Rate's and Density's tops should read "every sample" / "continuous" instead
  of 48.0 kHz / 100.0 kHz; QUESTIONS Q244 (the fold flattens blue / violet noise's low end).


## 2026-11-12 · DT.4 · Delay Tap: repitch, the beat in the readout, samples, the micro bar 👁
- Look at: goldens tests/views/golden/module-delay-tap-panel / -sync / -stretched (re-recorded: two new buttons left of
  ms / ♪ — a magnifier and the Glide toggle; the readout "500 ms | 1/4"), -micro (the bar open at 48 samples), -crossfade.
- Try: snap the knob from 1/16 to 1/4 with a sound playing: a tape-like bend down and back (0.75 s), no click; click the
  bend glyph (→ ✕) for the old crossfade. Drag to a marking: the readout says "… ms | 1/x". Below 10 ms it reads samples.
  The magnifier opens the 1 … 256-sample bar (the block grows); drag it, or click the number and type a count + Enter.
- Judge: the glide law (two octaves at most, 30 ms … 1 s; Q?-DT.4-a) — too slow / too wild?; the readout shrinking to fit
  ("3.00 ms | 144 smp" gets small at the default width); the micro bar's 1 … 256 range; the two glyphs.

## 2026-11-13 · AS.2 · crash recovery at start 👁
- Try: open (or start) a project, edit, wait ~10 s (the autosave), kill pqdaw in Task Manager, start it again: a popover
  "pqdaw did not close properly. <name>, autosaved hh:mm" [Recover] [Show in Explorer] [Discard] [Later]. Recover: the
  edit is back, the title shows unsaved, undo history empty. Untitled with a recording: the takes come back too (a take
  recorded after the last autosave lands on a "Recovered" track). Saved project: offered only if you did not save it
  after the autosave.
- Judge: the wording (title, "autosaved 14:03", the date shown when not today); whether Recover should also be offered
  for an older autosave (Q?-AS.2-a); the button widths.

## 2026-11-13 · WI.2 · a wire the compiler refuses is cut and drawn red (task/WI.2-cut-wires)
- Try: on a MIDI track add a Delay Fade block (free), cable the Utility's (or the instrument's) Out into its `fade`; and
  on another track append an `and` block to the path. Both tracks keep playing what still works (before: the whole
  track went silent and the status line showed a compile error).
- Look at: the two cables dashed in the error red in the Device view and the project patch (a cut chain link's joint
  red too); hover one: "(not played: rate audio exceeds the declared bound param of input 'fade' …)"; the status line's
  "A wire is not played: … The rest plays."
- Judge: the red (theme `code.error`) against the mint / blue cables; whether the message wording is readable enough
  (it is the compiler's: "(atom delay_fade, #0)" is an internal name); whether a cut chain link should say more (what
  follows it on the path is not heard).

## 2026-11-13 · EX.2 · the Export Audio window (task/EX.2-export-dialog)
- Try: Ctrl+Shift+R (or File > Export Audio…) on a project with clips. Export the master as Song, 24-bit; then All
  Individual Tracks with Include Return and Master Effects; then select two tracks and a bar range in the arrangement
  and export Selected Tracks over Time Selection. Press Cancel during a long export; close the window during one (the
  status line reports the end); reopen it (the choices are remembered, the last result is shown).
- Look at: the rows (same widgets and spacing as Preferences), the range readout ("Start 1. 1. 1 · Length 17. 0. 0 +
  tail"), Dither greyed for 32-bit float, Include Return and Master Effects greyed for the master, the progress bar
  and Cancel in place of Export, the done line ("Exported 7 files to …"). Golden `export-audio`.
- Judge: whether the default folder (the project's folder, else the User Library) is right; whether closing the window
  should cancel the export instead of letting it finish (Q?-EX.2-a); the window's height (some empty space above the
  footer); the readout wording.

## 2026-11-13 · FZ.3 · the freeze UI (task/FZ.3-freeze-ui)
- Try: right-click a MIDI track's title (or a clip of it) → Freeze Track; watch the header's thin progress bar fill
  and the snowflake badge; then try to drag one of its clips, turn a knob in its Device view, edit a device lane: nothing
  moves and the status line says "Frozen: unfreeze to edit" with an [Unfreeze] button — click it. Freeze a group (its
  tracks freeze), an armed track (it disarms; the arm button turns into an empty ring), Ctrl+Z.
- Look at: the icy veil and frost line over the frozen clips; the badge (red when the render failed: hover the header for
  the error); the Device view's veil — greyed blocks with a snowflake, blocks still running (their output is cabled to
  another track) only frosted with a "running" pill; the free rack's veil caption. Goldens `tracks-frozen`,
  `device-frozen`.
- Judge: the strength of the clip tint (theme `track.frozen`, #9BDDF5, veil alpha 104/255) and of the progress bar;
  whether the piano roll / take lanes / circuit band of a frozen track should be veiled too (Q?-FZ.3-a: today they
  only refuse); whether Freeze should disarm.

## 2026-11-13 · DY.2 · the sidechain source picker (task/DY.2-sidechain)
- Try: a group's panel editor binding menu offers "Input" for a group inside and "Input <name>" for a block; bound,
  the element is a `cablesource` (a menu with a jack glyph). Click it: None, then "<track>: Pre FX" / "Post FX" for
  every other track (track-coloured dots). Pick one: the cable appears in the project patch view (solid, an audio
  cable); draw one by hand into the same input: the picker names it ("Kick: Pre FX", or "Kick: <block>", "+1" with
  two). DY.4's Compressor uses it for its Sidechain section.
- Look at: the jack dot lit in the source track's colour, the text in the value colour, "None" in ink.
- Judge: whether Pre FX on a MIDI track as the instrument's output and None switching the On block off are right
  (Q?-DY.2-a); whether the master and group tracks should be offered (a group holding this track makes a loop: it
  plays, delayed a sample).
## 2026-11-13 · FZ.4 · Flatten, Bounce to New Track, consolidate audio (task/FZ.4-flatten-bounce)
- Try: freeze a MIDI track, wait for its render (the badge stops filling), right-click → Flatten: the status line counts
  "Flatten: rendering… n%" (with Cancel), then the track turns into an audio track with clips named after it (one per
  stretch of sound; long silences stay empty) — play it against Ctrl+Z (frozen again) — and `samples/frozen/<name>.wav`
  appears in the project folder. Right-click a track → Bounce to New Track (with and without a time selection): an audio
  track "<name> Bounce" appears below, same colour and mixer, and the source greys out (deactivated). Drag a range over
  audio clips (with gains, fades, a crossfade) and press Ctrl+J: after the render they become one clip. Ctrl+Z each.
  Edit the track while a long bounce renders: the result is dropped ("the track changed while it rendered").
- Look at: the menu entries' enabling (Flatten greyed while rendering or unfrozen); the status line's progress and
  Cancel; clip names / colours of the new clips; the new track's place.
- Judge: whether the bounced track should copy the mixer (Q?-FZ.4-a: it does, so the song sounds the same); the 2 ms
  fade-in a flattened clip gets when the track sounds at the very start of the song; whether consolidated audio should
  be warped (it is warp Off: exact, but it no longer follows a tempo change); whether a track's kept-live blocks
  (cabled to another track) should survive Flatten (today they go, with their cables).

## 2026-11-13 · DY.3 · the transfer curve display and the reduction meter (task/DY.3-transfer)
- Try: in a group's panel editor, add a `transfer` element and bind it to a group's Input (a Saturator curve group,
  e.g. "Hard Curve"): it draws that group's curve in dB (x = input, y = output, −60 … +6) with the 1:1 diagonal
  dashed; while audio plays a dot sits on the curve at the live peak level. A group with a z1 / filter inside shows
  "no static curve". Style `units: db` + `output: reduction` turns a gain computer (In = level dB, Out = reduction dB)
  into its compression curve — what DY.4's Compressor will show. A `meter` with `mode: reduction` (range 12 / 24 / 48)
  draws a reduction signal down from the top.
- Look at: goldens `transfer-saturator` (Hard Curve, dot at −6 dB) and `transfer-reduction` (−24 dB threshold, 4:1,
  dot at −12 dB, the meter at 9 / 6 dB of 24).
- Judge: the curve colour (theme `device.curve`, the display's existing curve token) and the dot (ink with a curve
  ring); whether the rules (every 6 dB) are too dense at 120 units; whether the reduction meter should be one bar for
  a linked (mono) reduction.

## 2026-11-13 · DY.4 · the Compressor module (task/DY.4-compressor)
- Try: add Compressor (node menu / browser Meta Modules, `module:compressor`) after an instrument or a drum loop. Its
  defaults compress (−20 dB, 4:1, knee 6 dB, 2 ms / 50 ms): watch the reduction meter and the dot riding the curve.
  Drag Threshold / Ratio / Knee (the curve follows), switch Mode Peak / RMS / Expand, Envelope Log / Lin, Auto,
  Lookahead 0 / 1 / 10 ms (the track's latency changes; a click is a recompile). Sidechain: pick another track's
  "Pre FX" / "Post FX" in the menu (On switches itself on; None switches it off), set Mix, try EQ (Low Cut, its
  frequency), Listen to hear what the detector hears. Drag a cable from the GR jack (under the meter) onto a control.
- Look at: golden `compressor-panel` (the curve at −20 dB 4:1 knee 6, the meter, the jack, seven knobs, Auto, the three
  chip rows, the sidechain section on its darker backdrop with the source menu at None).
- Judge: the layout (520 × 182) and the sidechain backdrop; Expand's law (Q?-DY.4-a: slope = ratio below the threshold,
  capped at 70 dB); whether EQ On should be the band group's power switch instead (Q?-DY.4-b); the defaults (it
  compresses when inserted, unlike Live's 0 dB threshold); the Auto release law (max of rel/4 and rel·4 − 3 dB).

## 2026-11-13 · MF.2 · MIDI file import (task/MF.2-midi-import)
- Try: drag a .mid from Explorer (or the browser) onto a MIDI track in the arrangement or a band lane in the project
  patch view: its first track lands there at the snapped tick, every other MTrk with notes becomes a new MIDI track
  after it (named from the file's track names, else the file name), one clip each, ending on a bar line. Drop it into
  an empty project: the file's tempo and time signatures replace the project's. Drop a .mid together with a .wav: both
  land, one Ctrl+Z removes both. Double-click / Enter a .mid in the browser: imported onto the selected track.
- Look at: the status line ("Imported song.mid: 3 tracks, 412 notes; tempo and time signatures set; dropped 37
  controller changes, 2 mid-note pitch bends"); a microtonal file (MTS or bends) onto a Keys track in its EDO: degree
  notes, the piano roll shows them on the scale rows; onto an Hz track: Cents notes.
- Judge: whether new tracks should take the file's channel / program as a hint (they get the default instrument); no
  ghost clips while a .mid hovers (only the copy cursor); whether a format-0 file with many channels should split.

## 2026-11-13 · MF.3 · MIDI file export (task/MF.3-midi-export)
- Try: right-click a MIDI clip (or several selected) → Export MIDI → MPE… / 12edo… / Degrees…, save, and open the file
  in another DAW or an MPE synth (MPE: lower zone, ±48 bends); drop it back into pqdaw (MF.2) onto a track in the same
  tuning: Degrees gives the same degrees, MPE the same pitches within 0.3 ¢. Drag a MIDI clip out of the window onto
  the desktop: "<clip>.mid" in the mode last chosen in the menu (default MPE).
- Look at: the status line ("Exported 24 notes (MPE), 2 voices over 15 ended early to …"); a looped clip exports every
  pass; a tempo ramp arrives as sixteenth-note tempo steps; the menu checks the last mode.
- Judge: the submenu with the mode as items vs a dialog with a mode chip (chosen: the submenu, as the grid menus); MPE
  voice stealing ends the oldest note (Q?-MF.3-a); whether Degrees should warn when the tuning has more than 128
  reachable degrees (notes beyond the key range are skipped and counted).

## 2026-11-13 · DY.6 · Limiter module 👁 (task/DY.6-limiter)
- Try: add Limiter (browser / node menu "Limiter") after a loud drum loop; raise Gain to +12 dB: the output meter's peak
  line stops at the Ceiling (−0.3 dB) while the reduction meter (left) shows how much is taken. Switch Lookahead 1.5 / 3
  / 6 ms (the track's reported latency follows: L + 6 samples), Link Stereo / L-R / M-S, True Peak On.
- Look at: the panel (golden `limiter-panel`): two meters on the left, Gain / Ceiling / Release knobs, Auto under
  Release, the three chip rows; theme tokens only.
- Judge: the defaults (Live's: Ceiling −0.3 dB, Release 300 ms Auto, 3 ms); Link M-S holds M and S under the ceiling and
  the safety clip catches L/R overs when both peak together (Q?-DY.6-a); whether Release should go below 1 ms.

## 2026-11-13 · EX.3 + WI.3 · FLAC export; refused wiring drops 👁 (task/EX.3-flac)
- Try (EX.3): File → Export Audio… (Ctrl+Shift+R), File Type FLAC, 16 or 24-bit, Export; open the .flac in another
  player / DAW, or drop it back into pqdaw. Pick 32 (float) first, then FLAC: the depth becomes 24 and the Bit Depth
  menu offers only 16 / 24; back to WAV, 32 (float) is offered again.
- Try (WI.3): add a Value block and an `and` block (node menu) to a track; drag the Value's `y` onto the `and`'s input
  pin (circuit view) or, in the Device view, from the Value in the free rack onto the `and` frame's input socket.
- Look at: over the bool input the cursor is the no-drop sign, the pin (circuit) / socket (Device view) is ringed in the
  error red instead of the accent, the status line says "Wire: a real signal cannot drive a bool input (on / off):
  compare it first …"; releasing there makes no cable. A bool output (a comparison's, a gate) onto it is not refused
  (the cable is made; a bool input other than the main one is not compiled yet: the lowering marks such a cable Invalid).
- Judge: whether the red ring reads as "not here" next to the accent rings of the allowed targets; the message's wording;
  FLAC's 32-bit float handling (switching to 24 rather than greying the row).

## 2026-11-13 · AU.app · freeze / autosave / recovery / export fixes (task/AU.app-fixes)
- Try: File > Export Audio into a folder that already holds the file (export twice with the same name).
- Look at: the first press says "<name>.wav already exists. Press Replace to overwrite it." and the button reads
  Replace; the second press exports. Changing any row first asks again.
- Try: freeze a track, add a cable from a group's Pre FX into one of its blocks (a sidechain), then move faders of
  tracks outside that group: the frozen track stays frozen (no Rendering bar); moving a fader inside the group makes it
  play live and re-render once.
- Judge: the Replace wording; whether a two-press confirm is enough (no dialog).


## 2026-11-13 · VZ.1 · Visual modules: settings sheet with tabs, save as default; spectrogram zoom 👁
- Look at: goldens tests/views/golden/device-meta-spectrum / project-meta-spectrum (re-recorded: a SET chip left of PEAK).
- Try: zoom the canvas in and out over a playing Spectrogram — it stretches smoothly and sharpens ~0.2 s after you stop
  (before: a rebuild on every zoom step). Click SET on a Spectrum, Oscilloscope or Spectrogram: ANALYSIS / DISPLAY tabs,
  SAVE DEFAULT, RESET. Change a few looks, SAVE DEFAULT (it reads SAVED), add a new one of that module: it starts with
  them; restart pqdaw: still saved (settings.json "metaDefaults").
- Judge: the tab split (which options are "display"); the sheet's density on the small Spectrum face; whether RESET
  should go to your saved default instead of the factory (Q?-VZ.1-a); the new spectrum options' ranges.

## AU.dsp · Compressor and Limiter panels (RB-DY L13, Q261, Q266)
- Compressor: two meters, GR and Out, labelled under them, each with a small dB scale on its left (GR 6 / 12 / 18, Out
  −12 / −24 / −36); the transfer display is 8 px smaller to make room. Auto sits under Release; the Envelope chips
  (Log / Lin) under Knee; the Mode chip is now two: Detector (Peak / RMS) and Law (Compress / Expand). Golden:
  tests/views/golden/compressor-panel.png.
- Limiter: the same dB scales on its GR and Out meters; Link is Stereo / L-R (M-S removed). Golden:
  tests/views/golden/limiter-panel.png.
- To look at: whether the scale digits (5.5 px) read well at 1x, and the GR jack under the meters (unchanged).

## 2026-11-13 · BR.patch-io · circuit view: group frame sockets, band input sockets, Ctrl+Alt+P camera 👁
- Opened groups: no In / Out pentagons. The frame's left and right edges carry sockets drawn like module ports (ring =
  input, disc = output), the main In / Out at the inner spine plus one per connection crossing the frame (the same ports
  as the closed block). A crossing wire is two cables meeting at its socket. Goldens: project-patch-group,
  project-patch-nested, project-cables*, device-chain / device-group-panel (the Device view's group panel), others.
- Buses (routes, sends) now run down the right trunk, along the gap above their band and in from its left to an input
  socket on the band's left edge; a cable continues to the Σ. Look at: project-patch-overview (Group, Space, Master).
- An audio track with a recording input gets the same left socket and a long cable to its mixer (or its first block),
  dim while not monitored (no golden: test "project patch (BR.patch-io)").
- Ctrl+Alt+P: the camera fits the project's width and puts the first visible arrangement row's band at the top.
- To look at: the bus runs along band edges (they read a bit like outlines), unconnected main sockets of a nested group
  whose wires cross its frame directly (project-patch-nested, "Tone").

## 2026-11-13 · BR.input-port · circuit view: audio input socket, groups without lanes 👁
- An audio track's lane no longer sends its cable up from its top-left corner: a thin trace leaves the lane's left end,
  runs round the band's left edge and enters the input socket on the spine; one long cable goes on to the mixer (or
  the first block). Z / Tab on that cable inserts as before. Look at: project-patch-lanes (Vox, the beat track).
- Group bands have no timeline strip; only their members' buses (along the gap above) enter the group's socket.
  Look at: project-patch-overview (Group).
- Traces keep the square PCB corners the buses use; say if you want this one drawn as a curved cable instead.

## 2026-11-13 · AC.look · audio clip view: device-panel look, transpose wheel, filled waveform 👁
- Look at: tests/views/golden/audio-clip-warp-beats.png, audio-clip-warp-markers.png, clip-view-audio.png. The box is
  three cards like the Compressor (Clip / Warp / the mode): arc knobs with lit arcs and readouts, chip rows instead of
  every dropdown (7 warp modes as a 4 + 3 grid, Preserve, Transient Loop → / ↔), lit Reverse / Loop chips, fades as
  fill boxes (the fill is the fade's share of the clip). The sample: dark field, filled waveform (peak body + brighter
  RMS core), a bar.beat / seconds ruler, warp segments tinted by speed (red faster, blue slower, the factor between
  markers), tag-shaped marker handles, fade curves.
- Try: click Transpose, Up / Down (one step of the clip's tuning), Shift+Up / Down (one octave = the tuning's period),
  type 5/4 + Enter (reads "5/4 · 386.3 ¢", stays an exact ratio), 386.3c, double-click to edit, the wheel, Shift-drag
  for free cents. Undo after each: one step.
- Judge: Steps read "+7 stp" (not "+7 st": "+7st" typed means semitones, so the readout keeps them apart); the RMS core
  is estimated from the peaks for long files (the overview stores no RMS); the stretch tint strength; whether the
  empty space under the cards wants anything.

## 2026-11-13 · BR.tuning-block · circuit view: a tuning block on every MIDI band 👁
- Every MIDI band has a narrow TUNING panel at its left edge on the spine (the track's colour on its cap, T-U-N-I-N-G
  stacked in the accent, "12" under it). The lane's notes go up from its "notes" chip into the block's bottom; one
  cable (the same wire: Z / Tab / Delete act on it) goes on from its right edge into the instrument. The chain starts
  40 units further right. Look at: project-patch-tuning (Pad, bottom left), project-patch-band.
- Double-click it (or its menu: Open Tuning) and it opens in place to the MOS circle (zooms with the canvas): header
  with the tuning's name, an EDO field and Wheel… (the full MOS wheel), the circle with gen / step, the hardness slider,
  JI markers, parent / child arrows. Edits change the track's tuning (one undo step per drag); the track's own notes
  light its degrees. Double-click its header to close it. Look at: project-patch-tuning (Keys, C E G lit).
- 12-EDO shows as 7L 5s at its equalized end (12 equal "L" steps), so its degrees exist to light; dragging the hardness
  slider turns it into that MOS. Say if you'd rather see 12-EDO drawn differently (e.g. no MOS title).
- Not done: the block cannot be moved (it has no device id for a nudge); a pinned lane tap on the notes link is ignored
  (the link always leaves from the chip).

## 2026-11-13 · BR.tuning-outside · circuit view: the tuning block hitched outside its band, the wheel opened on it 👁
- The tuning block now sits OUTSIDE its band, in the gutter left of the bands (all MIDI bands' blocks in one column,
  40 units clear of the band edge). The lane's notes leave the lane's left end and hang across into the block's bottom;
  its output cable goes back across the band edge into the instrument. The chain starts at the band's own left edge
  again. Look at: project-patch-tuning (Pad bottom left: closed), project-patch-group.
- Opened, the block grows LEFTWARD (its right edge stays). Its Wheel button (was "Wheel…", a popover) now grows the same
  block further left to the full wheel: Scala, the temperament search and the region chart beside the circle, which
  keeps its size and place. The chart follows the circle (row scrolled to the size, zoomed to the region); a click or
  drag in it changes the track's tuning (one undo step); the mouse wheel over the chart zooms the chart. "Circle" folds
  it back. Look at: project-patch-tuning-wheel.
- Open questions for you: gutter width (40); chart width (560); whether the block should be as tall as its band when
  closed (your sketch drew it tall). The popover wheel is still there from the block's menu (MOS Wheel…).

## 2026-11-14 · T7.4 · piano roll: JI objects drawn and created, notes along their pitch curves 👁
- Look at (tests/views/golden): `pianoroll-ji-morph` (7:8:9:10:11:12:13 → 5:6:7:8:9 → 4:5:6:7 → 3:4:5 riding a curve: the
  box, the voices merging, harmonic numbers, the header, dotted stop markers with each proportion under the box, the blue
  ride line, the diamond at the end of the thick lowest voice), `pianoroll-ji-undertone` (1/4:1/5:1/6:1/7, and a selected
  4:5:6:7 with its solid border and edge handles), `pianoroll-ji-tuning` (a 12-EDO chord gliding to 20:25:30:36: the
  tuning stop is labelled with the tuning's name, the four notes lie on their voices), `pianoroll-curve-notes` (a bend,
  a scoop, a vibrato drawn along their curves).
- Try it: open a MIDI clip, click in the note editor, press `J` (the corner shows an orange bar), drag a box, type
  `8:9:10:12:15` (or `1/4:1/5:1/6`), Enter. The chord's LOWEST voice sits on the box's bottom row. Click an object's
  header or border to select it; drag from there to move it (time and rows), drag its left / right border to resize,
  `Delete`, `Ctrl+D`. Each is one undo step. A wrong proportion shows why under the field and creates nothing.
- Decisions to check: (1) the bottom row is both the fundamental the object stores and its lowest voice (stop scale
  1/lowest term, as "Tune to JI" pins the lowest note) — Q?-T7.4-b; (2) copying an inner note pastes a Cents note at the
  pitch it had, not the object; (3) a box under 44 px wide shows no header / stop labels, under 24 px a plain border;
  (4) colours are new theme tokens `roll.ji*` (warm amber on the dark roll, not the screenshots' brown on white).
- Not in this task (T7.5 / T7.6): entering an object, editing stops, Tune to JI in the menu, "Is harmonic N", drawing
  bends. Notes on a path are still clicked on their written row (a JI object's inner notes cannot be clicked yet).

## 2026-11-14 · AC.fix · audio clips: no silence on formant / transpose edits, Shift = octave, cards that fit 👁
- Complex Pro: turning Formants or Envelope while the clip plays no longer drops out (it was silent while a new
  voice primed, ~70 ms per change and the whole drag). Transposing (or any other warp edit) a playing Complex /
  Complex Pro clip now keeps the old sound until the new one is ready, then crossfades (2 ms) - no gap. During a
  transpose drag the pitch follows in ~80 ms steps (each one waits for its vocoder to prime).
- Transpose Shift+Up / Down (and Shift+wheel) is always an octave (12 semitones), whatever the tuning. In an EDO it
  stays in steps (31-EDO: 31 steps); in a non-octave tuning (Bohlen-Pierce) it becomes cents; a ratio doubles.
- The clip view's cards flow into side-by-side columns when the panel is too short for the stack (at the default
  panel height: Clip | Warp | the mode's card), so Complex Pro's Formants / Envelope knobs are visible without raising
  the panel; the waveform keeps at least 240 px. Tall panels look as before. Look at: audio-clip-warp-short.
- Open question for you: in the short layout the waveform can get narrow on a 1280 px window - would you rather
  Warp and the mode card share one column (shorter knobs) instead?

## 2026-11-14 · T7.5 · piano roll: inside a JI object, morph editing, Tune to JI, the fundamental with the mouse 👁
- Look at (tests/views/golden): `pianoroll-tune-to-ji` (C E G tuned to 4:5:6 and D F A to 10:12:15 and back: the stop
  labels read "12-EDO" and the proportion, each note bends off its tempered row, the cents each voice moves stand at the
  stop), `pianoroll-tune-to-ji-31edo` (the same in a 31-EDO clip), `pianoroll-ji-entered` (inside an object: its voices
  as lanes, notes on them through the morph, a selected stop, a bezier transition with its handles, the rest dimmed),
  `pianoroll-fundamental-lock` (E declared harmonic 5: guide lines, notes drawn on them). `pianoroll-ji-tuning` moved
  (header now reads the path "12-EDO → 20:25:30:36", cents at the stop).
- Tune to JI: select the notes of a chord, `Ctrl+Shift+J` (or right-click → Tune to JI). They stay your notes, now bent
  by a JI object: as written at the start, the nearest just proportion one grid step later. Right-click the object →
  "Back to Tuning Here" (or select it, point, `T`) returns to the tuning at that point; "Remove JI Tuning" (or Delete)
  gives the plain notes back.
- Inside an object: double-click it (Esc or a double-click outside leaves). Double-click or Draw Mode (`B`) puts notes on
  the voice under the pointer; Up / Down move a selected note to the next voice; notes on voices and curved notes are
  now clicked where they are drawn. Point somewhere and type a proportion (`5:6:7:8`, Enter) for a new stop; `T` for a
  tuning stop.
- Stops: click a stop's label under the box to select it; drag it to move it in time; drag the small grip on the box's
  bottom border to set how long the glide is; Delete removes it; double-click the label to retype it.
- A voice's transition: right-click on a voice's line → "Voice 5 into 5:6:7:8" → Straight / S-Curve / Bezier (inside
  the object the bezier shows two handles to drag), Glide… / Delay… in beats for that voice only, Same for All Voices.
- Harmonic numbers: click a number at a voice's left end, then `Alt+Up` / `Alt+Down` walk that term (the bottom voice
  stays; with Shift the top voice stays). Dragging the header moves the object by rows; with `Alt` held freely in
  cents. "Undertone (1/n)" is in the object's menu. `Ctrl+C` / `Ctrl+X` / `Ctrl+V` work on a selected object and take
  its notes along.
- Fundamental with the mouse: right-click a note → "Is Harmonic…" → type N, Enter. The virtual fundamental is locked at
  the note / N: guide lines appear and drawing (Draw Mode, double-click) now snaps to the harmonics; hold Shift to draw
  on the rows. "Unlock Fundamental" is in the same menu.
- Decisions to check: (1) "Is Harmonic N" on a tempered note uses the simplest just ratio near it and leaves the note
  itself alone, so the guide passes up to a few cents beside it (Q?-T7.5-a); (2) "Is Subharmonic N" puts the
  fundamental N times ABOVE the note; the guides still only show its overtones (Q?-T7.5-b); (3) a new stop stands on
  the same fundamental as the one before it (4:5:6 → 5:6:7 lifts the bottom voice a third); (4) with a locked
  fundamental the plain draw is the harmonic one and Shift the tempered one; (5) the header's "scaffold" now reads
  "tunes its notes".
- Not in this task: pen modes, bends between notes, vibrato, ride-curve editing (T7.6); the arpeggiator (T7.8).

## 2026-11-14 · T7.5b · piano roll: "Is Harmonic N" makes the note the anchor of a derived harmonic series 👁
- Look at (tests/views/golden): `pianoroll-fundamental-lock` — a 12-EDO E declared harmonic 5: guide 5 runs through the
  E itself (it carries a "5"), the notes drawn afterwards sit on guides 4, 6, 7, 9 and read "6/5 · 6" (their exact ratio
  to the E, and their harmonic number). `pianoroll-note-menu`: "Is Subharmonic…" is gone.
- Try it: right-click a note → Is Harmonic… → 5, Enter. The note does not move; the lines are its series. Draw (B, or
  double-click): notes land on the lines as exact ratios to that note; hold Shift for the ordinary rows. Move the
  anchor note and the lines and the notes drawn on them follow.
- The numbering is derived, not fixed: put a note between two lines (paste or set a pitch 3/2 above the anchor) and the
  anchor reads 10, the new note 15; delete it and the anchor reads 5 again. Up / Down on a drawn note goes to the next
  line of the series it was drawn on.
- Supersedes the T7.5 entry's decisions (1) and (2): no nearest-ratio approximation, no subharmonic item.
- Open: "Set Pitch…" cannot yet type a ratio relative to the anchor (it makes reference ratios), so a between-the-lines
  note comes from a paste, a duplicate that is then stepped, or the document; say if you want "3/2 of the anchor" typed.

## 2026-11-14 · T7.6 · piano roll: bends between notes, pen, breakpoints, vibrato, ride curves 👁
- Look at (tests/views/golden): `pianoroll-bends` (a melody whose notes glide into each other, the last note scooping
  in on a straight bend with its two breakpoints and the diamond between), `pianoroll-vibrato` (30 ¢ at 6 Hz; a scoop
  into 60 ¢ at 4 Hz), `pianoroll-ride` (a JI chord riding a drawn rise, its breakpoints on the lowest voice; one under a
  vibrato).
- Bend between notes: select a note, hold Alt and drag its LEFT edge inward: it glides in from the note before it.
  The RIGHT edge: it glides out to the next note. The drag length is the glide time (it snaps to the grid). Alt-drag
  the edge again to change it; a short drag (under half a grid step) removes it. Right-click the note → Bend In / Bend
  Out → Straight or S-Curve.
- Several at once: select a phrase, Ctrl+G: every note glides into the next one over one grid step.
- Free bend: B (Draw Mode), then drag along a note: the note follows the pen from where you pressed. Come back to the
  line and the rest of the note is kept; end somewhere else and the note stays there. A click still deletes a note.
- Vibrato: in Draw Mode hold Alt and drag along a note: up / down sets the depth, a flat stroke repeats the last depth.
  The status line reads "Vibrato 50 ¢ · 8 Hz". Right-click it → Edit Vibrato… (type "20 5"; depth 0 removes it).
  Right-click any selection → Add Vibrato….
- Breakpoints: in Draw Mode Ctrl + click a note and drag: a point. Select the note: its points are dots; drag them (they
  snap to rows, harmonic guides and the note's own pitch; Shift = free), double-click deletes, the diamond between two
  bends the segment. Curves with more than 24 points (a drawn stroke, a vibrato) show no dots.
- Detune: Shift + drag a note up / down: free cents (it becomes a Cents note).
- Ride curve: in Draw Mode do the same three things on the THICK lowest line of a JI object (not entered): every voice
  and inner note follows. Its menu has Clear Ride Curve.
- Clear Bends in the notes' menu removes the selected notes' curves.
- Decide (QUESTIONS Q?-T7.6-a/b/c): a bend is baked — it does not follow its neighbour if that note moves later
  (repeat the gesture); there is no Bezier bend with handles; Ctrl+G bends the END of the earlier note (say if the
  glide should sit at the start of the later note instead); Shift + drag on a note is now detune.

## 2026-11-14 · T7.12 · piano roll: every note is a line along its pitch 👁
- What changed: notes are no longer row-high bars. Each note is a 5 px line centred on its exact pitch with round
  ends and a pill-shaped head at its start (13 × 9 px), over a faint row-high band (the area you grab: hit testing is
  unchanged). Straight notes, notes with bends / vibrato and notes on JI voices are painted by the same routine.
- A Ratio / Cents note off the grid sits between the rows (no more triangle); its head is cyan. Ratio labels
  ("7/4 · 7") moved out of the note: after the head, above the line, in the note's colour.
- States: velocity = colour as before; selected = near-white; deactivated = grey line with a dark head; hover =
  the band brightens, the trim edge marked over the band's height.
- Look at: `tests/views/golden/pianoroll-note-lines.png` (new: repeated 16ths, a selected run, soft / deactivated /
  Cents / Ratio notes), `pianoroll-12edo.png` (chords), `pianoroll-bends.png` and `pianoroll-vibrato.png` (curved and
  straight notes side by side), `pianoroll-ratios.png` (labels), `pianoroll-5L2s-near-collapse.png` (MOS rows).
- Tune it in `assets/themes/ableton-dark.json`: `roll.noteLine`, `roll.noteLineHead`, `roll.noteLineHeadWidth`,
  `roll.noteLineBand` (band opacity 0..255; 0 = no band).
- Decide: is the always-visible faint band wanted, or should it show on hover only (`roll.noteLineBand` 0)? Are the
  heads the right size, or would you rather have a plain gap between repeated notes? JI objects are not restyled
  (their code goes in T7.13 / T7.14).

## KB.help 👁 · `M` no longer toggles the computer keyboard; the piano roll's `?` help panel (2026-11-14)
- `M` does nothing now. The computer-MIDI-keyboard button (control bar, top right) still toggles it by click; the action
  `keyboard.toggleComputerMidi` stays for a keymap that wants a key.
- `?` sits at the right end of the clip's title bar, directly left of Fold / Scale (the keys' gutter is 76 px: Fold and
  Scale fill it, a third button there cut "Scale" to "Sc…"). Click it: a panel opens over the roll. A second click,
  Esc or a click outside closes it; the wheel, the arrows, Page Up / Down scroll; the list on the left jumps to a section.
- Look at: `tests/views/golden/pianoroll-help.png` (top) and `pianoroll-help-scrolled.png` (Harmonics).
- Sections: Notes, Bends between notes, Free pitch curves and vibrato, Detune, Harmonics and the virtual fundamental,
  Tuning, JI groups (today's box objects; rewritten when the notes-first groups land).
- Keys shown are read from the loaded keymap. The text is one table: `src/views/src/piano_roll/roll_help_content.cpp`.
- Decide: is the `?` in the right place, or would you rather widen the keys' gutter by ~16 px so it sits right of
  Scale? Is the wording at the right level (anything too long, anything missing)?
## T7.13 · notes-first JI: the box object is gone (2026-11-14)
- The piano roll no longer has JI objects: no `J` tool, no boxes with voice lines, no entering, stops, ride curves or
  the old Tune to JI. Old projects with objects do not load (no migration, as decided).
- What you can do today: right-click a note → "Is Harmonic…" (type 5): the note stays exactly where it is and becomes
  harmonic 5 of a series drawn as guide lines; notes you draw snap to the series as exact ratios to it and show their
  harmonic numbers; a note 3/2 above it renumbers the series (10 and 15). Several such groups can live in one clip;
  the guides follow the group of the note you select. "Remove JI Group" is in the same menu.
- In the model and in playback, but not yet in the roll (T7.14): Tune to JI on selected notes with a list of candidate
  proportions, Back to Tuning, warps (tempered → JI and back, gliding), walking a group, typed proportions.
- Look at: `tests/views/golden/pianoroll-fundamental-lock.png` (a group: guides, numbered members),
  `pianoroll-note-menu.png` (the note menu without the object entries).


## T8.1 👁 · Macro mode: interval entry from the keyboard, in the piano roll (2026-11-14)
- `Ctrl+CapsLock` (or the new MACRO lamp in the control bar, left of the tuning chip) turns it on. The roll gets an
  orange frame and a tab ("MACRO · 12-EDO" / "MACRO · JI"), an orange cursor box where the next note lands (with a line
  along its pitch and one down its start), a ring on the anchor, and a label with what you are building
  ("3/2 · 5/4 = 15/8", "→ 11 steps, −11.7 ¢"). The keys at the left show the fewest keys to each row ("23").
- Look at: `tests/views/golden/pianoroll-macro-tempered.png` and `pianoroll-macro-ji.png`.
- Try this (12-EDO clip open in the clip view):
  1. Draw a C, press `Ctrl+CapsLock`, point at the C: the ring sits on it. Press `2`: the cursor jumps 7 rows up and
     you hear the G; the label says "3/2 → 7 steps, +2.0 ¢". Press `` ` ``: a G is placed, the cursor is back on C.
  2. Press `2` `3` `` ` ``: 15/8 = 11 steps, a B. Press `q` `` ` ``: an octave below. `Backspace` on the anchor's row
     with nothing composed deletes the note under the cursor; `-` / `=` step back and forward through what you did.
  3. Press `2` `Tab`, `f`, `2` `Tab`, `f`, `2` `Tab`: a chain of fifths, each measured from the note before
     (`a` / `f` move in time, `s` / `d` in pitch).
  4. Press `g` (the tab reads "MACRO · JI"), point at the C, press `3` `` ` `` and `2` `` ` ``: an exact 5/4 and 3/2 on
     C (they sit between the rows, labelled). Press `g` again: tempered.
  5. The rule you asked for: still in the tempered layer, point at the just 5/4 and press `2` `` ` ``: the new note is
     an exact 15/8 over C (in the same group), not the B row. Point at the plain C and press `2` `` ` ``: the G row.
  6. Point at the C, press `b` `4` `Enter`: C is harmonic 4 (the guides appear). `s` / `d` now walk the harmonics
     (5, 6, 7 …) and `` ` `` places them as just notes. `b` again removes the declaration.
- Preferences → MIDI → Macro Mode picks the key preset: `trainer` (the table above) or `ahk-numpad` (your AHK
  [Preset_Default] slots on the keypad, NumpadSub / NumpadAdd = undo / redo). The files are `assets/macro/*.json`.
- Decide: (1) `Ctrl+CapsLock` also flips the keyboard's Caps Lock light, as any app without a system hook does
  (Q?-T8.1-a): acceptable, or do you want another default chord? (2) The pointer anchor only re-triggers when the
  pointer arrives on a note (so Tab chaining survives a resting mouse): right, or should a resting pointer always win
  after `` ` ``? (3) In the tempered layer `s` / `d` move rows on top of the composed interval and `` ` `` returns to
  the anchor (the trainer's save point): is that the feel you want? (4) Is the overlay loud enough / too loud?
## T7.14 · JI as notes: frames, Tune to JI as a switch, warps, walk, proportions, bends that follow, vibrato by dragging (2026-11-14)
- A JI group is now what you described: ordinary notes that share a fundamental. The roll draws a dashed frame around
  them, the chord's proportion above it ("4:5:6:7"), each note's harmonic number at its left end (the frozen note's
  after a small diamond). The frame takes no clicks; inside it notes and empty space behave as everywhere.
- Try this (a new MIDI clip in 12-EDO; the `?` button in the clip box lists every gesture):
  1. Draw C E G B♭ as one chord (four notes, a bar long). Select them, press `Ctrl+Shift+J`: they are 4:5:6:7 now. A
     list of other readings opens (20:25:30:36 …): pick one or press `Esc`. Press `Ctrl+Shift+J` again: back to 12-EDO,
     exactly. Press it once more to tune again.
  2. With the chord selected, drag the small arrow on the frame's BOTTOM-LEFT corner one beat inward. Play: the chord
     starts tempered and glides into JI at the marker; the notes are drawn doing that (watch the B♭ sink to the 7).
     Drag the diamond to move the warp, its round grip for the glide's length; right-click the diamond for Straight /
     S-Curve; click it and press Delete to remove it. Drag the bottom-RIGHT corner inward for a warp back to 12-EDO.
  3. Click one note of the chord and press Up / Down: it moves along the harmonics. Drag it up or down: it snaps to
     them. Press `Alt+Up` / `Alt+Down`: the whole chord walks (4:5:6:7 → 5:6:7:8) on its frozen bottom note.
  4. Press `J`, drag a box in empty space, type `8:9:10:12:15`, Enter: five notes in one group. (Mouse only:
     right-click empty space → Insert Proportion….)
  5. Your example: draw one note, right-click → Is Harmonic… → 5. Right-click it again → Add Note at Ratio… → `3/2`.
     The labels read 10 and 15. Press `Esc` with nothing selected and the guide lines go: you are back on the rows.
  6. Bends: `Alt` + drag a note's left edge inward: it slides in from the note before it (outlined while you drag).
     Now move that other note: the slide still starts on it. `Ctrl+G` on a selected melody glides each note into
     the next.
  7. Vibrato: point at a long note. Drag the small `~` above its right end UP: the note starts to waver, wider the
     further you go (the status line reads "Vibrato 35 ¢ · 8 Hz"). Drag it sideways for the speed. Four squares appear
     under the note: drag the first to the right for a fade-in, the last to the left for a fade-out, pull the two
     inner ones together for a swell. Double-click the `~` to remove it. Nothing is typed anywhere.
  8. Select several notes and drag one `~`: all of them get the vibrato. `Shift` + drag a note up or down still
     detunes it freely, but only after the pointer has moved a little (the status line reads "Detune +12 ¢").
- Decide / tell me: is the frame legible enough against the inspiration (amber on the dark roll; numbers above the
  lines)? Is "right = slower" right for the `~` grip? Should the chooser open by itself after `Ctrl+Shift+J`, or only
  on a click on the header? Should a group stay active (guides showing) after a click on empty space (it does;
  `Esc` puts it away)? Questions Q?-T7.14-a … d.
- Look at: `tests/views/golden/pianoroll-group-triad.png` (a tuned triad), `pianoroll-group-chooser.png`,
  `pianoroll-group-warp.png` (tempered → JI → tempered), `pianoroll-group-two.png`, `pianoroll-group-walk.png`,
  `pianoroll-group-proportion.png`, `pianoroll-group-ratio.png` (5 → 10 / 15), `pianoroll-group-31edo.png`,
  `pianoroll-bends.png`, `pianoroll-vibrato.png` (fades and grips).

## T7.16a 👁 · JI chords that do not trap you: the review's dead ends (2026-11-15)
- What changed for you (try in this order; the `?` panel now opens on a five-step **Quick start**):
  1. Write a chord, select it, `Ctrl+Shift+J`: JI. Press it again: the chord plays as written but stays framed
     ("12-EDO (4:5:6)"); again: the same reading and warps come back. Works for a chord you typed as a proportion too.
  2. Write the NEXT chord anywhere after the first one: it lands on the rows (it used to snap onto chord 1's harmonics and
     join it). Inside a chord's time the notes you draw still snap to its harmonics; the clip box's `JI` switch turns
     that off (and hides the guides, which are now drawn only over the chord's time).
  3. Click a chord's header (one click: it only selects now; double-click opens the other readings), then `Up` /
     `Down` / a drag: the whole chord moves by steps and stays the same just chord. `Ctrl+A` + `Ctrl+Shift+J` tunes a
     progression chord by chord.
  4. Give the lowest note a vibrato, then drag the frame's bottom corners: the warp grips win; the frame's bottom moves
     below the vibrato's squares.
  5. Declare a note harmonic 5, hold `Alt` over it: the lines between its harmonics appear; `Alt` + double-click a fifth
     above: the group reads 10:15.
  6. `Alt` + the outer quarter of a note bends it (also a 32nd note); `Alt` + its middle copies.
  7. A click on Fold, Scale, Loop or the JI switch no longer takes the keys away from the roll.
- Decide / tell me: is "Alt = the finer series" the right gesture inside a chord (outside, Alt still draws on the
  background EDO)? Is double-click right for the readings list? Should the guides follow the pointer between chords?
  Questions Q?-T7.16a-a … d.
- Look at: `tests/views/golden/pianoroll-group-two.png` (guides only over the active chord), `pianoroll-group-chooser.png`
  ("moves 47 ¢"), `pianoroll-help.png` (Quick start), `pianoroll-group-proportion.png`.
## T7.16b · macro mode and JI playback review fixes (2026-11-15)
- Try (macro mode, `Ctrl+CapsLock`):
  1. Tune a chord to JI (`Ctrl+Shift+J`), point at its E, type `b 1 0 Enter`: the chord stays a group and nothing
     moves; the E is now the group's anchor, harmonic 10 (the status line says so). `b` on its own never removes a
     group any more; `b 0 Enter` does.
  2. Click in the arrangement: the MACRO lamp goes unlit with an orange outline ("MACRO (click)"; its tooltip and the
     roll's tab say "MACRO (click the notes)") and the number keys work as usual there. Point at the notes, or click
     them, and the keys are macro's again.
  3. Rest the pointer on a note, then walk the cursor with `f` until the roll scrolls: the anchor stays where it was;
     move the mouse and the note under it becomes the anchor.
  4. `Ctrl+CapsLock` twice, then rename a track: no capitals (the app puts Caps Lock back).
  5. Hz vibratos at 120 BPM, then set 60 BPM and play: they still swing at the same speed (they did at half before).
- Look at: `tests/views/golden/pianoroll-macro-tempered.png` (the lit lamp now reads "MACRO 12-EDO" in full).

## 2026-11-15 · KB.help2 · the ? help is a floating window
- The piano roll's help is now a movable window (ui::FloatingWindow in the overlay layer): drag its title, resize from any edge / corner (min 360 x 220), x / ? / Esc-in-it close; a click outside no longer closes it and the roll keeps its clicks and keys. Narrow: no section list, then one column. Place, size and section kept for the session.
- Look at: `tests/views/golden/pianoroll-help.png` (first opening, as before plus title bar and x) and `pianoroll-help-moved.png` (moved top right, narrow, one column).
- First opening still covers most of the roll (same place as before); move it once and it stays there for the session.

## 2026-11-15 · bug 2026-11-15_10-23-50 (JI roll) 👁
- Draw a slow pitch curve: it should be smooth, not stepped. Bend a group's anchor, then draw a harmonic on its (now curved) guide lines mid-bend and draw a curve on that note: it stays put.
- Drag the ~ sideways (smooth rate), and down past the note (inverted vibrato; ~ goes under, squares above). New vibratos start at 6 Hz.
- Alt-drag the edge of a chord note up/down (no neighbour): a slide from/to that pitch.
- Arrangement clips show bends, drawn curves and vibrato; JI chords sit at their true heights.

## 2026-11-15 · bug-ji-input · JI anchors, Shift+arrows, macro lengths, Ctrl+CapsLock 👁
- Tune a chord (`Ctrl+Shift+J`), click its bottom note and drag it down: only it moves, onto the group's harmonics (the
  lines); the others stay where they sound, the next lowest becomes the diamond, the header reads e.g. 3:5:6. `Ctrl+Z`
  puts it back. Drag it sideways: only it moves. Click the proportion above the frame, then drag: the whole chord moves.
- Hold `Shift+Right` on a selected note: it keeps getting longer (also `Left` / `Right` nudges held).
- Macro mode: `Shift+F` / `Shift+A` (or `Shift+Right` / `Shift+Left`), also held: the cursor's box gets longer /
  shorter and the next `` ` `` places a note that long; it stays until changed.
- `Ctrl+CapsLock` several times in a row: macro mode toggles on every press and Caps Lock stays as it was. Not tried on
  a real keyboard by the agent (tests feed the guard the event orders; nothing was injected into the OS).

## 2026-11-15 · bug-curve-render · bent notes clean at every zoom 👁
- Roll: zoom far out over glides, drawn curves and vibratos: shapes stay the same, no spikes / fuzz / combs. A vibrato whose cycle gets shorter than ~8 px turns into a soft band (its envelope, fades included) around a solid line; zoom back in and the wave returns. Is the band's weight (45 % of the note colour) right, and is 8 px the right point to switch?
- Arrangement / lane windows: bent notes in clip previews are smooth anti-aliased lines (no stair steps); make a track tall and zoom in to judge.
- Look at: `tests/views/golden/pianoroll-curves-far.png`, `pianoroll-curves-mid.png`, `arrangement-curve-preview.png`.

## 2026-11-15 · bug-roll-playhead · the playhead in the piano roll, rulers as scrub areas 👁
- Open a MIDI clip that sits later in the song (drag it to bar 3), press Space: when the song reaches the clip a line
  runs through the roll's ruler, notes and velocity lane, in the clip's own time; it jumps back with the clip's loop and
  disappears after the clip. Zoom the roll in: when the line runs off the right edge the roll turns the page.
- Click the roll's ruler numbers: playback starts there (on the grid; Alt: exactly there); while playing a click jumps.
  Drag sideways along the numbers: playback follows the pointer. Drag down instead: it zooms (then sideways scrolls).
- The arrangement's ruler and the project view's thin lane rulers do the same (this changes them: a plain sideways drag
  there used to scroll). A click in an empty lane still only moves the start marker; Space plays from it.
- `Ctrl+Shift+F` (View > Follow, now shown ticked) turns paging off for the arrangement, the lanes and the roll
  together. Scroll the roll away from the line while it plays: it stays where you put it.
- The `?` panel has a new last section, "Playback and the playhead".

## 2026-11-15 · bug-paused-playhead · 👁
- Stop playback inside a clip: the roll's playhead line stays where it stopped (and moves when you click an empty spot of the arrangement / lanes, which places the start marker). Stop again: back to the beginning.
- The roll's ruler has a thin scrub strip between the loop brace and the bar numbers (hand pointer): press = play from there (playing: jump), drag = scrub, Alt = off the grid. The numbers row is back to zoom (drag up / down) and scroll (sideways); a click there does nothing.
- Is the strip visible enough (surface.raised, 7 px)?

## 2026-11-15 · bug-ji-melody-bends · melodies tune as one group, clean note lines, bends keep their end 👁
- Draw a chord of two notes, then three single notes after it, select all, `Ctrl+Shift+J`: one frame around all five
  (every note numbered on one series), not just the opening chord. Tune the chord first and then the whole tune: the
  chord's frame is taken into the bigger one. Two or more full chords (a progression) are still tuned chord by chord.
- Every note is a plain line with round ends: the thicker "head" at the start is gone (straight and bent notes alike).
  Repeated notes on one row are told apart by the round ends and the gap only; off-grid notes no longer get a cyan head.
- Give a note a vibrato that runs to its end: the line ends where the wave is, with no vertical drop back to the row.

## 2026-11-15 · bug-roll-dblclick-macro
- Piano roll: double-click empty space and keep the button down on the second click, then drag right: the new note
  stretches (snapped to the grid). Undo removes the note and the stretch together.
- Macro mode: press 2 (3/2) then w (2/3): the composition line goes back to 1/1 instead of "3/2 · 2/3 = 1/1".

## 2026-11-15 · bug-roll-vzoom · row zoom strip left of the keys 👁
- A 9 px bar at the left of the roll's keys (↕ mark at its middle, lit on hover): drag **down** to make the rows taller
  (zoom in on the pitches; same direction as the ruler's numbers, Live), up to flatten them, ×2 per 60 px; the pitch you
  pressed stays under the press. It never plays or selects a key. Double-click: rows fit the clip's notes.
- Rows can now be up to 160 px tall (was 48): a few semitones can fill the roll. Ctrl + wheel / dragging the keys
  sideways still zoom too. The keys are 9 px narrower (the strip takes that from the keys column).
- Is the strip findable enough (surface.sunken with a small ↕), and is down = zoom in the right feel?

## 2026-11-15 · bug-bend-shape · a node on every bend; pen strokes only change what they cover 👁
- Four notes with Bend Out into one long note: select them. Each slide shows a small dot (yellow core) where it is half
  way. Drag one dot up: every selected slide gets longer (gentler), snapped to the grid (half a cell, a cell, …; Shift:
  free); down: shorter, steeper. Sideways: the turn moves earlier / later in the slide (it never overshoots). One undo
  step per drag; double-click a dot: back to the plain S-curve. Hovering an unselected bent note shows its dots too.
- Draw Mode: draw a rise in the middle of a long note. After the stroke the pitch eases back to the note within a 32nd
  (no longer held to the end); a stroke drawn right-to-left eases in from the note the same way.
- Keep drawing past a note's end: the note grows while you draw (to the end of the grid cell you stop in) and never
  into the next note on the same pitch. Undo takes back the length and the curve together.
- Is the dot clear enough next to the ~ vibrato grip (when they meet, the nearer one is grabbed)?

## 2026-11-15 · bug-live-shape (audible)
- Shape drags in the piano roll now play while you drag: bend nodes, Alt + edge bends, the vibrato ~ grip and its
  corners, Draw Mode strokes (also past the note's end), breakpoints / bows, JI warp markers and grips, and dragging a
  note's END. Moving a note, copying it or dragging its START still applies on release (a moved start would cut it).
- How to hear it: loop a bar with a long held note, play, then drag its vibrato grip up and down, or a bend node, or
  draw over it with B (Draw Mode) in front of the playhead — the sound follows the drag with no clicks or stepping (the
  engine glides ~5 ms onto each change). Esc during the drag snaps back to how it was; the release is one undo step.

## bug-small-fixes · task/bug-small-fixes
- **Phase Accumulator Pitch**: the knob now reaches ±96 semitones at its ends (±12 st over the middle half, the 0 detent
  kept); the arc's ticks at 0, ±1, ±2, ±4, ±6 octaves. Check: drag Pitch to the ends; the readout shows ±9600 c.
- **EQ band types**: "Low Pass | High Pass | Band Pass | …" (were High Cut / Low Cut; same order and behaviour).
- **Oscilloscope**: auto gain is off by default (a fixed ×1: a ±1 wave is exactly full scale). When on, it scales the
  larger of the visible peak and the last 4 s's peak to 0.9 and drops at once, so nothing is drawn past the plot; a slow
  LFO keeps one gain instead of pumping. Slow signals and slowly moving levels no longer read as a 6–8 kHz "pitch" (the
  note readout no longer shows nonsense, the trace no longer shape-locks to it); with Constant lock a lost pitch is
  dropped after its hold. Check: scope a 0.5 Hz LFO with auto gain on and off.
- **Noise module display**: the trace and dots now show the output as heard: negative values below the centre line (the
  voice-tap reader used to wrap every value into 0 … 1 like a phase, so −0.3 drew at +0.7) and after Min / Max. Check:
  set Max to 0: the whole trace sits in the lower half, as on a scope after it.

## 2026-11-15 · bug-mod-ghost · modulation ghosts and silhouettes
Play something with an LFO (or an envelope) cabled into a few params, then look at the controls: each modulated knob
shows a translucent second arc and needle, each slider a translucent second handle, moving with the modulation while the
solid control stays at your setting; a modulated EQ band draws a translucent silhouette of the whole curve (and a ghost
node) where the modulation has it. Check it in the Device view, a floating panel window and the project patch canvas
(group panels and native faces: Envelope breakpoints, Wavetable position, Noise). Goldens: panel-mod-ghosts,
eq-mod-ghost. Judge the opacity (0.42) and whether the ghost reads as "modulation" next to the cyan rings. Number boxes
and menus show no ghost (text only).

## 2026-11-15 · bug-wire-cut (behaviour)
- **X cuts a cable**: hover a cable in the project patch view and press X: it is cut, both halves hang on the pointer
  (from the old output and from the old input). Click an input / param pin / knob: the output's half plugs in there;
  click an output: the input's half is fed from it; either order. Empty canvas (or right click) lets go of what still
  hangs; Esc puts the original cable back. Ctrl+Z undoes the whole cut in one step. Check: cut the LFO → gain cable,
  plug the LFO into something else, feed the gain from another block, Ctrl+Z.
- **Z over a port**: hover an input that several cables go into (a mixer's input, a knob) and press Z: one VCA takes all
  of them and feeds the port (beside it on its input side; moved aside when a block is in the way). Z over a cable is
  unchanged; Z over a port with no cable says so in the status line.
## 2026-11-15 · VZ.2 · Spectrum / Spectrogram parity with PQ Meter 1.0.21 👁
- Spectrum: the curve is one crisp antialiased stroke (no fat body), glow off by default (SET → DISPLAY → Glow > 0 for
  one tight pass); colours are Ice by level over −80 … 0 dBFS (untied from Floor / Ceiling: "Colours follow scale").
  Try DISPLAY → Style Bars / Both, Colour mode (Colormap by level / frequency, Blend, Spectral, Heat, Solid), Colormap →
  Custom (Stop 2 … 5 in dB: they halt at their neighbours), Slope guide; ANALYSIS → Frequency scale Mel / Linear, Min
  / Max frequency (under 20 Hz the log axis gets its linear foot, no jump), Average line (amber, 0.5 – 60 s).
- A "tilt +4.5 dB/oct" tag top left whenever Tilt is not 0.
- EQ Eight / Auto Filter analysers: the same crisper stroke (their colours follow their own range).
- Spectrogram: Colormap → Custom (stops in dB, Gamma folded in), Silence opacity (Level) lets the backdrop through the
  quiet parts. Goldens: device-/project-meta-spectrum, module-spectrum-panel, panel-rich-elements, eq-eight-bands,
  eq-band-response, eq-lr-mode, lines.
## 2026-11-15 · VZ.4 · Loudness: Level Meter, LUFS Meter, Loudness History 👁
Three new visualisers (node menu → Visualisers; modules `level_meter`, `lufs_meter`, `loudness_history`), PQ Meter's
level meter, LUFS meter and loudness graph in pqdaw's face frame (SET sheet with ANALYSIS / DISPLAY, CLEAR, FREEZE).
Look at: `tests/views/golden/device-meta-loudness.png` (all three on a 24 s mix that ends hot: the left lamp lit, TP over
0 dBTP), `project-meta-loudness.png`, `module-*meter-panel.png` / `module-loudnesshistory-panel.png` (empty states).
Try: drag the History's green target line and its dotted auto-reset line; click the Level Meter's lamps; the LUFS
Meter's target presets (SET → ANALYSIS). Not carried over: PQ's custom colour pickers (Q?-VZ.4-a); the history pauses
through a long silence (Q?-VZ.4-b).

## 2026-11-15 · bug-mos-sister · the tuning circle's slider runs through the sister MOS
- Look at: the tuning block opened (or the MOS wheel popover), its slider under the mode row. It now reads collapsed –
  equalized – collapsed: the left half is one MOS, the right half its sister (5L 2s / 2L 5s, 7L 5s / 5L 7s), named
  under each half (the current one bright). Drag across the middle: the circle becomes the sister (name, step pattern,
  colours) without a jump; ticks are L:s = 4:3 … 4:1 of each half's MOS, mirrored; the middle notch is the EDO.
- A Generator automation lane now spans the same range (collapsed to collapsed) instead of one region ± 25 %.
- Goldens re-recorded: mos-circle-5L2s, -modmos, -lit, mos-wheel-popover (+1.5x), project-patch-tuning(-wheel).
- Also re-recorded: automation-lanes, automation-mode-over-clips, tunings-panel (the 5L 2s Generator lane's new range: the envelope sits differently).

## 2026-11-15 · bug-spawn-resize · resize and spawn in the circuit view
- S-resize a block next to others that it does not touch: nothing else moves (not the blocks after it on the row or the
  path, not the band below). Grow it into a neighbour: on release only that one is pushed aside, a gap from it; the
  resized block stays put. A Delay Tap's edge stretch: the row after it stays.
- Zoom far in (and far out), Tab, pick a module: it appears at the pointer at the same size on screen as at zoom 1
  (zoomed out past 1/3 it stops growing: 3× is the largest). Tab on a block: it lands right beside it, nothing pushed.
- Tab / Z over a long cable: the new block is where the pointer was, not halfway between the cable's ends.
- A pasted block keeps the copied block's size.

## 2026-11-15 · VZ.3 · Tone preview on the Spectrum and Spectrogram 👁
- Spectrum: SET → DISPLAY → "Tone on click" On, then press and hold on the plot: you hear that frequency (drag to sweep;
  an amber rule marks it). "Tone snap" Off / 12-EDO / Tuning (the track's tuning: try a 22-EDO track), "Tone level"
  (−18 dBFS default: start low), "Tone shape" Sine / Semisine / Triangle. Alt+drag still moves the face.
- Spectrogram: "Play keys" (with the Keyboard shown, press a key) and "Ctrl+click tone" (Ctrl+press anywhere on the
  picture), the same snap / level / shape rows.
- The tone plays on the cue output (Cue Out in Audio settings; 1/2 when there is none), never in the project or a render.
  Listen for clicks on press, release and fast drags (there should be none).
## 2026-11-16 · VZ.5 · Stereo: Stereo Field, Stereo Image, Phase Scope 👁
Three new visualisers (node menu → Visualisers; modules `stereo_field`, `stereo_image`, `phase_scope`): PQ Meter's
goniometer + correlation bar (and three LR4 bands), its stereo image (pan and width per frequency: Ribbon, Glow, Heat map;
six palettes, colormaps with Custom dB stops) and its phase / mono-compatibility scope, in the analyser frame (SET sheet,
FREEZE). Look at: `tests/views/golden/device-meta-stereo.png` (a centred kick and bass, a lead panned left, a wide pad,
wide hats, a 150 Hz tone in antiphase: the red dip in the Phase Scope), `module-stereofield/stereoimage/phasescope-panel.png`
(empty). Try: Stereo Image SET → DISPLAY → Mode Heat map / Glow, Colour mode Intensity with the Custom colormap; Stereo
Field Multiband. Not carried over: colour pickers, four of PQ's six FFT windows (Q?-VZ.5-a).


## 2026-11-16 · VZ.6 · Band Levels and Waveform 👁
- Two new visualisers (Visualisers in the node menu, or the modules list): **Band Levels** and **Waveform**, PQ Meter's
  multiband RMS and waveform. Scenes: device-meta-bandwave, project-meta-bandwave.
- Band Levels: the lows / mids / highs as RMS lines over time (fills under them). SET → ANALYSIS: 3 / 4 / 5 bands,
  Split (3 bands: Independent LP / BP / HP as PQ's default, or Crossovers), the crossovers, channel, VU / Peak /
  Custom, resolution, history. DISPLAY: range, the warped scale (knee, strip, curve), fill, line, grid, labels, which
  bands show.
- Waveform: the peak envelope with its RMS body (mid / side lanes by default), coloured by brightness through Magma.
  ANALYSIS: Scroll (window 1 – 60 s) or Loop (locked to the transport's beat: 1 beat … 4 bars; while nothing plays a
  free-running loop of N seconds). DISPLAY: lanes (M/S, L/R, mono, overlay), swap, gain / auto gain, dB scale, colour
  (theme / level heat / brightness) and colormap, body, fill, outline, glow, edge fade, grid, ruler, labels, readout,
  clip marks. Worth checking: Loop with the transport playing a loop — the picture should sit still on the bar.

## 2026-11-16 · VZ.7 · Waterfall and Stereo Spectrogram (3D) 👁
Two new visualisers (Visualisers; modules `waterfall`, `stereo_spectrogram`), PQ Meter's 3D views rendered on the CPU as
PQ does: the waterfall's lit terrain (solid with walls and floor, or wireframe; six colour modes) and the stereo
spectrogram's reassigned point cloud (or ribbon) splatted into a texture. Look at: `tests/views/golden/waterfall-{spec,
side,top,3d}.png` and `stereospectrogram-{spec,image,pan,3d}.png` (a 3 s mix: centred kick + bass, a lead left with
vibrato, a wide detuned pad, wide hats). Try: drag to orbit (Shift pan, Ctrl roll), Alt+wheel zoom, double-click to snap,
the SPEC / SIDE / TOP / 3D (IMAGE / PAN) chips; SET → DISPLAY for wireframe, perspective, free camera, colour modes, the
Ribbon mode. Not carried over: LFO modulation of the camera, colour pickers, four of PQ's windows (Q?-VZ.7-a).

## VZ.10 · Colour rows in the analysers' settings sheet 👁
- Open any analyser's SET: a third tab, COLOURS, lists the colours it paints (Spectrum / Spectrogram / Stereo Image /
  3D views: set Colormap to Custom for the six stop colours; the Spectrogram's stop 1 is the Silence colour).
- Click a swatch: a picker opens inside the sheet (SV square, hue strip, new / old, hex field). Drag = live; release =
  one undo step; Esc puts back the colour it opened with; click "old" likewise; click the hex field and type #RGB /
  #RRGGBB + Enter. Double-click a row: back to the display's own colour. SAVE DEFAULT carries the colours.
- Golden: tests/views/golden/vz10-colour-picker.png. Check the look of the picker and the swatch rows.

## VZ.9 · analyser review fixes (look)
- Chips on every analyser are opaque and larger (7.5 units); the 3D views' snap chip for the view shown is lit.
- Stereo Spectrogram: faint points fade into the well instead of printing black specks (compare stereospectrogram-image).
- Labels no longer collide: Waterfall frequency labels, the Stereo Image right axis (nothing under SET / FREEZE), the
  Stereo Spectrogram's L / C / R (L moves below the chips, on a dark backing), Band Levels' scale over the traces.
- Waterfall SIDE has a dB scale, TOP a colour legend (top right).
- Zoomed out (project patch): Level Meter peak + ticks, LUFS Meter short-term with "LUFS S", Loudness History its
  short-term; text under 6 px is left out (Q?-VZ.9-b).
- Goldens: waterfall-*, stereospectrogram-*, device/project-meta-{loudness,bandwave}, device-meta-stereo, module-*-panel
  for the ten analysers.
## bug-wavetable · 2026-11-16 · the Wavetable editor: smoothing, nodes, actions, fold ×3
Try (open a Wavetable, pick a draw tool):
- Pencil: the new option cell right of remove-DC sets smoothing (off / light / medium / strong); draw a shaky stroke.
- The symmetry cell (mirror, half-wave): draw in one half, the other follows (half-wave = odd harmonics only).
- Actions (right group): Smooth (a step per click), Invert, Reverse, Shift (Shift-click: back). One undo each.
- The 4th tool (dotted zigzag) is NODES: the drawing is fitted to nodes (dashed until you edit); click adds a node,
  drag moves it, drag a segment's middle ring up / down to bend it, double-click a ring to straighten / S-curve it,
  double-click a node or Delete removes it. The two ends are one node (the cycle stays seamless).
- Hover the display: the info line reads phase, drawn value and heard value.
- Fold: half the knob is the old full range; the top half goes to 3× the folds (≈ 24).
Look at: the top row is denser (four tools); the option row is longer in draw mode; the node glyphs and colours.
Goldens re-recorded (61): every view showing a Wavetable face or panel (meta-wavetable-*, module-wavetable-panel,
wavetable-synth-*, panel-*, device-*, project-* scenes with the default instrument): the top row (four tools) and the
draw-mode option row only; project-cables(-far/-glow) and project-orbit-ports also fold further (their fold is swept by
a cable: θ is 3×). New: meta-wavetable-nodes-1x/2x.

## bug-wavetable-look · wavetable curve resolution
The display's and draw mode's curves are now drawn from the full sounding cycle at the zoom shown (min/max per pixel
zoomed out, a smooth spline zoomed in) with a thinner stroke (≤ 2.25 px). Look at: a dense wave (many harmonics, high
sync / fold) at high canvas zoom; peaks such as the sync spike now reach their true height. Goldens re-recorded (62):
every view showing a Wavetable face.

## MX.1 · 2026-11-18 · the radial (bubble) menu
A general nested radial menu in `ui` (the Math face will open it from its op symbol in MX.3; nothing in the app opens
it yet). Look at the goldens `tests/ui/golden/radial-{closed,level1,level2,filtered}[@2x].png`:
- level 1: the five categories in a ring around the clicked symbol, on a dark halo; the centre shows the current op (when there is one).
- level 2: hovering a category opens its ops as an arc outward from it (a thin spoke shows the path); the open category
  has an amber rim, the hovered op is blue with its name in a tag outside it, the current op has an amber outer ring.
- filtered: typing ("m") puts the matching ops from every category in one ring, best first and highlighted; categories
  holding a match get the amber rim, the rest dim. Enter picks, Backspace edits, Esc clears the text.
Judge: bubble sizes (categories ~70 px, ops ~50 px at 100 %), the 18 px symbols vs the 12 px names, the halo, the
120 ms grow-and-fade on open. Known: in a window corner too tight for a long arc, its bubbles are clamped inside the
window and may overlap.

## MX.3 · 2026-11-18 · the Math face
The Math module now spawns closed as its face (300 × 194). Look at `tests/views/golden/math-face-{gt,clip,eq}-{1x,2x}.png`
(signals flowing: A a 110 Hz sine, B a 27.5 Hz sine, Out the op's result):
- top: "In A" / "In B" with jacks in the corners and their typed values below (drag, or double-click and type); the
  output scope is the wide box in the middle.
- the op circle: the symbol large (amber), its category small under it; click it for the radial menu (hover a
  category, click an op, or type: "hyp", "!=", ">=" …). One undo step per pick.
- the A (green) and B (salmon) scopes left and right, the output (blue) on top — all from one tap, on one time base
  aligned to A, so the edges line up. A compare / logic op draws the output as a 0 / 1 gate between two rules.
- Tolerance (4 decimals) appears under the A scope only for == and ≠; Oversample sits under the B scope.
Judge: the ~52 ms span (≈ 6 cycles of a 110 Hz A in a 72-unit box) — dense at 1×; the jack dots are markers only (the
real pins stay on the node's edges, see QUESTIONS Q?-MX.3-a); the "==" glyph spacing.

## BR.A · 2026-11-19 · device chain and visualiser fixes
- Device view: modules (EQ, Saturator, Utility, analysers …) show their panel alone — no OVERSAMPLE column, no
  "· 34 devices" in the title (a module's atoms are not devices). Instrument and panel-less groups keep the inspector;
  any group: right-click its title bar → Oversample ▸. Scenes: device-chain, device-meta-spectrum, device-automation.
- A feedback loop through an oversampled part no longer freezes the project: its closing cable turns red (hover: why),
  everything else plays and every display updates. Try the 2026-11-19_19-19-59 project.
- Math scopes: −1 … 1 by default; a bigger signal widens the range over ~0.4 s to what it spanned in the last 5 s, and
  it eases back (~1 s) once that ages out.
- EQ / filter displays: an automated band follows its envelope (solid curve), a modulated band shows the moving
  silhouette on the PHASE and DELAY strips too (eq-mod-ghost).
Judge: the easing speeds of the scope range; whether Saturator / Utility want an Oversample menu on their faces (Q?-BR.A-a).

## BR.D · 2026-11-19 · MIDI editing (paste position, pen lengthening, curved notes under the playhead)
- Clip view: Ctrl+C then Ctrl+V pastes exactly on the copied notes (the insert marker goes to their start); click
  somewhere first to paste there; Ctrl+V again goes after the paste; Ctrl+D still duplicates after the selection.
  The arrangement already pasted at the selection's start (unchanged). A paste overwrites notes of its pitch under
  it (trimmed to their uncovered part, or removed), so copy + paste in place changes nothing (Q?-BR.D-a).
- Draw Mode stroke past a note's end: the note now ends at the pointer as you drag (no jump to the grid cell's end).
- Arrangement / project-patch lanes: a curved (bent / vibrato) note no longer gets a comb of notches where the
  playhead has passed. Strokes in clip previews now always use the segment-normal joins: ends of a few notes differ
  by a pixel of anti-aliasing (6 goldens).
Judge: play over a clip with glides and watch the lane; Ctrl+C / Ctrl+V on a selection.

## BR.E · 2026-11-19 · arrangement follow and audio clip keys
- Follow while playing no longer fights a zoom or scroll: a ruler zoom drag holds the view (it used to flip between
  your view and the playhead's page every frame once the playhead reached the edge); after you zoom or scroll away
  from the playhead the view stays yours; following resumes, at your zoom, once the playhead is in view again.
- `0` and the new `R` (Reverse) with a time range over part of clips: the clips are cut at the range's edges and only
  the part inside is deactivated / reversed (MIDI and audio, across tracks; one undo step). Reverse is also in the
  clip menu. A double-click on an audio clip now leaves the keys with the arrangement.
Judge: play, then drag-zoom in the ruler while the playhead runs; drag a range inside an audio clip, press `0`, then `R`.

## 2026-11-19 · MX.4 · Math face jacks + per-op B defaults
- The closed Math block's In A, In B and Out are real jacks now: drag a cable from any output onto In B (top right) and
  it plugs into B; drag from Out (bottom centre) to another block. Existing cables end on the jacks; a jack lights in
  the cable's colour and rings on hover, as the other ports do. The ports no longer float round the block's edge.
- Any group panel can carry such a jack (element kind `jack`), not only Math.
- Picking an op sets B to that op's useful default while B is untouched: clip / wrap / fold to ±1, × ÷ pow and/nand
  atan2 to 1, the rest 0 (your 2026-11-19 clip-in-a-feedback-loop report). A B you typed is kept.
- 6 goldens math-face-{gt,clip,eq}-{1x,2x}: the jack holes, and clip's B box reads 1.00.
Judge: spawn Math, plug an LFO into In B on the closed face; switch the op to clip in a delay feedback loop.

## 2026-11-20 · BR.G · EQ readable in the Device view; wrapped phase legible
- The EQ's panel is one wide, short row now (controls | response display | band strip), 176 units tall instead of 384:
  at the Shell's default Device view height it shows 1:1 (was ~0.4). Look at a new EQ in the Device view: can you read
  the axis labels and grab the band nodes comfortably? (EQs already in a saved project keep their stored old panel.)
- The response display's small text is a little larger (chips, dB / phase / delay labels 6 units); a short phase strip
  labels only 0°.
- Wrapped phase: where the phase turns faster than once per 8 units of the axis (a 23-stage allpass near its centre) it
  is a shaded band over ±180° instead of a thicket of segments and wrap markers. Goldens: eq-all-views, eq-eight-bands.

## 2026-11-20 · BR.H · Group layout (task/BR.H-group-layout)
- S + drag on an opened group's frame: the frame's top-left stays and every block inside (also ones you dragged away from
  where they first landed) scales with it as one unit through the whole drag; Esc puts it back.
- Blocks in a group keep their place: adding modules, connecting cables (with the Device view showing the group too),
  undo, closing and reopening never move the blocks already there. The frame hugs its blocks — no empty part left where
  they used to be, no runaway growth.
- Select several blocks and drag them into an opened group's frame: they join it in one undo step, shrunk together to
  fit its inside (at most to half size; the group grows beyond that), their wires kept; cables to outside cross the frame.
- The Device view's group panel now shows the modules inside an instrument closed (as panels), as the circuit does,
  instead of their atoms (Q?-BR.H-b). Goldens: device-*, audio-rack, instrument-rack, project-cables*, project-orbit-ports,
  project-vca-panel.

## 2026-11-20 · BR.I · Device view panels at 1:1 (task/BR.I-device-scale)
- No panel in the Device view is shrunk any more: Wavetable, Noise, EQ Band, Spectrogram, Math, Waterfall, Compressor,
  group panels and rack macros all draw 1:1 (engine faces no longer grow either). Open a Wavetable: is its text readable?
- The Device view's height follows the tallest panel in the shown chain when it opens or the chain changes (never below
  the old default 240, at most half the area under the control bar; the free rack's height on top of both).
- Drag the splitter above the Info / Device area: that height is yours (remembered across sessions); chain changes no
  longer move it. Double-click the splitter: back to following the panels.
- Shorter than a panel: the chain scrolls — the wheel over the chain (not over a knob or a circuit canvas, which keep the
  wheel), Shift+wheel sideways as before, and a scrollbar at the chain's right edge. Sockets and chain links stay on the
  visible bottom edge.
- An instrument's mini circuit (Basic Synth) still fits the view (zoom ≤ 1; Ctrl+wheel zooms it) and does not make the
  view taller (Q?-BR.I-a).
- Goldens: audio-rack, instrument-rack, device-automation, device-chain, device-free-rack(-collapsed), device-frozen,
  device-group-panel(-elements), device-knob-curves, device-meta-{bandwave,chain,envelope,loudness,scope,spectrogram,
  spectrum,stereo}, device-path-broken, device-wiring.

## 2026-11-21 · SM.9 · oval panels and fold sections (task/SM.9-fold-panels) 👁
- An oval panel: a `shape` element set to "ellipse" at the bottom of a group's panel makes the block an oval (plate and
  rim drawn as an ellipse). A press in the rect's corners outside the oval no longer selects or drags the block; circle
  panels (VCA dial, Phase Accumulator) now behave the same. The main ports orbit just outside the ellipse.
- Fold sections: a new panel element "Fold" (chevron + title) heads a section: the elements below it, down to the next
  fold. Click it to fold / unfold. With the panel's Fit on, the panel shrinks to its open sections (what is below moves up)
  and the block in the circuit view shrinks or grows from its top-left. Blocks in its band stay; bands below follow its
  band's height. Fold state is saved with the project and is never an undo step.
- Not yet: no Fit toggle in the panel editor (set by code; SM.10/11 use it); the Device view doesn't re-lay out its frame
  on a fold (the panel just draws shorter); an embedded child panel's folds are not saved.
- Goldens (new): panel-folds-folded(-2x), panel-folds-open(-2x), panel-oval(-2x).

## 2026-11-21 · AP.6 · the Arpeggiator's panel (task/AP.6-panel) 👁
- Insert an Arpeggiator on a MIDI track (Create > Insert Arpeggiator): the Device view shows its own panel at 1:1 instead
  of the long list of 254 controls. Top: Arp (Style, Hold, Sync, Rate num / den, Tuplet n : m with Straight / Dotted /
  Triplet, Gate, Groove, Retrigger, Seed, Offset, Repeats ∞, Velocity), Pitch (Unit, Distance, Steps, Shift / Rotate) and
  a live Pattern view. Does it read like a Live device?
- Controls appear only when they apply: switch Sync off (Rate ms), Retrigger Beat (its rate), Unit Ratio (p / q) or
  Harmonics (Base), Style Harmonic Walk (Range / Under / Order), Velocity Fixed (the Fixed knob).
- Three folds under it, folded by default: Glide (Into / Out with a small drawing of the shape, Time, Shape, Bend),
  Pulse (its rows once On), Step Lanes. Opening one makes the Device view taller (unless you set its height by hand).
- Step Lanes: switch a lane on, drag a bar up / down, drag sideways to paint several steps (one undo), Alt+drag or
  double-click: default, drag the white grip after the last step to change the length. Skip / Tie: click a cell to cycle
  Play → Skip → Tie. Hold a chord and play: each lane's current step lights (blue), and the Pattern view shows the held
  notes in the order the pattern plays them with the playing one lit.
- Base shows for Unit Harmonics or Style Harmonic Walk (any panel's show-when condition may now name several sources).
- Known: Rate ms and Decay ms are linear knobs (Q?-AP.2-b). Not checked in the live app (tests and goldens only).
- Goldens (new): arp-panel-default, arp-panel-ratio, arp-panel-walk, arp-panel-pulse, arp-panel-lanes.

## 2026-11-21 · AP.7 · Arpeggiator roll preview + Flatten to Clip (task/AP.7-preview-flatten) 👁
- Put an Arpeggiator on a MIDI track and open one of its clips: what the arp plays from the clip's notes shows in the
  roll as light, thin ghost notes over the chord, with a hollow ring at each start and the glides (Into / Out, ties,
  carried bends) drawn as bends. They update shortly (~40 ms) after a note, knob or tuning edit, computed in the
  background (the roll never waits). Is the look distinct enough from real notes and readable on busy clips?
- The clip box has an "Arp" row (only on a track with an active note device): Ghosts (on / off) and Flatten. The
  Arpeggiator's Pattern view has a ROLL chip (top right): the same switch.
- Flatten to Clip (Arp row, Ctrl+Alt+F in the roll, or the device's right-click menu): the arp's notes are written into
  the track's clips (exact pitches: degrees, or ratios anchored to the original note, which then stays as a greyed
  note; glides as note curves) and the Arpeggiator is switched off, so playback sounds the same. One undo step.
- Known: param automation / cables into the arp are not part of the preview or Flatten; a clip that repeats its loop is
  refused by Flatten (Q?-AP.7-a). Not checked in the live app (tests and goldens only).
- Goldens: new pianoroll-arp-preview; arp-panel-default / -ratio / -walk / -pulse / -lanes moved (the ROLL chip).

## 2026-11-21 · AP.9 · the Arpeggiator in the project patch (circuit) view (task/AP.9-patch-panel) 👁
- The Arpeggiator is no longer a gray box in the circuit: it is drawn as the same panel the Device view shows (every
  chip, menu, knob, fold, step lane and the live pattern), between the MIDI band's tuning block and the instrument. The
  notes cable runs from the tuning block into its left edge and out of its right edge into the instrument.
- Opening a fold (Glide, Pulse, Step Lanes) grows the block downwards in place; the fold state is shared with the
  Device view. Edits are one undo step each, as in the Device view. A cable into an arp param ends on its control.
- General rule: any device whose type supplies its own panel is drawn this way (today only note devices with one).
- Like a closed group's panel it has no title bar in the circuit; is the panel recognisable enough without one?
- Golden: new project-patch-arp (Glide open). Not checked in the live app (tests and goldens only).

## 2026-11-21 · AP.10 · the Arpeggiator's resolved pattern and bend view (task/AP.10-pattern-bends) 👁
- The Arpeggiator panel is wider (960) and its Pattern view is twice as big: it now shows the WHOLE cycle the arp plays
  from what you hold (or the last notes you held; nothing yet: one reference note, captioned). Held notes are solid;
  what Distance / Steps, the Pitch unit, Harmonic Walk and Layers make of them is translucent with a dotted outline and a
  small label (+7 degrees, h11, 3/2). Each note is drawn as it bends: its Into glide, the hold, its Out glide. The
  playing note glows. Does it read at a glance, and are the labels legible at 1x?
- Glide is open by default. Into and Out now each have their own Time (ms, or a note fraction with Time Sync), Shape and
  Bend; "Offsets in cents" switches both offsets to cents. Sound defaults are unchanged (both Off).
- The new Bend view (middle of the Glide section) draws one step large: where it comes from (previous step / offset),
  the Into curve, the hold, the Out curve to the target, with the times written under it and the gate's end marked.
  Drag the dot on the note sideways (that side's time), the end dots up / down (the offsets, whole units or cents),
  Alt+drag up / down (the bend). One undo step per drag. Previous / next steps are drawn a nominal whole tone away
  (their real pitches are in the Pattern view).
- Off step lanes are dimmer (review L13); the Glide toggles are labelled (Time Sync, Offsets in cents; review L12).
- Known: not checked in the live app (tests and goldens only).
- Goldens: new arp-panel-walk-chord, arp-panel-degrees-bends, arp-panel-bend-view; arp-panel-default / -ratio / -walk /
  -pulse / -lanes moved (the wider panel, the resolved pattern, the Glide section).

## 2026-11-21 · SM.10 · the Sampler's closed face (task/SM.10-closed-face) 👁
- A Sampler in the circuit is now an oval (152 × 84): the sample's waveform (from Start to End) in a dark well, a thin
  region strip under it, and while notes play a glowing vertical playhead per voice where each one reads. Empty, it
  says "drop a sample". Below the waveform three label-free mini knobs: Transpose, Filter (frequency), Volume.
- The small chevron at the bottom of the oval expands the Sampler: the settings from SM.3 (Sample | Filter | Env | LFO
  tabs) appear under the oval and the block grows downwards in place (a rectangle while open); click it again to close.
  It is view state (no undo step), shared with the Device view.
- The knobs are the Classic set in every mode for now (Granular's Position / Size / Density come with SM.6); no Filter /
  LFO on switches yet (SM.11). Are the mini knobs readable without labels? Is the waveform contrast right?
- Goldens: new sampler-face-empty / -sample / -voices at 1x and 2x. Not checked in the live app (tests and goldens only).

## 2026-11-21 · AP.11 · Arpeggiator glide Time as a % of the note (task/AP.11-bend-time-pct) 👁
- Into / Out each have ONE Time knob now: % of the note's sounding length, 0 – 200 %, default 25 %; it reads "25 %".
  The knob is mildly tapered (100 % sits at about two thirds of its travel) so 0 – 100 % gets most of the throw. The
  Time Sync buttons and the ms / fraction knobs are gone. Is the taper right, or should it be linear?
- Into and Out now ADD (each a bend in cents on the note), so they may overlap: no more squeezing both into the note.
  Into above 100 % is still gliding when the note ends; Out above 100 % starts before the note (it begins partway).
- Bend view: Into's time is dimensioned above the plot ("In 25 %"), Out's below ("Out 50 %"); the time handles sit on
  the curve; the view widens to show an Into past the note's end / an Out begun before its start, drawn faint.
- Known: not checked in the live app (tests and goldens only).
- Goldens moved: arp-panel-bend-view (now overlapping, Into 120 %), arp-panel-degrees-bends, arp-panel-walk (default
  25 % times), project-patch-arp (the Time knobs).

## 2026-11-21 · SM.11 · the Sampler's expanded panel + waveform editor (task/SM.11-expanded-panel) 👁
- The chevron, or a double-click on the oval's waveform, now grows the Sampler in place into a 340-wide panel: the oval
  stays top-left; beside it the mode row [Classic | 1-Shot | Slice] and the Root field; under it a large editor of the
  whole sample; then fold sections Sample (open), Warp, Slices (only in Slice mode), Envelope, Filter, LFO.
- Editor: Start / End are lines with flags under the waveform (drag either); outside them the waveform is greyed. In
  Classic the loop is a bar along the top (drag its ends, or its body to move it), its crossfade shaded before both
  ends. One-Shot / Slice fades are shaded ramps. Slice lines are numbered: double-click the waveform to add one, drag
  one, double-click a line to remove it. The ruler reads seconds with warp Off, beats otherwise; in Beats … Complex Pro
  the warp markers sit on it as pins (double-click the ruler to add one at the beat it reads, drag it along: that beat
  falls there in the sample). Every drag / double-click is one undo step.
- Root: "261.63 Hz", or with the ID cell the nearest pitch of the track's tuning and the cents left over ("A3", as the
  piano roll names keys; "7\31 3 +4.0¢" in 31-EDO). Click it to type Hz or a name with cents ("C3 +50c").
- The Filter and LFO headers have an on / off switch beside them (they start off, as before).
- Not there yet: the Granular section and the mode row's Gran cell (SM.6 / SM.13: no granular params on main yet);
  slicing by transient / beat / region and Slice to Notes (SM.12). Not checked in the live app (tests and goldens only).
- Is the editor's density right at zoom 1 (labels at 5.5 px)? Should a single click on the waveform do anything (it
  moves the block today)?
- Goldens: new sampler-panel-classic / -oneshot / -slice at 1x and 2x; sampler-face-* unchanged.

## 2026-11-21 · SM.13 · the Sampler's Granular section + grain dots (task/SM.13-granular-face) 👁
- Gran mode (the mode row's 4th cell): the expanded panel shows a Granular section (Warp hides): Grain Mode
  (Classic / Loop / Cloud), Shape, Grains, Freeze, Harmonic, then Position, Scan, Size, Spray, Pitch, Pan, Density (Loop /
  Cloud only), and a row of ratio chips (n/d): click one to type "3/2" + Return, its × removes it, + adds the next
  whole number. All one undo step each; the ratios dim while Harmonic is off.
- The grain region is drawn on the editor's waveform and on the closed oval: a lit band from Position, one grain wide,
  the spray shaded around it. Drag its body (Position) or its right edge (grain size).
- Live grains show as glowing dots (size and glow by level, height by pan) in place of the playheads.
- Closed, the three mini knobs become Position · Size · Density in Gran mode.
- Not checked in the live app (tests and goldens only). Are the dots readable at zoom 1 with 16 voices × 16 grains?
  Should pan map to height, or should all dots sit on the centre line?
- Goldens: new sampler-face-grains / sampler-panel-gran at 1x and 2x; no existing golden moved.

## AR.2 · arpeggiator glide: draw it on the note (2026-11-23)
- "Glide doesn't do anything" was the step lanes' Glide lane: it only scaled Into / Out, which are off by default.
  Now it is a slide per step: switch the Glide lane on, paint a step, and that step glides in from the previous one
  (Into Time sets how long). Glide through a clip and from the keyboard was working and is now tested end to end.
- Glide section: one big view of a note between its neighbours. Drag the note's left end (head) down / up: it starts
  that far off and glides in (snaps to the Pitch unit's steps; Shift = free). Drag it sideways too: how long. Drop
  the head on the "prev step" ghost: it glides from the previous step. The right end (tail) does the same for the
  glide out / "next step". Drag the middle of a curve: its bend. Double-click an end: off. Click a ghost: on / off.
- The same drags work on any note in the Pattern view (top right).
- Left of / right of the view: Amount and Time knobs per side that follow the drags, and Curve | S | Spring chips.
  Gone: the Off / Previous / Offset chips, the Shape menu, the Bend knobs, "Offsets in cents".
- Not checked in the live app (tests and goldens only). To judge: is "drop the head on the ghost" findable, or do
  you want a small Prev / Next switch as well? Is S worth keeping next to Curve and Spring? With the Glide lane on,
  Into / Out glide only on painted steps: right, or should unpainted steps keep the full glide?
- Old projects: arp glide settings are not converted (no compatibility).
- Goldens re-recorded: arp-panel-walk, arp-panel-lanes, arp-panel-degrees-bends, arp-panel-bend-view,
  project-patch-arp.

## AR.4 · arpeggiator: step lanes and panel pass (👁)
Open an Arpeggiator's panel (Device view, or its block in the project patch).
- Step Lanes: every lane is a row across the whole panel. Off = just its name with a switch; switch it on and it
  opens (Velocity / Gate / Glide / Chance 44 px, Transpose 96 px). Steps are ≈ 26 px wide, a tick every four.
- Transpose is a grid: one row per degree, 0 in the middle, octave (equave) rows ruled. Click a row; drag past the
  top / bottom to go beyond ± 7 (the grid then shows whole equaves). Each step shows its number.
- On any step: wheel = fine (1 % / 1 step), Shift+wheel = 10 % / an equave, double-click = type a value,
  Alt+click = default. Hovering shows "step 5 of 16" and the value under the lane's name.
- The three dots after a lane's name (or right-click the name): Reset, Randomize, Shift Left / Right, Reverse,
  Copy to another lane. Right-click on a step is still the automation menu.
- Rate is one box: click for 1/1 … 1/128 (or wheel), Straight / Dotted / Triplet chips next to it. The small "n:m"
  chip shows the raw numbers (3/16, 5:4 tuplets) instead.
- "Vel Retrig" is now a switch "Decay restarts — On retrigger"; Retrigger's Beat rate is labelled "Every".
- Not checked in the live app (tests and goldens at 1x and 2x only). To judge: is 44 px enough for Velocity / Gate?
  Is double-click = type right (it was reset)? With everything on and Glide open the panel is ≈ 760 px tall and the
  Device view does not scroll it: fold Glide, or should the Device view scroll tall panels? The Pitch block has an
  empty row at the bottom until AR.3 puts Layers there.
- Goldens: arp-panel-* (all), arp-panel-lanes-2x (new), project-patch-arp, project-node-menu-midi.

## AR.3 · pulse: a polyrhythm you can see and click
Arpeggiator → open the **Pulse** fold → **On**. Try:
- Hold a JI chord (8:9:10:12) with **Auto** on, Cycle 1 / 1: each note pulses at its harmonic per bar (rows read h8, h9 …);
  the lines join the pulses that land together, the lit dots and the playhead follow playback.
- Hold plain notes (or switch Auto off): every note uses its row's division. **Drag a row sideways** (or wheel) to change
  it (÷1 … ÷64); **click a dot** to mute that pulse; **Shift+drag** a row to shift it against the others (offbeats,
  flams); **right-click a row** (or the dots at its right end) for Euclid k of n, Rotate, Invert, All On, Reset.
- Cycle 3 / 4, 1 / 2, 2 / 1 … changes how long the whole figure is; it follows the time signature.
- Layers moved to the bottom of the Pitch block (they work in both modes).
Is the row order (lowest note at the bottom) and "rows without a note dimmed" the right read? Open choices: Q?-AR.3-a.

## SM.17 · Sampler panel pass: radial choices, Warp beside the oval (👁)
Drop a sample on a MIDI track, open the Sampler (chevron under the oval, or double-click its waveform).
- **Closed face**: the three knobs are named (Transpose · Filter · Volume; Granular: Position · Size · Density); with no
  sample it says "Drop a sample here".
- **Beside the oval**: mode cells (Classic | One-Shot | Slice | Granular), Root, then **Warp**: a pill; click it and the
  seven modes open in a ring around it (the Math module's menu). Click one, or Up / Down + Enter, or just type ("tex",
  Enter). Sample BPM shows beside it once warp is on. In Slice the row is two cells, Off | Re-Pitch; Granular has none.
- **Warp section**: only there for Beats / Tones / Texture / Complex Pro, open, with only that mode's knobs.
- **Cells instead of drop-downs**: Loop (Off | Forward | Ping-Pong), Plays (Trigger | Gate), Transient Loop, Grain Mode.
  Grain Shape is a small radial pill. Slices and Granular are open when you enter their mode.
- **Editor**: pressing or dragging anywhere on the waveform editor no longer moves the block; hover a line / flag / the
  loop bar / a slice / a marker / the grain region and the info view names it, with a resize or move cursor.
- Live check done in the running app (worktree build, scripted input): every mode, every warp choice by pointer / keys /
  typed filter, fold / unfold, drags of Start flag, End, loop end, a slice line, a warp marker, the grain region.
  Not driven live: loop start / loop body, the grain's size edge, the wheel on the pill (covered by a test).
- To judge: the ring covers the mode row and Root while it is open (it is centred on the pill, as asked) - fine, or
  should it open beside the panel? Is "Plays: Trigger | Gate" the right wording? Mini-knob names are 6 pt: readable at
  zoom 1.5 in the project patch, small in the Device view when the expanded panel is scaled to fit. Wheel on the pill
  works in the Device view / panel window only (on the canvas the wheel scrolls the canvas, as for every knob).
- Known, not changed here: a Sampler saved before this keeps its old panel (no migration); loop bar can reach past End;
  the Device view scales the tall expanded panel down instead of scrolling.
- Goldens: sampler-face-* and sampler-panel-* (all 16 re-recorded), new sampler-panel-warp(-2x), sampler-panel-radial.

## WF.1 · Clean waveforms everywhere, zoom to the samples (👁)
One renderer now draws every sample waveform (arrangement clips and their tiles, project patch lanes, audio clip view,
Sampler well and editor, browser preview).
- **Sampler**: the stepped blob is gone. A short sample is drawn from its samples at every size (the 0.6 s test sample
  shows its cycles). In the editor: **wheel = zoom about the pointer** down to single samples (the curve through the
  samples, a dot on each from about 8 px per sample), **Shift+wheel = scroll**, **drag the ruler** sideways to scroll and
  up / down to zoom, **double-click the ruler** (or the strip under the waveform) for the whole sample. Handles, slices,
  markers, loop, grain region and playheads follow the view; a Start / End flag out of view waits at the edge; a handle
  dragged past the edge scrolls the view. Stereo samples show two lanes in the editor (one merged lane in the oval).
- **Audio clip view**: same wheel / Shift+wheel; the **time ruler** drags the view and double-click fits. Zoomed in, the
  peak / RMS body cross-fades into the signal itself (16 → 8 frames per px), then the curve and dots.
- **Arrangement**: zooms in until samples are dots (the limit was a third of a pixel per sample).
- Edges are antialiased everywhere (no 1-px stairs); a slow wave is one unbroken stroke instead of dashes.
- Live check done in my own instance (scripted input, screenshots at each zoom): Sampler editor, audio clip view and
  arrangement, whole file → single samples, on a 2 s drum loop and a 0.6 s one-shot. Found and fixed there: the clip
  view's fades were drawn at the display's edge when zoomed.
- To judge: (1) the closed Sampler well shows a faint moiré on a tone whose cycle is about 2 px wide (it is the true
  min / max per pixel; the old picture was a solid, stepped body) — keep, or draw the well as a body? (2) a 1-px line
  at a shallow slope "ropes" between two pixel rows — thicker line (1.25–1.5 px)? (3) the arrangement's ruler repeats
  the same label when zoomed past 1/64 notes; (4) the arrangement's deepest zoom is 640 px per sample at 120 bpm (it has
  to reach 32 px per sample at slow tempos): cap by the tempo instead?
- Not done: edge-scroll while dragging in the audio clip view; pinch / keyboard zoom in the two editors.
- Goldens: all 28 with a waveform re-recorded (arrangement-audio / -takes / -comp, clip-view-audio, audio-clip-warp-*,
  browser-*, project-patch-lanes, sampler-face-*, sampler-panel-*), waveform-lod redrawn (a row per regime, a split row
  across each boundary).

## WF.2 · Every other curve display, and WF.1's leftovers (👁)
Every curve now goes through one antialiased path (`pq/ui/lines.h`: `strokePolyline`, `strokeSeries`, the coloured
strokes; a face calls them through the painter). What to look at, at 100 % and 200 %:
- **Sample waveforms** (arrangement, clip view, Sampler, browser): a thin stroke is the same line as everywhere else — a
  1 px core and a soft 0.75 px edge — so it no longer thins and swells along a shallow slope; dense bodies keep their
  exact edges. A tone of about 2 px per cycle is drawn as its envelope instead of a moiré (a little of the beat can
  remain: up to about a fifth of the height). The lines are heavier than WF.1's: judge the weight.
- **Glyphs and corners**: every face polyline with a hard corner (the wavetable's saw / square / pulse cells, envelope
  peaks, band-type icons) has even-width mitred or bevelled joins; they were pinched. The double-saw glyph reads heavier
  (closer to an "M"): say if the old lighter look was wanted.
- **Envelope**: one line through the four segments (the peak is a point, no notch), a point per px at any zoom.
- **Wavetable**: the frame stack and the voices' frames are traced like the sounding frame (no facets at 200 %, no
  aliasing zoomed out); dashed curves (draw mode, fitted nodes) are real dashes, not beads.
- **EQ / filter response, transfer curves, curve editor, dial popup, arp bend**: smooth at any size; corners land on
  their handles; an EQ node on a steep flank slides instead of stepping.
- **Analysers**: Band Levels, the loudness traces, scope trails and circuit probes draw one column per px when denser
  than the pixels (no more self-overlapping translucent lines) and a spline when sparser. The Waterfall's ridge and
  wireframe are antialiased; Stereo Image's position line and the Phase Scope's curve are joined strokes.
- **Arrangement rulers** zoomed in: bar.beat.sixteenth labels stop at the sixteenths (1/32 and 1/64 lines keep their
  ticks); when no labelled line is in view the sixteenth the view is in is named, dimmed, at the left. The time ruler
  goes on below a second (0:10.05 … 0:10.07292).
- **Audio clip view**: zoomed in, a marker or brace held past the display's side scrolls the view under it.
- **Sampler**: the Loop cells are wider ("Ping-Pong" has room).

Per display (how it was drawn → what was wrong → what changed):
| Display | File | Was | Now |
|---|---|---|---|
| Sample waveforms (draw + tiles) | ui/waveform.cpp | column profiles, 1 px box strokes: roping; moiré near 2 px per cycle; tile raster 3.6× slower than before WF.1 | thin columns get the line's feather; alternating half-cycle columns filled to the envelope; raster row by row |
| Wavetable sounding frame | meta/wavetable_face.cpp | clean; re-traced on every paint | points kept until the frame / width changes; a point per px |
| Wavetable frame stack, voice frames | same | every 2nd … 64th value: ≤ 129 points (facets from 200 %), plain decimation zoomed out | traced like the sounding frame |
| Wavetable draw mode / nodes (dashed) | ui/face_painter.cpp | a two-point ribbon per piece of a dash per segment | one ribbon per dash |
| Face glyphs, any polyline with a hard corner | ui/face_painter.cpp | chord normals: pinched, notched corners | strokePolyline (mitre / bevel) |
| Envelope | meta/envelope_face.cpp | 40 chords a segment at every zoom, four separate ribbons | a point per px, one polyline, hot segment over it |
| Oscilloscope trace, beat mode | meta/scope_face.cpp | spline at 2 points per px / envelope columns | clean, unchanged |
| Oscilloscope trails | same | 256 point samples, straight chords | min / max pairs, strokeSeries |
| Band Levels | meta/band_wave_faces.cpp | fill quads written in place; up to 14 columns per px as a ribbon | gradientBand; strokeSeries |
| Waveform (meta) | same | own feathered strip with a colour per vertex | clean, left |
| LUFS tank trace, Loudness History | meta/loudness_faces.cpp | 600 … 1800 points over 50 … 270 px, translucent | painter series |
| Stereo Field | meta/stereo_faces.cpp | joined runs | clean |
| Stereo Image | same | position line: a ribbon per segment; ribbon: a quad per row | line joined (a colour per point); the ribbon is left (a band plot: its rows are the data) |
| Phase Scope curve | same | a ribbon per segment | joined, a colour per point |
| Waterfall ridge, wireframe | meta/waterfall_face.cpp | a bare quad per segment: no fringe, no joins; points ignored the zoom | gradient stroke through the painter; points follow the zoom, the ridge one per px. The terrain's silhouette is left (a filled mesh) |
| Spectrum, analyser overlay, noise trace | devices/spectrum_plot.cpp, meta/noise_face.cpp | one point per px | clean |
| Curve editor, dial popup, arp bend | panel/curve_element.cpp, rich_elements.cpp, arp_elements.cpp | 64 / 64 / 96 equal steps, corners between samples | a sample per px and one at every corner |
| Transfer (compressor, saturator) | panel/transfer_element.cpp | 128 points, straight chords | series (spline when sparse) |
| Response: magnitude, phase, delay | panel/response_elements.cpp | 768 points × 3 ribbons on every analyser frame; node from the nearest point | series (a simplified ribbon); node interpolated. Left: the frequency grid ignores band centres (a Q above ≈ 50 is quantised) |
| Math scopes | panel/trace_element.cpp | two glow passes at alpha ≤ 4 / 255 | no glow passes |
| Circuit probe | circuit/probes.cpp | dense: a 1 px rule per column and a midline | strokeSeries; the bool trace as thick as the UI scale |
| Automation envelope | arrangement/automation_paint.cpp | dense: a plain rect per column | antialiased columns. The line itself is left (see the question) |
| Arp pattern glides | document/note_pattern.cpp | 16 points per shaped glide | left (≤ 5 px chords at 200 % under a 6 px stroke) |
- Live check (my own instance, scripted, isolated settings and autosave folder, no audio device): the device view's
  faces at 100 % and 200 %, the arrangement and time rulers from bars to 10 µs. Not seen live: moving traces (no audio)
  and sample waveforms (no way to load a file by script); those are judged from the goldens (138 views goldens and
  waveform-lod re-recorded, each compared with the old one).
- Seen there, not mine: a scripted `quit` with unsaved edits waits for ever in the native Save dialog; one run ended
  with an access violation after `discard` + `quit` (not reproduced in three more runs).

## 2026-11-24 · OP.2 · meters and visualisers at 30 Hz (task/OP.2-animation-rate) 👁
- Meters, visualiser faces, analysers, modulation rings and cable glow redraw on one shared 30 Hz tick (33.3 Hz on a 100 Hz display); Preferences → Display → Meter & Visualiser Rate: 30 Hz | 60 Hz (50 Hz on a 100 Hz display). The playhead and drags stay at the display's rate.
- Look at: are the scopes / spectrum fluid enough at 30 Hz? Do meters fall as before? Not looked at live beyond frame counting.

## 2026-11-27 · SX.1 · the radial menu hosts controls (task/SX.1-radial-controls) 👁
- `ui::RadialMenu` items can now be knobs, sliders, chip groups and toggles that edit a value and keep the menu open
  (pick leaves still pick and close). Goldens `tests/ui/golden/radial-controls*.png` (1x, 2x): a clip-like menu with
  Gain / Detune knobs pinned on top (Detune disabled), mode chips left and right (Beats chosen, its sub-ring open with
  a Grain slider and Preserve chips), a Transpose knob pinned below, Reverse on, a Fade In slider; and the Transpose
  knob's typed entry.
- Decided: knob double-click = typed entry (the plan says so; the panels' knobs reset on double-click), Alt-click
  resets; a slider's double-click resets. Pins are preferred angles: a crowded side spreads its neighbours rather than
  growing the ring. Sub-ring bubbles keep MX.1's one size per depth.
- Look at: ring 0 is large with three knobs (≈ 420 px across for 11 items); is the knob size (2× a leaf bubble) right?
  Not seen in the app: nothing opens a control menu until SX.2 (headless goldens only).

## 2026-11-27 · SX.3 · the waveform shows what plays (task/SX.3-waveform-truth) 👁
- Audio clips in the arrangement (and the project patch lane windows) draw their waveform multiplied by the clip's
  gain, fades (their curves) and crossfades, by the clip player's own law; the grey fade shading is gone (curve line and
  handles stay). A fade-out a crossfade replaces is no longer drawn (it never played).
- Warp markers now bend the arrangement's waveform as they do in the clip view.
- The small grey badge text is replaced by a tag: "WARP · Beats  +3 st" (amber), "RE-PITCH" (teal), an Off clip's
  "+7 st  Rev" / "REV" (violet), on a dark pill; nothing on a 1:1 clip; a corner mark when it does not fit. The gain
  dB readout is gone from the title (the waveform shows it; see Q?-SX.3-a).
- Look at: goldens `arrangement-audio-warp` (new), `arrangement-audio`, `arrangement-takes`. Is the tag legible enough
  at the default height, and are the colours distinct from the clip colours? Not looked at live.

## 2026-11-27 · SX.2 · the clip menu (task/SX.2-clip-menu) 👁
- A selected audio clip shows a small round button at the right end of its title strip (hidden when the clip is
  under ~36 px); a press opens the radial clip menu around the clip. Also Ctrl+Space (first selected audio clip) and
  the clip context menu's "Clip Menu…". Goldens: `arrangement-audio` (the button), `clip-menu-off`, `clip-menu-beats`
  (Beats' sub-ring open); SX.3's tag (and its corner mark) now ends left of the button on a selected clip.
- Layout: Gain / Detune on top, Transpose below with stp / ¢ / n/d unit chips, Off / Re-Pitch left, Beats … Pro right
  (each opens its settings), Fade In / Out sliders (Alt-drag: curve), Reverse, and a Tempo bubble whose sub-ring holds
  BPM, :2 / ×2 and Loop — moved off ring 0 to keep the menu compact (it was ~720 px across with them).
- Decided: the menu edits the clicked clip only (the panel's rule), also with several clips selected. The unit chips
  re-express the transpose (¢ exact; stp the nearest degree; n/d the nearest ratio with denominator ≤ 32); a knob drag
  in n/d snaps to ratios with denominator ≤ 16. "No Loop" replaces the panel's "Off" in Beats' sub-ring (it sat
  next to the warp Off). Disabled where the panel greys / hides (mode settings outside their mode).
- Look at: the button's glyph (a disc with four dots); the ring is still ~480 px across and moves away from a clip
  near the window's corner. Seen live in a pqdaw I launched (open, Gain drag, Beats sub-ring).

## 2026-11-27 · SX.4 · time-stretch clips draw their rendered audio (task/SX.4-rendered-warp) 👁
- Beats / Tones / Texture / Complex / Complex Pro clips in the arrangement (and the project patch view's lanes) are now
  drawn from their actual render (warp, transpose, markers, the mode's settings), so Beats + transpose shows its
  re-triggered slices; Off and Re-Pitch keep the source peaks. Gain and fades stay live on top (no re-render).
- After an edit the render follows ~150 ms after you stop (background thread); meanwhile the previous render (or the
  source) is shown with a dashed amber line along the bottom of the clip body.
- Look at: golden `arrangement-audio-rendered` (Beats +7 st beside its Off copy). In the app: change a Beats clip's
  transpose and watch the swap; is the dashed "rendering" line subtle enough / visible enough?
## SX.5 · Clip menu as a compact popup around the clip (👁)
- The clip menu is now two bands hugging the clip (never over it), centred on where it was opened (the button / the
  right-click; Ctrl+Space: the clip's visible centre), each on a menu panel. Above: the warp modes in one row
  (Off · Re-Pitch | Beats · Tones · Texture · Complex · Pro) and directly above them the chosen mode's settings (no hover
  sub-rings). Below: Transpose (+ stp / ¢ / n/d), Detune, Reverse, BPM, :2 / ×2, Loop in one strip. Gain and the fades
  are gone (the clip's handles edit them). Goldens re-recorded: `clip-menu-off`, `clip-menu-beats`.
- How: a general `RadialLayout::Bands` of the same `ui::RadialMenu` (same controls, bindings, gestures, painting;
  chips / toggles become label-sized pills, knobs a ≥ 32 px disc). Math and panel radial menus keep the rings (their
  goldens unchanged). A band that does not fit its side moves beyond the other band; otherwise clamped on screen.
- Look at: the lower strip is ~550 px wide (wider than a short clip; clamped at the window's left edge in the goldens) —
  splitting it into two rows (Transpose · Detune · Reverse / BPM · :2 ×2 · Loop) is a one-line change per item
  (`RadialPlace::below(1)`) if you prefer it taller and narrower. Seen live in a pqdaw I launched (button → popup).

## 2026-11-27 · SX.6 · the clip popup shows whenever one audio clip is selected (task/SX.6-popup-on-select) 👁
- No button and no "Clip Menu…" context entry: select exactly one audio clip (click, arrows, Tab…) and the popup is
  there, centred on where you clicked it, and it follows the clip (scroll, zoom, track height, moving it). It hides while
  any drag runs (move, resize, fade / gain handles, range, automation, ruler loop / locator) and comes back on release;
  it closes for several clips, a MIDI clip, nothing, or the clip deleted.
- Modeless: a click beside it does what it would do without it (no swallowed click); Delete, Ctrl+C / D, the arrows,
  Space go to the arrangement. Only a typed entry (double-click Transpose / BPM) takes the keyboard, and gives it back.
  Esc hides it until the selection changes (a second Esc deselects); Ctrl+Space toggles it.
- Look at: whether it showing on every single-clip click feels busy over neighbouring tracks (it covers parts of the
  rows above / below the clip; Esc or Ctrl+Space hide it).

## 2026-11-27 · GV.1 · Granular: grain lens, grain stream, controls under what they shape (task/GV.1-grain-visuals) 👁
- Gran mode's settings now read top to bottom as *where* → *what one grain is* → *how grains flow*: Source knobs
  (Position, Scan, ± Time, Freeze; Gain at the right) act on the region drawn in the waveform above (which now shows a
  Scan arrow / a Freeze pin, and is as wide as a grain really reads: size × pitch ratio).
- Grain lens: one grain — its window in amber, the actual sample at Position inside it, multiplied by the window.
  Transpose up and the wave packs tighter (it reads more sample into the same length). The five shapes are glyph cells
  in its corner. Drag sideways = size, up / down = transpose. Size / Transpose / Detune sit right under it.
- Grain stream: the grains over time exactly as the engine spawns them — spacing (Density, or one per period in
  Classic), height = pitch (harmonic ratios, pitch spray), colour = pan (blue left, amber right), dashed = skipped
  because all Grains were busy ("46% skipped" in the corner). Below it the windows' sum: flat = smooth, dips = gaps.
  Drag sideways = density, up / down = pitch spray. Density / ± Pitch / ± Pan sit under it.
- Position now scrubs while a note plays (it used to be read only at the note's start).
- Look at: whether Gain belongs in the Source row; the stream's busyness with big harmonic lists.

## RT.3 · Audio From (record from a track): choosers and the circuit's Audio In (👁)
- Mixer view (Ctrl+Alt+M), an audio track: Audio From (Ext. In / Resampling / No Input / the other tracks with their
  colour) over the channel (Ext. In: 1, 2, 1/2 …; a track: Clips, its devices, rack chains, Mixer), then Monitor.
  Golden: `mixer-audio-in`.
- Arrangement header, an audio track: Audio From | channel on its third line, Monitor on the fourth (sends below).
  Golden: `tracks-audio-in`. Many arrangement goldens now show "No Input" there.
- Circuit: each audio lane has an "Audio In" chip at its top-left (Ext. In 1/2 / No Input; bare when a cable feeds it).
  Drag any audio output onto it, a mixer's out too; click it for the same menu. Golden: `project-patch-audio-in`.
- Look at: the chip's size at normal zoom (small: lane-chip height); the header's sends moving down two lines on audio
  tracks (Q?-RT.3-a); the cable is dim until RT.2 lowers it.

## BR.J · bug batch 2026-11-27 (👁)
- Arrangement, stopped: the playhead line now stays in the lanes where the transport rests (where playback stopped or
  a click put it), as the clip view's roll already did. Before, a click on a clip moved the transport, but only the
  ruler's triangle showed it, and the clip popup covered that. 88 goldens re-recorded (a 1 px line at tick 0).
- Warped clips: the "WARP · Beats  +12 stp" tag (and a missing clip's "Missing") no longer leaves fragments behind the
  moving playhead. Test: partial repaints equal full ones.
- Sampler › Granular › Stream: the plot no longer re-zooms in steps (it jumped 250 → 100 ms at 35 Hz). The span is
  at least 250 ms (Loop / Cloud) and grows smoothly below 14 Hz, so the label shows odd values ("183 ms"). The grains
  and their skips are now the kernel's own. Goldens: `sampler-panel-gran(-stream)(-2x)`.
- MOS circle: "reset intervals" is now a permanent button in the bottom-left corner. It is dim until a degree is
  altered, then clears the alterations in one undo step. Goldens: `mos-circle-*`, `mos-wheel-popover*`,
  `project-patch-tuning*`.
- Look at: whether the stopped line should be dimmer than the playing one, and whether "reset intervals" should also
  reset the generator / mode (Q?-BR.J-a).

## RT.4 · condensed track header (2026-11-28)
- Volume + pan now sit under the track name; an audio track's Audio From + channel under them, a MIDI track's /
  group's tuning chip there instead. Toggles, output and Monitor are in the right column; sends from the 4th line.
- New tracks are 68 px tall (three lines show); returns default to 40 px (title + volume / pan). The header is 280
  px wide (was 290); the title bar is wider (170 px at the top level).
- In automation mode (A) the parameter chooser takes the input / chip line.
- Look at: tests/views/golden/tracks-audio-in.png, tracks-mixer.png, automation-mode-over-clips.png.

## 2026-11-28 · BR.K · task/BR.K-bugs-1128 (bug batch: meters under solo, stereo in instrument groups, Out of Group, dead-end marker)
- Mixer meters: a track muted by another track's solo (or muted itself) still shows what it plays; you just don't hear
  it. Same as Live.
- A Sampler's pan spray (any stereo signal) now stays stereo through the Envelope and Wavetable in an instrument group.
- Take Out of Group / dragging a block out of a group keeps the topology: a block at the group's head moves before the
  group (notes → Sampler → the group, which becomes an audio group); at its tail it moves after the group. Dragging it
  back in right before / after the group restores the old wiring.
- Project patch: a tiny amber "!" next to a group's In when audio arrives there but nothing inside reads it, and next to
  its Out (opened group) when nothing reads the group's output. Hover: "Nothing reads this input — the audio stops
  here." No goldens moved (none of the scenes has such a dead end).
- Look at: the "!" placement and size at your usual zoom; whether explicitly muted tracks should keep metering (they do
  now, as in Live); Q?-BR.K-a (a block leaving at the head while other blocks also read the group's In).
## FD.2 · lane cables: Lanes / Merge / Unpack / Pack (2026-11-28) (👁)
- Circuit, Tab: four new modules. **Lanes** fans a stereo signal out to 2 / 4 / 8 / 16 lanes (the chip on its face),
  **Merge** sums them back to stereo, **Unpack** gives each lane its own output jack, **Pack** takes one input jack per
  lane. Anything between Lanes and Merge runs once per lane: try Lanes 8 → Delay Tap → Merge with a Pack of eight
  different values cabled into the tap's Time.
- A lane cable is drawn as a wide ribbon with its lane count on a small badge. Goldens: `lanes-cable`,
  `lanes-face-lanes`, `-merge`, `-unpack`, `-pack`, `-unpack16`.
- A lane cable into a mixer, a Utility, a Noise / Sampler, or into a Merge / Unpack set to another N turns red; hover it for the reason ("8 lanes into a stereo input: merge the lanes first"). A stereo cable and a lane
  cable into one block: the second one turns red.
- Look at: whether the ribbon + badge read at your usual zoom (the badge hides on short cables); the faces' size and
  the chip; Unpack / Pack at 16 (two rows of jacks). Known gaps (Q?-FD.2-b): an EQ in L/R or M/S mode and the
  Compressor / Limiter read only the first two lanes; Noise on a lane cable is the same noise on every lane.

## FD.3 · Spread: a different value per lane (2026-11-28) (👁)
- Circuit, Tab, "spread": a source module whose one output is a lane cable (2 / 4 / 8 / 16 lanes, the same chip as
  Lanes). Its face is a line with two handles, **Min** and **Max**, and one tick per lane between them; drag a handle
  and the ticks follow. Cells under it pick the shape: **Even**, **Random** (a `#seed` cell appears: click it to
  reshuffle) and **Scatter** (for delay lengths: no two lanes in a simple ratio). Golden: `spread-face`.
- Try: Lanes 8 → Delay Tap → Merge, then drag a cable from the Spread's output onto the Tap's Time slider: eight
  different delay times. The Spread takes the lane count of the cable it meets (cable it to a Tap on 4 lanes and it
  becomes 4). Into an LFO's or a Phase Accumulator's Phase it gives a phase per lane.
- Look at: whether the ticks and handles read at your usual zoom; the size next to the Delay Tap; whether Min / Max
  as plain 0 … 1 numbers are what you want (a cable into the Tap's Time adds knob travel, not seconds: Q?-FD.3-c),
  or whether the module should have a unit / range choice; whether the seed needs typing.
## FD.4 · Matrix + Math "Soft Clip" (2026-11-28) (👁)
- Circuit, Tab, "matrix": a small module for a lane cable (put it between Lanes and Merge). **Mix** 0 keeps the lanes
  apart, 1 mixes them fully (Hadamard); every setting keeps the energy, so Lanes → Delay Tap → Matrix → VCA → back into
  the Delay Tap is a reverb-like loop that cannot blow up while the VCA is ≤ 1.
- **Stages** (chip 1 – 4) adds short per-lane delays between mixes; **Smear** (shown from 2 stages on) is their length.
  Open the Matrix: the stages are blocks (Mix 1, Delays 1, Mix 2 …, Guard) and you can cable a module between
  two of them. Changing N or Stages afterwards keeps what you cabled in (Q?-FD.4-a has the exact rule).
- **Guard** (on by default): a soft clip at the output that does nothing below ±1 and never lets a lane past ±2 — try
  the loop with the VCA at 1.5. The same curve is a new Math op, **Soft Clip** (under Range in its menu).
- Goldens: `matrix-face`, `matrix-face-stages3`.
- Look at: the face's size and layout next to Delay Tap / Lanes; the default Mix 1 and Smear 8 ms; how the stages read
  when opened; whether Smear should go beyond 50 ms. Known gap: a loop through the Delay Tap still costs per-sample
  CPU (Q?-FD.4-c) — matters for FD.6.

## FD.5 · Lane mask: a module works on some lanes only (2026-11-28) (👁)
- Circuit: Lanes 8 → Delay Tap → Merge. The Tap now has a row of 8 small dots above its top-left corner (filled =
  that lane is processed). Click a dot: the lane passes through untouched. Drag across dots to paint; Ctrl+click a dot
  for that lane only (again: all); double-click: all on. Each gesture is one undo step. The dots appear on any group
  or block that sits on a lane cable, closed or opened; 16 lanes are two rows. Golden: `lane-mask-dots`.
- Try: two EQ Bands in series on one 8-lane cable, an All Pass with lanes 5–8 off and a Low Pass with lanes 1–4 off:
  two different filters on the halves of one cable. A lane that is off costs no CPU (Show CPU Cost on the module).
  Toggle lanes while it plays: the lanes that stay on do not click.
- Also new: a Compressor, a Limiter or an EQ in L/R or M/S mode on a lane cable now shows a red cable ("merge the
  lanes first") instead of silently working on lanes 1–2; a Spread with the wrong lane count into a module's control
  now turns the Spread's own cable red with the reason, also with the module closed.
- Look at: whether the dots read at your usual zoom and whether above-the-corner is the right place (Q?-FD.5-d);
  whether a lane switched back on should start silent (it does: Q?-FD.5-a).
## FD.6 · Reverb: Room / Hall / Plate from the lane modules (2026-11-28) (👁)
- Circuit, Tab, "reverb" (or the browser, under Meta Modules): a stock device that is a group of the FD modules. Panel:
  the preset chip **Room | Hall | Plate**, the lane chip (8 by default; 16 is denser and about twice the CPU), and six
  knobs — **Size** (the shortest delay line, 10 … 100 ms), **Decay** (seconds to −60 dB), **Damp** (how much faster the
  highs die: 0 = like the rest, 100 % = 8 × as fast), **Mod** (a slow wobble of the delay lengths, up to ± 2 ms),
  **Predelay**, **Mix**. Golden: `reverb-face`.
- A preset is another patch inside, not just knob values: clicking one rebuilds the inside and sets five knobs; Mix
  stays where you put it, and cables / automation on the knobs stay.
- What to listen for (the values are from the literature; your ear decides):
  - **Room** (14 ms, 0.6 s, 2 diffusion stages): short and close. Listen on drums for flutter or a "boing" (then the
    Scatter's Max, inside, is the knob) and whether the first 20 ms are too grainy (Diffusion's Smear / Stages).
  - **Hall** (34 ms, 2.4 s, 25 ms predelay, 4 diffusion stages): the default. Listen on a single snare hit for discrete
    echoes in the first 100 ms and for a smooth, unpitched tail; on a held chord for the Mod (25 %): it should thicken,
    not detune. Decay 10 s and more: any ringing note is a bug in my delay lengths, tell me the Size.
  - **Plate** (20 ms, 1.6 s, no predelay, bright: Damp 10 % at 8 kHz): dense from the first instant, metallic is
    wrong. Compare Mod 0 and 15 %.
- Open it (double-click / the group's open gesture) to go deeper: Predelay → Lanes → **Diffusion** (a Matrix, not in
  the loop) → the loop: **Tank** (one delay line per lane; its times are Size × the **Scatter** Spread, in whole
  samples) → **Damping** (a shelf per lane; "Damp Freq" is its corner) → **Matrix** (Mix 1, 2 stages) → × the decay gain
  → back; **Phases** and "Mod Rate" belong to the LFO; Merge and the dry / wet at the end. Everything is the ordinary
  modules: change the Matrix's Mix or Stages, cable an EQ band into the loop, re-seed Phases.
- Known limits: Size steps in whole samples while it moves (zipper; not for performing); the wet level grows with
  Decay (Q?-FD.6-e); damping is a shelf, there is no low cut (Q?-FD.6-b); choosing a preset replaces what you patched
  inside (Q?-FD.6-a); with Mod's LFO the device never goes fully idle, though its loop sleeps in silence (Q?-FD.6-c).
- Also changed: the Matrix's stage delays are whole samples now (cheaper, still lossless) — its Smear steps while it
  moves.

## FD.8 · Reverb / Matrix chips no longer freeze the app (2026-11-28) (👁)
- What was wrong: clicking Room / Hall / Plate, the Reverb's N, or the Matrix's Stages / N froze the whole window —
  7 s for a preset at 16 lanes, 12 s for N 8 → 16, 1.5 – 3 s for a 4-stage Matrix at 16. Not the compile: the edit
  itself (thousands of "add block" steps, each re-checking every block of the track against every other).
- Now: the click returns in about two frames (30 – 40 ms at 16 lanes) and the new reverb is audible about 0.3 s later
  (the old one keeps sounding until then); going back to a preset or N you had before is instant (cached code).
- Try: a Reverb at 16 lanes, click through Room / Hall / Plate while a loop plays, and N 2 / 4 / 8 / 16; a Matrix on a
  lane cable, Stages 1 → 4 and N 16; Ctrl+Z after each (one step). Pasting or duplicating a Reverb and inserting a
  new one are faster by the same change.
- Still there: one short hitch per click (two frames at 16 lanes), and every structural edit in a project with a big
  module costs a few ms more than without it (Q?-FD.8-b).

## FD.9 · Matrix on a stereo cable, lane dots, groups open only from the menu (2026-11-28) (👁)
- **"Loop into the Matrix does nothing unless N = 2"**: it was a refusal, not an engine bug — your cable was stereo
  (no Lanes / Merge) and the Matrix wanted 8 lanes, so its input cable was cut and only the dry signal played. Now:
  the Matrix's input gets a red **!** tag (also on the closed module), hovering the module or the red cable says
  "A stereo signal into a module set to 8 lanes: add a Lanes module before it and a Merge after it …", and the
  module's right-click menu has **Wrap in Lanes / Merge**: one click puts a Lanes(8) on the stereo cable into the loop
  and a Merge(8) on the way out. Try it on your patch; tell me if the new blocks land somewhere silly.
- **N is the cable's**: click 2 / 4 / 8 / 16 on any of Lanes, Merge, Matrix, Spread (Unpack, Pack) and every module on
  that lane cable follows, around a feedback loop too. One undo step.
- **Lane dots**: 16 px targets (up to 22 px zoomed in) on a dark plate above the block's corner; lit = processed, dim
  ring = passes; the plate's edge lights when any lane is off. Golden: `lane-mask-dots`. Look at: big enough? in the
  way of anything above the block?
- **Opening modules**: only right-click → Open Group. The culprit was a double-click on the band's empty space (and
  every "Open in Circuit View"), which opened ALL modules of the track; that mechanism is gone — those now only frame.
  A double-click on an OPEN group's title strip still closes it (say if you want that gone too).

## 2026-11-28 · FD.10 · Lane tabs (👁)
- **Click a lane dot** = show and edit that lane: the module's face, its panel window, the Device view's panel, the
  knobs inside it (opened) and the EQ / filter curve show lane N; the first edit gives the lane its own value, the
  other lanes keep following All. Click the dot again, Esc, or click empty canvas = back to All.
- **Double-click a dot** = lane on / off (the old click-toggle, drag-paint, Ctrl+click solo and double-click reset are
  gone). **Right-click a dot**: Reset Lane, Copy Lane to All, Reset All Lanes.
- The dots at a glance: filled = on, ring = off, an outline around the selected one, a small pip in a lane that has its
  own values. Golden `lane-tabs-dots`. Look at: is the outline visible enough on the dark plate? is the pip readable?
- Menus / switches that change what the module does (EQ band Type, Stages) stay one value for all lanes; editing one
  with a lane selected changes All and says so in the status line. Automation drives All only.

## 2026-11-29 · MT.1 · Preferences → Audio → Audio Threads (👁)
- A new row under Latency: **Audio Threads** — "Auto (N)" (N = min(4, physical cores − 2): 4 on this machine), then
  1 … physical cores − 1 (MT.0's recommendation). Choosing one restarts the device with that many audio threads (the engine's units of a block run on
  them; 1 = everything on the driver's thread, as before). Goldens `audio-prefs`, `audio-prefs-wasapi` moved by the row.
- Look at: is "Audio Threads" findable under Latency, or would it read better in its own "Performance" section?

## BR.M · dissolve keeps the layout (2026-11-29)
- Dissolve (Ctrl+Delete / the block menu / the Device view's Delete) or Delete a block on a path: every other block,
  group member and band stays exactly where it was; only the dissolved block goes and its input joins its output.
  Undo / redo likewise move nothing else. Check on your bug project (arpeggiator between the notes and Basic Synth).
- A reorder along a path (same blocks) still lays out as before; a block added to a band still makes room in the series.

## FD.11 · lane pages: All is the master page, lanes are offsets, tabs on a page stack (👁, 2026-11-29)
- A module on a lane cable now sits on a page (a plate around it) with two darker cards behind it, up-right; on top a
  strip of tabs: **All** first (selected by default), then one tab per lane. The selected tab is joined to the page;
  the others sit back behind the cards. A lane tab still shows its dot (off: a dim ring) and a pip when it has its own
  values. A page change slides and fades the front page in (0.12 s).
- Click a lane tab: that lane's page (the controls show and edit that lane). Click All, Esc or empty canvas: the master
  page. Double-click a lane tab: lane on / off. Right-click: Reset Lane / Copy Lane to All / Reset All Lanes (All:
  Reset All Lanes).
- Turning a knob on All now moves every lane by the same amount (a lane keeps its offset; automation and macros on All
  move every lane too). On All, a knob draws the lanes that differ as small ticks on its arc.
- Goldens `tests/views/golden/lane-tabs-lane.png` (lane 6's page), `lane-tabs-all.png` (the master page, ticks on the
  dial), `lane-mask-dots.png`, `lanes-cable.png` (re-recorded: tabs and page instead of dots). Look at: do the cards read as pages behind a round
  dial? are the unselected tabs too dim? are the ticks visible enough?

## VP.2 · keyed 128-key piano roll for MIDI clips, Hz | MIDI switch (👁, 2026-11-29)
- Open any MIDI clip; the clip box (left of the roll) has a new **Mode** row: `Hz | MIDI`. MIDI converts the clip (one
  undo step) and the roll becomes a plain 128-key piano roll: keys 0–127, C labels with octave (C3 = key 60, as Live),
  white / black key strip and row shading, the 14 px Live key height. Hz converts back (untouched notes get their exact
  pitch again).
- In MIDI: draw, move (vertical drag = keys), resize, velocity, Up/Down (Shift: octave), curves work as in Hz. Shift-drag
  detunes a key (it keeps its key); the detune shows as a small tick with a cap at the note's start (up = sharp, a
  row = 100 ¢, at most half a row). Fold shows only the used keys. JI tools, identity conversions and the Row Labels choice are hidden;
  Set Pitch takes `61` or `61 +12c`. The hover readout shows the key, its name and what the track's note input plays.
- Golden `tests/views/golden/pianoroll-midi.png`. Look at: does it read as a normal piano roll? Are the detune ticks
  (C4 +35 ¢, B3 −25 ¢) visible but quiet? Is the Mode row in the clip box in the right place?

## FD.12 · Spread column: a live per-knob range (👁, 2026-11-29)
- Left of every module on a lane cable, a column of cells hitched to its page: **Spread** (a fan: the tool), **Even**,
  **Random**, **Scatter** (the shape), **Clear** (×) and, while Random, **Re-roll** (a circular arrow).
- Click Spread (it lights): dragging one of the module's knobs now sets that control's RANGE around All instead of its
  value — up widens, down narrows; **Ctrl**-drag moves only the end nearest the pointer (not Alt: Alt-drag pans the
  canvas). One undo step per drag. Esc or Spread again: back to normal knob drags.
- The knob draws the range as an arc band just outside its track and every lane as a tick; on a lane page the band is
  faint and the hand sits on that lane; an off lane is a hollow dot. Turning All moves the whole range.
- The shape cells change the last spread control's shape (and what the next spread gets); Re-roll gives Random new
  places; Clear removes the last control's spread, Shift-Clear every control's.
- Goldens: new `tests/views/golden/lane-spread-all.png` (Random spread, tool on, master page), `lane-spread-lane.png`
  (lane 6's page); re-recorded `lane-tabs-all.png`, `lane-tabs-lane.png`, `lane-mask-dots.png`, `lanes-cable.png`
  (the column appears; on the VCA dial the lane ticks are now the value colour, as on knobs). Look at: is the column
  too tall beside short modules (it hangs below a Delay Tap)? is the band distinct enough from the dial's own ring?

## 2026-11-29 · VP.9 · MIDI Map mode (Ctrl+M)
- Open a MIDI track's Device view, press **Ctrl+M**: every knob of the shown panels gets a blue tint. Click one (it is outlined), turn a knob on a MIDI controller (any enabled port in Preferences → MIDI): the knob is mapped and shows its source ("CC 21 · ch 1") on a pill.
- Ctrl+M again, then turn the controller: the knob follows with Pickup (nothing moves until the controller passes the knob's value); undo takes back a whole turn at once.
- In map mode, right-click a mapped knob: Takeover (Pickup / Value Scaling / None), Set Min / Max to Current, Invert, Full Range, Remove Mapping; Delete removes the picked knob's mapping (never the device).
- Check: the tint / pill legibility on small knobs, the status-line texts, that a mapped knob moved with the mouse is picked up again correctly. Not mappable yet: mixer faders, the project patch's faces, native engines' inner params; Ctrl+K (Key Map) not done.

## 2026-11-29 · VP.4b · Missing plugin in the Device view
- Open a project whose plugin is not installed (or rename the plugin's file, then open it): the device's title is red and
  a line below the title bar says "Not installed or did not load (<path>): bypassed"; the sound passes through.
- The + menu's Plugins section inserts a scanned plugin after the selected device (one undo step).
- Check: is the red title + message line legible on the device background, and is "bypassed" clear enough?

## 2026-11-29 · VP.6 · Plugin editors in a window or projected into the node 👁
- Add a plugin (Device view + → Plugins). Its title bar has an **ED** button: click → the editor is projected INTO its
  block in the circuit view; again → its own window (WIN); again → off. Also: right-click the block or the device →
  Editor → Off / Window / In Node, and "Always in a Window (this plugin)".
- In the circuit: the block becomes the editor under a title strip (name, pop-out, close, resize grip bottom-right).
  The wheel over it zooms the canvas until you click into the editor; after a zoom settles a CLAP editor re-renders
  sharper (up to 2× the display scale); zoomed out it stays smooth (mip-mapped).
- Click into the editor: knobs, drags (also past the block's edge), right-click menus (they should open where you
  clicked), typing (Esc gives the keys back to pqdaw; while focused the wheel turns the plugin's controls).
- Window mode: an owned window above pqdaw, remembered position, closing it turns the editor off.
- Live check (in the test process, windows off screen): Zebra3, Rift, bloom, kHs Gain, MiniMeters VU draw in the node
  (GPU path). **Squash and Poly Flanger draw black** in every host placement tried (Q?-VP.6-c: use the window flag).
  Serum2, LHI st1b and Lucid crashed while LOADING inside the test executable (before any editor code ran) — please try
  those in the app. Not checked in the real app by me: press-follow with real mouse drags (endless knobs), real
  plugins' popups, Window mode on screen, the ED button's look next to the preset slot.

## 2026-11-29 · VP.11 · MTS-ESP master + MTS-ESP pitch out
- Preferences → MIDI → MTS-ESP: Master switch (greyed with the reason without LIBMTS.dll), status line ("Registered as
  master · N clients" / the refusal), Reinitialise after a refusal over IPC, "Source (this project)" chooser. Golden
  `midi-prefs` re-recorded. Check with ODDSound's MTS-ESP installed and an MTS-ESP client (e.g. Surge XT, Vital).
- A plugin's Pitch out menu has "MTS-ESP"; its frame's error line names "MTS-ESP master is off", "may follow the
  default tuning" (another track's tuning on its own channel) and notes off the table.

## 2026-11-29 · VP.6b · Real plugins: loading, black node editors, live check
- **Crashes fixed (host bugs):** plugins now load on an OLE single-threaded apartment the host sets up (Serum 2, Lucid,
  LHI st1b crashed without it outside the app's UI thread); the app reserves 8 MB of stack per thread (Lucid's editor
  overflowed the 1 MB default — in the app that was a crash on opening or even listing its editor); the scanner no
  longer opens editors (LHI st1b / st4b crashed in the scan and never appeared in the + menu).
- **Black node editors:** these draw with OpenGL, which never reaches a hidden window (measured: layered, DWM-cloaked
  or plain under other windows, Windows.Graphics.Capture and PrintWindow alike). The node now shows "Opening editor…"
  until the editor has drawn; if it draws nothing within 3 s, or has an OpenGL child window, it opens in a **Window**,
  the plugin gets "Always in a Window" and the status line says why. Untick the flag in the Editor menu to retry.
- Checked in my own pqdaw.exe (project with the plugins, In Node, real input through the app's event queue): Serum 2
  (node, click on the FX tab switches page, dragging Env 1 Attack changes it and marks the project edited), Lucid
  (node; trial dialog), Zebra3, MiniMeters Oscilloscope, kHs Gain / Phaser (node); ST1b, MCompressor, Pigments, Squash
  → their Window with the status message. Not checked by me in the app: sound (no audio device in my runs), real
  right-click menus, real-mouse knob drags with press-follow.
- Every installed plugin in the test process (described, inserted, a note for instruments, node, click, drag,
  right-click, zoom 1.5, Window):

| Plugin(s) | Node | Notes |
|---|---|---|
| Serum 2, Lucid, Zebra3, Rift, bloom, Current, Carve EQ, Phase Plant, Kontakt, BBC SO, UVI Workstation, XYZPan, iZotope Trash 2, Bertom Denoiser, MiniMetersServer, all 18 kHs effects | draws | input reaches it; kHs popups placed at the node; scale follows zoom (≤ 1.5) except Zebra3, Kontakt, Trash 2, MiniMeters (stay 1.0) |
| MiniMeters (all 9 views, VST3 + CLAP) | draws | black with no signal (a meter); CLAP Audio-Server hangs when its editor is reopened as a Window in the same process (not investigated: plugin-side, VST3 fine) |
| all 37 MeldaProduction, Addictive Drums 2, Squash, Poly Flanger, Swarm Reverb, LHI st1b / st4b (VST3 + CLAP), Pigments | → Window | OpenGL child (pixel format) in every one; their Window opens at the editor size |
| Blackhole Immersive, dearVR MICRO | — | broken installs: the bundles' x86_64-win folders are empty |
| PQ Meter Server | — | no editor |

  Note peaks (key 60, 1 s, direct process): Serum 2 0.28, Pigments 0.21, Current 0.19; Zebra3 / Phase Plant / Kontakt /
  BBC / UVI / AD2 silent (init patches / no library loaded — not a host signal).

## 2026-11-30 · VP.7 · Plugins in the browser, the "+" knob picker, Preferences → Plugins 👁
- Browser → Categories → **Plugins**: Instruments / Effects, by vendor; one row per plugin with format badges (the
  default format first, filled: CLAP when it takes per-note tuning, else VST3). Type to search (names, vendors).
  Double-click adds it to the selected track; drag it onto the Device view or onto a track's lane in the arrangement;
  right-click → "Add as VST3 / CLAP". Goldens `browser-plugins` (and `browser-panel`, `browser-search`,
  `browser-hotswap` re-recorded: the sidebar gained "Plugins").
- A plugin device's panel shows only the params you expose: the **+** in its title bar opens a searchable list; click a
  param to add its knob, again to remove it. An empty plugin panel says "Click + to add knobs". Golden `plugin-panel`.
- Save Preset on a plugin device keeps the plugin's own state (its sounds), and loading / hot-swapping restores it.
- Preferences → **Plugins**: folders (standard ones greyed; Add Folder… / Remove), Rescan (runs in the background with
  "Scanning n / m…"), the files that failed with their reason and Retry, "Always in a Window" per plugin. Golden
  `plugin-prefs`.
- Check: the badge look (is the filled default clear?), whether the "+" next to ED / the preset slot reads well, the
  picker's size for a 2000-param synth, and a real Rescan with your plugin folders (not run against real plugins by me).
## 2026-11-30 · VP.6c · OpenGL editors in their node
- **What changed:** editors that draw with OpenGL (all MeldaProduction, Squash, Poly Flanger, Swarm Reverb, Pigments,
  Addictive Drums 2) now stay **in their node**, zoomable, instead of going to a Window. pqdaw catches each frame the
  plugin presents (an in-process hook on SwapBuffers, as OBS's game capture does) and puts it into the node's picture
  on the GPU (NVIDIA's WGL_NV_DX_interop2, present on this RTX 3060 Ti; other GPUs: a CPU readback). GDI parts of a
  mixed editor (Pigments' frame) still come from the window capture; both are combined.
- **Also found:** JUCE editors repaint only while their window is on a monitor (they paint on the monitor's refresh):
  off the desktop Squash presented one frame and never again, even on clicks. A shown node's hidden editor window now
  rests with **one pixel column over the left edge of the main window's monitor** — still invisible (alpha 0) and
  click-through; off-screen nodes move it back off the desktop, so hidden editors stop drawing and cost nothing.
- **Your scan cache:** VP.6b set "Always in a Window" on the OpenGL plugins you opened in a node. That flag is still
  set — untick it in the device's Editor menu (once per plugin) to get them in the node.
- Live check (test process, each plugin in a node at zoom 0.75 for 1 s, then click / drag; pictures checked by eye for
  Squash, MSaturator, Poly Flanger — correct, right way up):

| Plugin | Node | GL presents while shown | Notes |
|---|---|---|---|
| Squash | draws | 35 / s | click/drag → new frames |
| Poly Flanger | draws | 1–37 / s (varies run to run) | its update dialog shown; click on "Ignore" did not dismiss it in the test (no press-follow there) |
| MSaturator (MeldaProduction) | draws | 30 / s | click/drag → new frames; its right-click menu has its own modal loop the test cannot end (skipped) |
| Pigments | draws (GDI frame + GL) | ~0–1 / s | presents on change only; no new frame after the test's click |
| Swarm Reverb | draws | 1 / s | as Pigments |
| Addictive Drums 2 | draws (90 % lit) | 27 / s | |
| Zebra3, kHs Gain, Rift, bloom | draws (no GL) | — | unchanged |

  After closing every one: hooks removed, no GL context holds our objects.
- **Cost** (800 × 600 GL editor presenting every 30 ms, test synth): GPU path 0.40–0.48 ms per present on the
  plugin's GL thread (≈ 0.3 ms of it CPU: the interop lock / unlock spin in the driver) + 0.12–0.14 ms on our main
  thread per picture; readback path 0.6–1.1 ms on the GL thread + 0.35–1.4 ms main. Nothing while the node is off screen.
- **Please check in the app:** knob drags and menus in Squash / MSaturator / Pigments with the real mouse
  (press-follow), and that nothing of the hidden window shows at the left edge of your main monitor.

## 2026-11-30 · VP.13b · 👁 Plugin UI pass (VP review L22 / L23)
- **Browser → Plugins:** the format badges are always **VST3 then CLAP** on every row, the default format filled;
  the column header reads **Name … Format** (no Type / Dur / BPM / Rate over the badges); the Dur / BPM / Rate / Ch
  filter chips are hidden in the Plugins category.
- **Plugin device panel:** **Pitch out** is a full-width row at the top of the panel, the knobs in columns under it.
  The title bar's **"+"** (which read as "add device") is now a small **sliders** glyph (the exposed-params picker); the
  **"ED" / "WIN"** button is a **window** glyph (lit when the editor is open; with an outward arrow when it is in its
  own window).
- **Preferences → MIDI → MTS-ESP:** the status sits beside the switch; no "Off" line under an "On" button (the unlit
  switch says it).
- **MIDI clip roll:** the detune tick is at least 4 px long and 2 px wide; keys the track's note input does not map (a
  .kbm "x") have their rows **darkened and hatched** (notes there are silent).
- New goldens: `plugin-node-editor` (the synth's node editor face over the test synth's picture), `midi-map` (MIDI Map
  mode, one knob mapped, one picked). Moved: `plugin-panel`, `pianoroll-midi` (detune tick), `browser-plugins`, `midi-prefs` (MTS-ESP row). The empty plugin
  panel's hint now reads "Add knobs: the sliders above".
- **Please check:** whether the glyphs read at your UI scale, and the hatching on a .kbm tuning with unmapped keys.

## 2026-11-30 · SW.6 · 👁 UI CPU and small UI bugs
- **Idle with an audio track:** the app no longer redraws at the display rate (a project with any audio track drew
  100 frames a second, forever). Leave a project with audio idle: Task Manager should show pqdaw near 0 %.
- **Arpeggiator / MOS circle:** a held note's glow on the MOS circle no longer repaints every frame (it fades as before
  on release). The arp step lane: nothing changed (the engine already clears it on Stop; see the PROGRESS note).
- **Browser rename:** the field stays on its file if the list re-sorts (a search result or a rescan landing); a name
  with `\`, `/`, `..`, reserved characters or CON / NUL is refused with a status line; a file that leaves the list
  cancels the field.
- **Menus:** a menu taller than the window (try a 1280 × 500 window at 125 %, the arrangement's Edit menu) now fits the
  window and scrolls with the wheel; small arrows in the top / bottom padding say there is more; arrow keys, Home / End
  scroll the highlight into view.
- **Big projects:** editing clips at 256 tracks no longer stalls (~50 ms per edit before, from the Device view); Select
  All of 2000 clips is instant.
- **Please check:** the menu scroll arrows' look; that a held note on the MOS circle still looks right.

## 2026-11-30 · SW.4 · 👁 Input, text fields and undo
- **Text fields own their keys:** while you type in a rename (track, device, browser search, a panel number), Ctrl+Z,
  Ctrl+D, arrows and other chords no longer act on the view behind it. Esc / Enter / F-keys / Ctrl+S still work.
  Shift+Backspace and Shift+Delete delete (Shift+Delete on a selection cuts). Shift+Tab in a field or in Preferences
  moves the focus back instead of flipping the Clip / Device view.
- **Wheel then Ctrl+Z:** Ctrl+Z right after wheeling a knob undoes the wheel at once; a drag right after a wheel is its
  own undo step (any press or key ends the wheel's step).
- **Arrangement:** Ctrl+Z during a locator drag no longer crashes; a clip drag survives edits elsewhere (a mapped knob,
  a recording, another view) and says so in the status line when its own clip changed; Esc on a range drag puts the
  start marker back; Alt pressed mid-drag shows / makes the copy at once (the piano roll still decides copy at the press:
  Alt mid-drag means the finer harmonic series there).
- **Circuit editor:** Esc cancels a wire or node drag and no longer closes the editor under it.
- **Browser → track:** dropping several devices is one undo step ("Add Devices").
- **Face type-ins** (panel knob / number, arp step, delay micro bar, rich knob values, sampler root and ratios): a caret
  you can move (Left / Right / Home / End), Backspace that never splits a ♯ / ¢, Delete, Ctrl+A / C / X / V. The caret
  is drawn as "|" in the text.
- **Please check:** the caret bar inside the face type-ins at your UI scale.

## 2026-11-30 · SW.5 · 👁 Patch view and lane tabs
- **Spread column:** shown only for the module you are on — selected, under the pointer (come onto its page; it stays
  while you move over to the column), on a lane page, or with Spread on. Elsewhere it no longer covers the module's input
  port (goldens lane-tabs-all, lane-mask-dots, lanes-cable). Q?-SW.5-a.
- **Lane tabs:** a block drawn over a tab takes the click there (the visible part of the tab still works); tabs and the
  column work inside group panels and the free rack; a lane tab goes back to All when the cable is set below its lane
  (or the module leaves the cable); Alt-drag panning keeps the lane page.
- **Speed:** renaming / recolouring a track or stretching a panel no longer re-lowers the project (64 tracks: 54 → 10 ms
  per rename); an S-drag step at 64 tracks is just under the 120 Hz budget (8.3 ms).
- **Morph:** Ctrl+Z (or a recording landing) during the arrangement ↔ patch animation ends it at once.
- **Please check:** the column appearing when you move onto a lane module — does it feel discoverable enough?

## 2026-11-30 · SW.7 · 👁 One wheel rule, one snap-bypass key, row zoom, double-click = default
- **Time rulers** (arrangement, lanes, piano roll, sample display): the wheel zooms about the pointer, Shift+wheel (or a
  sideways wheel) scrolls; Ctrl+wheel zooms there too. Only the arrangement / lanes ruler changed (it used to scroll).
  Over the content nothing changed: the wheel scrolls, Ctrl+wheel zooms.
- **Hold Shift to leave the grid** while dragging clips, notes, breakpoints, warp markers, the loop brace / locators /
  clip flags, and on a ruler click (it used to be Alt there; Alt copies in drags). Shift can be pressed mid-drag; a
  Shift+click (add to selection) that slips under 6 px still moves nothing. In the
  piano roll a Shift note move is now free in time as well as detuned in pitch. The clip view's sample display snaps
  to your grid (it was always 1/16).
- **Piano-roll row zoom** (Ctrl+wheel on the keys, Ctrl+Alt+wheel on the notes): ×1.15 a notch about the pointer
  (3 → 160 px in ~30 notches instead of ~157), smooth on a touchpad, back exactly where it was when you wheel back.
- **Double-click = default** on every value control. Moved: number boxes (mixer volume / pan / sends, tempo, panel
  Number, Math A / B, Preferences boxes), the radial menu's knobs (clip transpose / detune), the clip transpose knob, the
  arp step lanes, the VCA dial's value pill. Typing is now **Ctrl+click** (or Enter / a digit while focused). The
  clip BPM knob has no default, so its double-click still types.
- **Kept:** a double-click on a point (breakpoint, warp marker, slice, curve / wavetable node) still adds / removes it —
  that is the rule of every point editor here (and Live's). Sampler slices and warp markers can now also be removed
  with a click then Delete. A double-click on a ruler still shows the whole sample.
- **Please check:** Ctrl+click to type on the number boxes — natural enough, or would you rather keep double-click
  typing on boxes only? (Q?-SW.7-a)

## 2026-12-05 · PB.2 · 👁 Plugin browser look, Tab menu Plugins section
- **Browser rows** (`tests/views/golden/browser-plugins.png`): the VST3 / CLAP pills are gone. Each plugin row ends in two
  plain text columns (VST3, then CLAP; an empty column when it lacks that format), small and muted, the default format
  in the accent: CLAP whenever there is one, else VST3. A click on a tag adds that format; a double-click / drag adds
  the default; right-click still offers both. Copies of one plugin (PB.1's grouping: same id, or same vendor + name)
  are one row.
- **Couldn't load (n)** at the bottom, closed: the files the scan could not load, the reason on hover (and in the
  status line on a double-click). Linux / macOS / ARM / 32-bit builds are not listed (PB.1 skips them).
- **Tab menu** (`tests/views/golden/project-node-menu-plugins.png`): a Plugins tab (plug glyph) with Plugin instruments /
  Plugin effects, the vendor as quiet text on each row; typing filters by name or vendor; a pick adds the plugin at
  the end of the track's chain exactly as a browser drop does (one undo step) and shows it at the pointer. The other
  node-menu goldens moved only for the new tab on the rail (`project-node-menu.png`, `project-node-menu-midi.png`).
- **Please check:** CLAP as the default for every plugin with both formats (was: only when its CLAP verifiably follows
  per-note tuning) — the plan's rule; and whether the accent colour alone marks the default clearly enough.

## 2026-12-05 · FD.13 · 👁 Lane strip: zoom, EQ grab, hover help
- **Look kept** (FD.11's tabs, stacked pages, Spread column); only sizes and behaviour changed.
- **Zoom:** the tabs, the page stack and the Spread column now scale with the module like its face (22 px cells at
  100 %, 11 at 50 %, 44 at 200 %), and show from the middle zoom level up. Goldens: `tests/views/golden/lane-strip-50.png`,
  `lane-strip-100.png`, `lane-strip-200.png`.
- **What you can click is what you see:** a tab is hit only where it is drawn (not where the cards cover its foot); the
  page around a module is the module (drag it to move, right-click for its menu); a module always wins over another
  module's tabs / Spread column.
- **EQ grab:** the empty part of the EQ's response plot (most of its face) used to swallow the press; it now moves the
  EQ (a click there still deselects the band, a double-click still adds one). Opened, its title strip grabs it (its
  bands' tabs used to take presses there, drawn under the capsule).
- **Hover help:** with the detail view hidden, the status bar's left end names whatever is under the pointer with a
  one-line description (tabs, All, Spread cells, the page, knobs, toolbar…); with the detail view open the info view
  beside it already says it. Golden: `tests/views/golden/lane-strip-info.png`.
- **Please check:** whether the info line should also show while the detail view is open (it would duplicate the info view).

## 2026-12-05 · PB.3 · 👁 Plugin editors in nodes take input; effect plugins insert onto a cable
- **Node editors react:** JUCE-built editors (Pigments, ST4b, …) ignored every click in the node: they check that the
  screen shows them under the mouse, and the invisible host window never did. Now clicks, the wheel and typing reach
  them (checked in a pqdaw I launched: Pigments tab clicks, preset-browser wheel scroll, typing "bass" into its search;
  Serum 2 tab clicks and wheel on a knob; ST4b buttons and a knob drag).
- **No lost clicks / keys:** Serum 2 and Pigments grabbed the keyboard when their node opened or showed, so Space etc.
  went to the plugin and your next click on pqdaw only re-activated the window. pqdaw now takes the keys back unless you
  clicked into the editor, and the click that leaves an editor you typed into counts as a click.
- **Effect plugins on cables:** Tab over a cable → Plugins → an effect plugin is spliced into that cable (one undo);
  from a cable dropped on empty space it is wired from it, like any effect.
- **Please check with your real mouse:** knob drags in Pigments / Serum 2 nodes at a few zooms (synthetic input cannot
  move the real cursor, which their knob drags use); a drag in a node is measured in screen pixels, as in the pop-out
  window.

## 2026-12-05 · MD.1 · Depth wires: arcs on knobs (👁)
- **What changed:** a cable into a knob is a Depth cable (Serum-style): it moves the knob by depth × the source
  normalised to its natural range (an envelope 0 … 1, an LFO ±1), so an envelope no longer maxes a knob. Select a
  cable (or the block it comes from) and every knob it reaches shows a coloured arc outside its ring — unipolar from the
  knob to knob + depth, bipolar both ways; several cables stack, the selected one outermost with a handle. Drag the arc
  to set the depth (Shift fine), Alt+click it to flip unipolar / bipolar, right-click the cable for Unipolar / Bipolar /
  Raw / Invert / Reset Depth. Goldens `tests/views/golden/depth-arcs-unipolar.png`, `-bipolar.png`, `-stacked.png`.
- **Please check:** the arc colours and thickness at small knob sizes; whether the arc should also show on the Envelope
  / Wavetable faces' own knobs and the VCA dial (not yet: Q?-MD.1-a).

## 2026-12-05 · PB.4 · 👁 Plugin blocks are never empty (bug report 2026-12-05_14-22-01)
- **Why Wider was empty:** a new plugin's editor started Off, and an Off plugin was drawn as a bare box. Wider itself
  projects fine into its node (so do Squash, MCompressor, KClip3, Valhalla Supermassive, soothe2).
- **New plugins open in their node:** a plugin you add (browser, Tab menu, Device view) shows its editor in its circuit
  block at once; one marked "Always in a Window" opens its window instead. Loading a project or undo / redo keeps the
  modes it had.
- **Plugin face:** a plugin block not showing its editor (Off, in its window, refused by the node, no editor) shows its
  name, vendor · format, an "Open editor" button ("Show editor window" when the window is open: brings it to the front)
  and up to 8 of its params as knobs (drag, Shift fine, double-click default; turning one exposes it). Double-click on
  the block opens the editor too. Golden: plugin-node-editor (the fx and Tape Echo blocks).
- **Hover text:** "Wider — Polyverse Music · VST3 effect plugin 1.1.3. Click selects it, drag moves it; double-click
  opens its editor …" instead of "Subcircuit Wider. Double-click to open it." (also on its pins).
- **Please check:** whether new plugins opening in their node is what you want for big editors (Serum 2, Pigments make
  wide nodes); the face's look (title strip contrast is the editor strip's).

## 2026-12-05 · MD.2 · Modulation ranges on every control (👁)
- **What changed:** the depth arc now shows on every control a cable can move, not only panel knobs: sliders get a
  coloured band beside the groove (the Envelope's Amount, the Wavetable's Phase), the VCA dial an arc between its
  markers and its rim, the Phase Accumulator's arcs one along their own sweep, an XY pad bands along its edges, and the
  Envelope and Wavetable faces' own controls too (each envelope breakpoint a band along its time travel, sustain up the
  plateau; Fold / Warp / Sync arcs, the Position slider's band). Same gestures everywhere: drag the arc / band along the
  control's own direction (its size on screen is the whole travel), Alt+click flips the polarity, hover names the cable.
  Bug fix (your 14:49 report): an Envelope module wired from the instrument's In got the note's Hz into its VCA input,
  so its output was Hz × envelope and maxed the Fold at a few % of the envelope; now it is the envelope itself (0 … 1),
  so depth 0.5 moves Fold at most half its travel. Goldens `tests/views/golden/depth-band-slider.png`,
  `depth-arcs-vca.png`, `depth-band-envelope.png`.
- **Please check:** where the bands sit on the Envelope face (attack above the peak line, decay / release under their
  levels) and whether they crowd the breakpoints; the VCA arcs crossing its marker ticks.

## 2026-12-05 · PB.5 · 👁 Plugin editors in nodes: a size you set, drags that work
- **Why knob / slider drags did nothing:** a press on a JUCE editor (Wider, ST4b, Serum 2, Pigments …) makes it grab
  the keyboard focus, which activated its hidden host window; pqdaw's main window losing the focus cancelled the drag
  right after the press. Clicks survived, drags never did. The drag now goes on. Also: the hidden window stayed put
  only during a press now, so a drag in a node counts through the zoom (a knob turns as far as the node shows the
  pointer going), not in screen pixels.
- **Size:** a plugin node is sized like every block: in canvas units, scaled by the zoom and nothing else (Wider used to
  change size after zooming in past 1.25×: its answer to the sharper scale became its size). Its corner grip (now on
  every plugin node) resizes it: plugins that can resize are asked for the size, others keep their aspect and their
  picture is scaled; one undo step, saved with the project; double-click the grip for the plugin's own size.
- **Checked with the real mouse** in a pqdaw I launched: Wider, ST4b, Pigments, Serum 2 at zoom ≈ 0.5 / 1 / 2 — hit maps
  (a press-and-drag on a grid of points) match the plugin's own window point for point.
- **Please check:** the resize preview draws over neighbouring blocks until you let go; Serum 2's knobs ignore the
  wheel (also in its own window).

## 2026-12-05 · MD.3 · Modulation ranges always visible, in the real app (👁)
- **What changed:** a control with a Depth cable now always shows the cable's range as a thin ring (knobs, dials) or
  band (sliders, envelope breakpoints), Serum / Vital style, with nothing selected. It lights up (wider, brighter, a
  depth handle) while the cable or its source block is selected, or while the pointer is over the control or its ring.
  Grab the ring at any time and drag it to set the depth; the knob body still turns the base; Alt+click the ring flips
  unipolar / bipolar; hovering the ring says so in the status bar. Several cables: one ring each, the selected (else
  the last one you dragged) outermost. Why it failed for you: the ranges only showed while the cable was "focused", and
  inside an opened instrument (your Basic Synth) a click on a cable selected the whole capsule and never focused the
  cable, so the Fold knob never showed a range. A click on a cable inside a capsule now selects the cable; pressing a
  ring no longer opens the knob's automation lane. Goldens `tests/views/golden/depth-ring-idle-vca.png`,
  `depth-ring-idle-wavetable.png`.
- **Please check:** whether the idle rings are visible enough (or too busy) on a patch with many cables; the ring's
  grab width on small zooms.

## 2026-12-05 · PB.7 · Plugin parameter strip, Configure, last-touched automation (👁)
- **What changed:** a plugin's node editor shows a strip of sliders under its picture (name, slider, value) for its
  configured params plus every automated, wired or MIDI-mapped one. The new sliders button in the node's title (left
  of the keys button) is Configure: while it is lit, a knob you move in the plugin's own editor joins the strip (one
  undo step each); off, moving knobs adds nothing. Cables dropped on a strip slider drive that param and end on the
  slider (with its range band); right-click a row → Remove from Strip (a wired / automated one stays). The plugin
  face (editor closed) shows the same params as its first knobs, with range rings. Moving a knob in the plugin makes
  it the track's automation parameter (the chooser in automation mode, the follow lane when lanes are shown, no lane
  made until you draw); drawing on it adds the param to the strip. Golden `tests/views/golden/plugin-param-strip.png`.
- **Please check:** the strip's look under a real editor (row height, name width); whether Configure should also
  open lanes when they are hidden; dragging cables onto strip rows at small zooms.

## 2026-12-06 · BR.Q · Recording from a track, type-to-jump menus, Transpose keys (👁)
- **What changed:** (1) Mon Auto no longer plays a track / Resampling source through the recording track (only Mon In
  does; Ext. In is as before; the take records either way). (2) Picking a track in Audio From now records its
  **Mixer** output (after fader, pan, activator), so the take has the level you mixed it at; the second chooser still
  offers Clips / each device. Existing projects keep the output they had (re-pick the track, or choose Mixer).
  (3) Every menu / dropdown: type to jump ("res" → Resampling, Enter); the matched letters are underlined; Backspace
  edits, 1 s without a key starts over. (4) New clips' Transpose is in **stp**. Click a knob in the clip popup: it
  gets a focus ring and the arrows move it (Transpose: a step; Shift: an octave; Detune 1 / 10 c; BPM 1 / 10); Delete
  resets, Enter types; any other key (Esc, Space…) works as before.
- **Please check:** the focus ring's look on the popup knobs; whether Shift+arrow should be the tuning's equave in
  non-octave tunings (it is 1200 c, your earlier call: Q349); whether Audio From should lose its device entries.

## 2026-12-06 · MD.4 · Range rings on every automatable control (👁)
- **What changed:** every control on a module's face or opened panel that drives an automatable param now shows a
  Depth cable's range, can be dragged for depth, Alt+clicked for polarity, and takes a dropped cable — through one
  panel mechanism, so new element kinds get it with no code. Knobs / sliders / dials keep their own rings; the rest get
  a generic one: a ring round a small squarish control (toggles, EQ nodes' Gain, the Noise slope), a band under a wide
  one (menus, tabs, number boxes, EQ strip boxes). Stepped controls (menus, tabs, toggles) show the range snapped to
  the steps it actually switches over. The Delay Tap's time slider: a band right under its groove, along its travel.
  EQ nodes: a cable dropped on a node drives its Frequency; the Frequency's range is a band under the node across the
  plot (it lines up with the frequencies it sweeps), Gain's a ring round the node. A ring now wins over the cable plug
  lying on it (on small knobs the plug used to cover the whole ring). The grab band is tighter (no longer an empty ring
  slot past the outermost ring) but never under ~4 screen px when zoomed out. Goldens
  `tests/views/golden/depth-ring-delay-time.png`, `depth-ring-discrete.png`, `depth-ring-eq-node.png`.
- **Please check:** the generic band under menus / toggles (placement next to tight neighbours); the EQ Frequency band
  across the plot (it takes presses along its 2-unit strip under the node); the Gain ring round a node.

## 2026-12-06 · BR.P · Analysers zoomed in: spectrogram stutter, PQ Meter gaps (👁)
- **What changed (spectrogram):** zoomed far in, the Spectrogram no longer stutters. Why it did: its picture's
  resolution followed the screen (1040 × 704 texels at your zoom 4.17) and the visual gate recoloured an eighth of
  that picture's rows on every paint, so UI frames took 1 – 2 ms with spikes of 10 – 25 ms; it also scrolled only at
  the 30 Hz readout rate (6 – 13 px a step zoomed in), and every zoom step that rested re-analysed at a new hop and
  drew the old history squeezed, with a blank band (the black strip in your shot). Now the picture has fixed
  resolution steps (256 / 512 / 1024 columns × 128 … 1024 rows), keeps its whole history across a zoom, costs a
  bounded amount per frame at any zoom, and scrolls every displayed frame once it moves faster than 60 px a second.
- **Other analysers:** the Oscilloscope, Band Levels and Loudness History no longer draw geometry for the part of
  the face that is off screen or finer than a pixel needs (3 – 5 × fewer vertices at zoom 8); the Stereo Spectrogram
  no longer rebuilds its canvas on every frame of a zoom. Not changed: the Waterfall (its 512-point slices: the
  costliest face zoomed in) and the Stereo Spectrogram's per-frame canvas upload.
- **From PQ Meter (the port was already at 1.0.21; these were the real gaps):** the second frequency scale is now your
  uncommitted "Log (soft lows)" (50 Hz corner) instead of the 700 Hz mel — on the Spectrum, Spectrogram and every
  other frequency axis; Spectrum: Channel (Mid / Left / Right / Side), Hold peaks forever, Display smoothing
  (0 – 200 ms), 1/9 and 1/4 octave smoothing (all under SET → ANALYSIS, at the bottom), and dragging Tilt, Smoothing
  or Window no longer drops the curve to the floor at each step. Goldens re-recorded:
  `tests/views/golden/device-meta-spectrogram.png`, `project-meta-spectrogram.png`.
- **Please check:** the spectrogram at high zoom while music plays (smooth? any banding while the gate settles after
  a loud / quiet change — it now recolours 48 rows a frame); whether 512 columns at zoom ≈ 2 look as sharp as before
  (it was 576); the "SOFT" scale chip and the look of that axis. Analyser motion in general still follows
  Preferences → Display (30 / 60 Hz): PQ Meter draws every frame, so 60 Hz is the closer match.

## 2026-12-06 · BR.S · 👁 Plugin editors: fast to appear, and the audit's bugs
- **What changed for you:** adding a plugin shows its block as the editor's plate at once ("Loading <name>…", then
  "Opening editor…"), the plugin loads after that frame and its picture follows — nothing but the plugin's own code
  blocks the window any more (before: the scan cache parsed twice per editor, the capture device, the OpenGL hooks
  and the capture session all ran on the UI thread). A project's node editors open as they come into view, one per
  frame. Window ↔ Node keeps the last picture (dimmed) until the editor is back. Zooming re-renders an editor only once
  the zoom has stood for ~0.5 s.
- **Fixed:** a knob stuck to the pointer after Configure added its strip row under the press (or the plugin resized
  itself mid-drag); an editor that took > 5 s to open once was disabled for the session even if you chose to wait; the
  resize preview jumping between two sizes; Configure flags leaking into the next project.
- **Look / feel:** the resize grip is in a thin foot under the picture and the strip (a plugin's own corner handle is
  reachable now); a clicked-into editor has a ring round its picture; Ctrl+wheel always zooms the patch; strip rows show
  the plugin's own value text and names, drag only on the slider, and a configured row has a × on hover; the plugin
  face has the Configure toggle too. Goldens `plugin-node-editor`, `plugin-param-strip`.
- **Please check with real plugins** (measured only through the test rig: Wider, Valhalla Supermassive, Serum 2):
  the first editor of a session, a project with several node editors, OpenGL editors (the tap now starts a moment
  after the open when the capture device is still being created), and that KB.2b's click behaviour is unchanged.
  `set PQ_EDITOR_TIMING=1` prints each step's ms to stderr.

## 2026-12-06 · BR.T · Matrix: stereo comes back the right way round (👁 by ear)
- **What changed:** at 4 and 16 lanes, Lanes → Matrix → Merge swapped left and right at Stages 2 and dropped the side
  signal at Stages 1 / 3. Now L stays left and R right at every lane and stage count, mid and side alike. 16 lanes at
  Mix 1, Stages 1 is 6 dB quieter than before (a new pattern); 4 lanes at Stages 1 pass a stereo pair unchanged and
  diffuse each ear on its own until Stages 3; 8 lanes are exactly as before (so is the stock 8-lane Reverb).
- **Please check:** a 4-lane and a 16-lane Reverb / Matrix by ear (width, level); whether 4 lanes are too narrow at
  Stages 2 (Q350).

## 2026-12-06 · MD.5 · Modulation rings: gestures, look, menu (👁)
- **What changed:** a ring always has a small handle and is clearly dimmer / thinner until it is lit; the hand cursor
  over it. Double-click a ring: default depth. Alt+click flips polarity on release (an Alt+drag no longer flips it).
  Shift mid-drag no longer jumps; a click on a ring leaves no undo step. A tick across the end of the travel when the
  range runs past it. Right-click a modulated control: "Modulation: <source>" submenu (Unipolar / Bipolar / Raw /
  Invert / Reset Depth). Each source on a knob has its own colour. The status names source and control
  ("Envelope → Wavetable fold: depth +4.5 % unipolar"). A knob's end ticks hide under its rings. The Phase
  Accumulator is a 0 … 1 source (new cables from it are unipolar over the whole depth). In the Device view the range
  the modulation is sweeping right now is a brighter segment on the outer ring. Lane tabs fill the page's width.
- **Please check:** the idle ring's weight and handle on small knobs (the Sampler face's Filter); the tick at the
  travel's end; the hand cursor; the lane tabs at odd widths. 39 goldens re-recorded (depth-*, lane-*, sampler-*,
  instrument-rack, panel-window-links, plugin-param-strip).

## 2026-12-06 · BR.U · 👁 Visual speed, round two: Waterfall, Stereo Spectrogram, Spectrum motion, idle repaints
- **What changed for you:** the Spectrum's curve now moves with the display (every displayed frame while its levels
  move and the plot is at least ~160 px wide on screen) instead of 30 times a second; everything else still follows
  Preferences → Display. The Waterfall costs a tenth of what it did zoomed in (0.4 – 0.65 ms a frame at canvas zoom 8,
  was 4.7; the picture is pixel-identical) and the Stereo Spectrogram uploads a seventh of the texels. Waveform
  overviews, deep-zoom sample windows, the browser's preview waveform and sample analysis no longer wait for the CPU to
  be idle (a recording's overview appearing late during playback).
- **Fixed:** the Oscilloscope's trace no longer goes blank when you change an option while frozen — FREEZE keeps a copy
  of the last 5.5 s and redraws the frozen moment through the new option (channel, window, timebase), however long the
  freeze lasts.
- **Quieter when nothing moves** (found by a sweep that attributes every repaint): a steady tone or silence no longer
  repaints the Spectrum, the Level Meter or a panel's meters (a compressor's GR meter at rest was repainted 30 times a
  second); the project patch's ruler repainted whole at every pixel the playhead moved (now its playhead column);
  resting the pointer on a route with a live meter repainted the whole canvas 30 times a second (now the readout's box,
  when its text changes).
- **Not changed (measured, listed in PROGRESS):** the Oscilloscope still follows the Display rate (moving it with the
  display would mean analysing every frame); the Stereo Image / Stereo Field / Phase Scope repaint at every poll while
  there is sound even if the picture is the same; lit cables repaint at the readout rate by design (their light flows);
  the Waterfall's wireframe mode is still heavy zoomed in (345k vertices, ~1.5 – 2.5 ms); the rendered-warp waveform is
  not progressive.
- **Please check:** the Spectrum's motion at your display's rate with music (and that 30 vs 60 Hz in Preferences →
  Display no longer changes how it moves when large); the Waterfall at canvas zoom 4 – 8 in the 3D, SIDE and TOP views;
  the Oscilloscope frozen while cycling CH / the timebase; overviews of a fresh recording while the transport runs.

## 2026-12-06 · EF.1 · 👁 Envelope Follower (sidechain ducking by cable, with lookahead)
- **What:** a new module, Envelope Follower (Tab menu / browser, next to the Compressor): the level of its input or of
  a Sidechain source (any track, Pre / Post FX) as a modulation source, the Env jack (0 … 1). Knobs Gain, Attack,
  Release; chips Peak | RMS, Lin | dB, Lookahead 0 / 1 / 5 / 10 / 20 ms; the Compressor's Sidechain section.
- **Try:** put it on the pad / bass track, pick the kick as Source, add a Utility after it, drag a cable from Env to
  the Utility's Gain and pull the depth ring negative: the track ducks under the kick. Set Lookahead 10 ms: the duck
  is in place before the kick's transient (the whole project plays 10 ms later; PDC lines everything up).
- **Please check:** the panel's look (the scope shows the level and Env, 0 at the bottom, 1 at the top: is a 52 ms
  scope the display you want, or a slow scrolling one?); whether Lin or dB is the better default for Scale; the
  default Attack 5 ms / Release 150 ms.

## 2026-12-06 · BR.V · visual speed round three
- **Warped clips fill in.** After a warp / transpose edit the clip's waveform no longer waits for the whole render: the
  part in view (nearest the playhead) is redrawn first, the rest follows range by range over the previous picture. Look
  for: a long Complex clip while zoomed in; nothing blank, nothing of an older edit flashing in.
- **Waterfall wireframe** (Solid surface off): drawn from cached, thinned curves. It should look the same as before at
  every zoom and view; the place to look is SIDE (peaks' tips) and TOP (the colours along a line).
- **Arrangement / mixer / Device view at rest**: nothing to see — they should simply not repaint when nothing moves.

## 2026-12-06 · SP.1 · sample picker on Tab in the arrangement
- **Try:** click a lane (so the arrangement has the keyboard), hover a spot on an audio track, press **Tab**, type
  `kick`. Up / Down play the sample (the browser's preview: its on / off, Raw / Sync and volume apply), Enter or a
  click places it on that lane at the pointer's snapped time, Esc closes. With the pointer off the lanes (over the
  headers) it lands on the selected track at the insert marker, as the browser's Enter does.
- **Most used:** the pill at the right of the search field (or Tab inside the picker) switches Relevance / Most used;
  the choice is remembered. With nothing typed the list is your most-used samples first. Counts come from every
  placement (picker, browser Enter, drag onto a lane, drop into / as a Sampler) from now on; rows say `used 3×`.
- **Look for:** it should read as the same menu as the node menu (panel, search field, highlighted row, open
  animation). Judge: hovering a row also plays it (Q?-SP.1-a: easy to make keys-only); the secondary text (folder ·
  length · bpm · key · uses) and its width; the picker's size (580 × 452).
- **Also changed:** the browser's preview volume now stays where you set it (each new preview reset it to −6 dB).
- **Not done:** no Most-used sort in the browser list; no Samples tab in the patch / circuit Tab menus (both in the
  question). Not checked in a live pqdaw.exe.

## 2026-12-06 · BR.W · plural block frame follows its face (ticket 2026-12-06_11-55-58)
- **What changed:** a plural (N-lane) block's page stack — the front page, the cards behind it, the All / lane tabs and
  the Spread column at its left — is now sized in the block's own unit (zoom × the block's S-drag scale), not the zoom's
  alone. S-shrink a VCA or Delay on a lane cable to 50 %: the page hugs the face with the same margin it has at 100 %
  (shot 2's look at every size), tabs and Spread buttons half-size too; at 200 % everything doubles. Before, the tabs
  kept full size and widened the page, so a shrunk face sat in the corner of a big empty page (shots 1 and 3).
- **Look for:** a very small block (S-drag to ~25 %) now has small tabs and Spread buttons — still clickable, but tiny;
  that is the "constant size relative to the object" rule taken literally. Say if you want a floor.
- **Unchanged:** at 100 % block scale nothing moved (lane-strip goldens pixel-identical). Not checked in a live pqdaw.exe.
## 2026-12-06 · MX.5 · Math inputs, Envelope Follower output
- **Math In A / In B**: a cable into a jack REPLACES the typed value (A × Env, not A × (1 + Env)); the value box below a
  cabled jack is dimmed. Unwired, the typed value (and modulation of it) is the input.
- **Modulating A / B** with a Depth cable is in units now: 100 % = ±1 (the status line reads "depth +0.5 units").
- **Envelope Follower**: no audio passes through any more — its output IS Env (0 … 1). Cable the signal to follow into
  it; take Env from its Out jack (new "Out" caption under Env) into Math In B or an Oscilloscope, or drag the Env dot onto
  a knob. Lookahead delays what Env meets (the pad is ducked from the kick's first sample).
- **Math face scopes** keep moving at any zoom (they froze when no other live display was on screen).
## 2026-12-06 · LV.1 · a spread's lanes on every value control
- **What changed:** the "all spread" lane values (FD.12) now show on linear controls as they do on the VCA dial: the
  Delay Tap's tempo slider (the shown control: Time, or Sync at its note values' places), sliders (the EQ strip's
  Gain), rich arcs and the XY pad (x along the bottom edge, y up the left) draw a tick per lane across the track (an
  off lane a hollow dot, the lane on its page long and bright, ticks on a dark underlay so they read over the fill), the
  range as a bar beside the track (under a horizontal one, left of a vertical one) and, with Spread on, a thin outline
  round the track. With Spread on, dragging along the track sets the range (right / up wider; Ctrl: the nearest end).
- **Number boxes** have no track: a thin strip along the box's foot (the box's width = the travel) with the range as a
  faint bar and a short tick per lane; the digits move up 2 px to clear it. The range in units ("Spread 100 Hz … 180 Hz
  on 8 lanes.") is in the hover info (bottom left) of every value control. With Spread on, the box is outlined in the
  accent and an up-drag sets the range.
- **EQ response display:** a band whose Frequency / Gain is spread shows its lanes as ticks through its node (along the
  row for frequency, the column for gain) with a faint range bar; the drag there still moves the band (set the range on
  the strip's controls).
- **Goldens:** tests/views/golden/lane-values-delay.png (Delay Tap, Even spread, lane 3 off, tool on),
  lane-values-slider.png (EQ: Band 1 Gain slider + Frequency number box, Random spreads, the node's ticks).
- **Look for:** the number box's strip is small (ticks 3.5 px); the gain ticks on the response node pile up near the node
  for a narrow range. Not checked in a live pqdaw.exe.
## 2026-12-06 · LV.2 · Matrix routing view
- **Where:** a small chevron under Guard on the Matrix face. Click it: the block grows downward (same place) and shows the
  routing — input dots left, output dots right, a micro cable for every input → output weight at the current Mix.
- **Read it:** orange = adds, blue = subtracts; brighter / thicker = more. Mix 0: straight lines only; Mix 1: every lane
  to every lane at equal strength. Stages > 1: one bundle per stage ("Mix 1", "Mix 2" …), with each lane's delay drawn
  as a bar between them. Lanes switched off by the lane mask are dimmed. A modulated Mix draws a ghost of the cables.
- **Look for:** 16 lanes × 4 stages is dense (lines get thin); say if you want a taller view or a cap. Folding is view
  state (not undoable). No hover highlight (left out). The Matrix face goldens moved only by the chevron. Not checked
  in a live pqdaw.exe.
## 2026-12-06 · CV.2 · Convolution Reverb face 👁
- **Where:** Tab → "Convolution Reverb". The face (332 × 220): the IR's name at the top right (click it: Room, Hall,
  Plate, Chamber, Spring, then "Sample…"), the IR display under it, a row of IR knobs (Start, Length, Stretch, Decay,
  Reverse) and the six live knobs (Mix, Predelay, Low Cut, High Cut, Width, Gain).
- **The built-ins are presets:** choosing one sets its IR and Predelay / Low Cut / High Cut / Width / Gain; Mix stays.
  "Sample…" opens the sample picker (Tab in the arrangement's picker); Enter / click makes that file the IR (no clip).
  Dropping a sample from the browser or Explorer onto the reverb does the same.
- **Display:** the IR's decay in dB over its whole length; the parts Start / Length cut off are dim, the kept part lit;
  Reverse draws the kept part mirrored with a ◀; Decay bends its tail down. RT60 (measured from the prepared IR) top
  right, the IR's length bottom right. The IR knobs move the display while dragged; the IR is re-prepared on release.
- **Listen for:** whether the five built-ins sound distinct enough (Room short with early reflections, Hall long and
  dark, Plate bright and dense, Chamber mid-forward, Spring a dispersive "boing" train); the Spring is synthetic.
- **Golden:** tests/views/golden/convolution-face.png (the Hall, Start 0.15 s, Length 2.4 s). Not checked in a live
  pqdaw.exe.

## 2026-12-07 · BR.X · audit fixes (Convolution Reverb, sample picker, depth in units) 👁
- **Convolution face:** Decay and Length at their top now read **Off** / **Full** (typing "off" / "full" sets them).
  Start past the IR's end shows "Start is past the IR end" on the display (the wet signal is silent; not clamped).
  IR edits no longer stall the UI: the IR is prepared on a background thread (the display may show the new trim a
  moment before the RT60 updates); a second edit during a swap's 43 ms fade waits for it instead of clicking.
- **Sample picker (Tab):** hovering the list only highlights — the arrows and a click audition; a nudge of the mouse after
  arrowing does not move the highlight. With no search text the sort pill shows **Most used**, dimmed, and Tab / clicks
  do nothing (the list is most-used-first there anyway); holding Tab no longer flips the sort. A background scan keeps
  your highlighted row and scroll. Ctrl+S and the panic chord work while it is open. The help line says where Enter puts
  the sample (the lane under the pointer / the selected track at the insert marker / "Set Convolution IR"). Tab with the
  pointer outside the arrangement places at the insert marker, not on a random lane.
- **Depth in units (VCA / Math number knobs):** the arc follows the pointer while dragged (the drag is scaled by how much
  knob travel one unit spans there, at least a quarter of the travel for ±1), and an arc is drawn at least 4 % of the
  travel wide so it stays visible and grabbable where the curve is coarse. The depth itself still tops out at ±1 unit
  (MX.5's design).
- **Not checked in a live pqdaw.exe.**

## 2026-12-07 · SI.1 · Stereo Imager engine + plain panel (the draw-on-image face is SI.2)
- **Where:** Tab menu / browser → "Stereo Imager". Panel: Swap, Lin | Min, Boost on top; Scale slider left of the Stereo
  Image display, Wide right of it, Pan below, the Phase Scope under that (both displays show the module's output).
- **L/R EQ is a FIR, not a bank of bells:** you said "bell filters"; the drawn pan curve is turned into one filter pair
  (2047 taps at 48 kHz) — in Minimum mode that is what an ideal bell bank converges to, it takes any curve without a
  band fit, and Linear mode comes from the same design. Measured: within 0.1 dB of the drawn gains from 200 Hz up,
  within 0.7 dB below (features narrower than ~100 Hz are smoothed).
- **Lin** delays the track by 21.3 ms (reported: other tracks are compensated); **Min** has no latency. A new module
  is Lin (Q?-SI.1-b).
- **Not yet reachable in the app:** the curve itself. SI.1 has no curve editor, and no existing panel element can list
  the presets (Init, Bass Centre, Alternating, Tilt: `ops::setImagerPreset`), so the EQ stays flat until SI.2. Swap,
  Wide and Pan work now. Scale / Boost take effect on release.
- **Listen for (Wide):** whether 100 % sounds like "full stereo" without an echo on transients or a comb colour (8 ms +
  three all-passes); mono sum must be unchanged at every setting.
- **Convolution Reverb, changed here:** it was fed the mono mid of a stereo cable (a left-only sound reverberated on
  both sides at equal level). It now convolves L with the IR's left and R with its right, as its description says: a
  hard-panned source keeps its side in the wet signal. Listen that the reverb still sounds wide enough on mono sources
  (the built-in IRs are decorrelated L / R, so it should).
- Not checked in a live pqdaw.exe.

## 2026-12-07 · SI.2 · Stereo Imager face: draw the pan curve on the Stereo Image
- **Where:** Tab menu → "Stereo Imager". The Stereo Image in the middle now carries the pan curve (dashed centre line).
- **Try:** drag on the picture to draw — up is frequency, across is left … right; the stroke replaces the curve over
  the frequencies it covered and becomes a few nodes on release (one undo). Drag a node (Shift fine, Ctrl keeps its
  frequency), double-click a node to delete, double-click the empty picture to add one, right-click for Reset curve
  and the presets (Init, Bass Centre, Alternating, Tilt, Pseudo Stereo).
- **Scale** (left, −200 … +200 %): off 100 % the drawn curve dims and a brighter line shows what is heard; negative
  mirrors it. **Wide** right (0 in the middle), **Pan** under the picture, Phase Scope below. Double-click a slider =
  its default.
- **Listen for:** the sound follows while you draw and while you drag Scale / Boost (short crossfades, no clicks, no
  zipper); a mono source should sit where the curve is on the picture (the curve is drawn at the picture's position,
  Q?-SI.2-a). Pseudo Stereo on a mono source: wide without an echo (the bands under ~100 Hz wide are smoothed).
- **Changed elsewhere:** the Convolution Reverb's Start / Length / Stretch / Decay / Reverse are now heard while
  dragged too (same mechanism; Q?-SI.2-b).
- Not checked in a live pqdaw.exe; Wide's decorrelator not tuned by ear.

## 2026-12-07 · SI.4 · Stereo Imager: compact Phase Scope, slider dots (lane cables NOT done)
- **Where:** Tab menu → "Stereo Imager". The panel is 100 units shorter (300 × 292).
- **Phase Scope:** now a strip a third as tall: +3 dB at the top, −inf at the bottom on one compressed scale (0 dB
  sits at about three quarters of the height, −6 dB just under half), labels +3 / 0 / -inf only. No SET / FREEZE chips
  on it: **right-click the strip** → Settings, Freeze (checked while on). Settings opens the sheet beside the strip.
  Hover still reads frequency + dB. The stand-alone Phase Scope module is unchanged.
- **Dots:** small dots left of the Scale and Wide grooves at −100 %, 0, +100 %, and above Pan at 0. Say if they
  should be brighter or larger (they use the tick colour, radius 1.1).
- **Also changed:** a display inside a module panel now shows its settings sheet when it opens beside the display
  (it was placed there but never drawn or clickable).
- **Not done — lane cables (C):** needs your decision first, see Q?-SI.4-a: a lane is one mono channel, so "a stereo
  pair per lane" has to mean lane pairs (0+1, 2+3, …), and splitting pairs for any N needs either new width rules in
  the compiler or the module carrying its own N like Merge.
- Not checked in a live pqdaw.exe.

## MX.7 · Math face 👁 (2026-12-07)
- **Reach it**: Tab menu → Math on any track (it spawns closed as its face). Fresh: `A * B` with B typed 1, so audio passes.
- **Look at**: the equation box across the top; under it a row per letter — jack, letter, value box, a small green scope
  strip of that input —; the big Out scope (blue) on the right; below: Tolerance (only with `==` / `!=`), Oversample, the
  Out jack at the right. Strips and Out are the same samples on one time base (triggered on the first letter).
- **Try**: click the box, type `A*(1-B)`, Enter (two rows). Type `A*(1-B) + C*D`: the face grows to four rows. Type
  `A + (B` and Enter: the box stays open, the message under it, a red mark where the bracket is missing; fix, Enter.
  A very long equation shrinks, then ends in "…" (hover shows all of it); while typing it scrolls with the caret.
- **Right-click the box**: the radial menu, now with **Functions** (sin, tanh, abs, … , if) and **Patching** (duck
  `A * (1 - B)`, xfade `lerp(A, B, C)`, ring `A * B`).
- **Judge**: strip colour (all inputs green, Out blue — not a colour per row); row pitch 24 at 1:1; Out jack moved to the
  bottom right; whether five or more letters (face 208+ tall) still reads at your usual zoom.
- Goldens: tests/views/golden/math-face-{1var,2var,gate,4var,error}-{1x,2x}.png.

## SL.1 · Stereo lanes: the Matrix's Stereo | Mono cells 👁 (2026-12-07)
- **Reach it**: Tab menu → Lanes, Matrix, Merge on a track, cabled in that order. The Matrix face's top row is now the
  name, a narrower N chip and two cells **Stereo | Mono** (Mono lit).
- **Try**: click Stereo — Lanes, Matrix and Merge all switch in one undo step, N stays, the cable's badge still says the
  lane count. A hard-left sound stays left through the Matrix. Click Mono to go back.
- **Judge**: the top row's fit (the N chip went from 100 to 58 wide to make room); the cells' wording.
- **Known, for SL.2 / SL.3**: only the Matrix has the cells; the N chip still offers 16 on stereo lanes (refused);
  an EQ's response display on a lane tab shows the wrong channel on stereo lanes; Compressor / Limiter / EQ L/R / Utility
  are still refused on stereo lanes. Not checked in a live pqdaw.exe.
- Goldens: tests/views/golden/matrix-face*.png, matrix-route*.png (the top row only).

## SL.2 · Stereo lanes in the views 👁 (2026-12-07)
- **Reach it**: Tab menu → Lanes, Matrix, Merge on a track, cabled in that order; click **Stereo** on any of the three.
- **Look at**: Lanes and Merge now have the **Stereo | Mono** cells too, beside their name (the N chip under them as
  before). Unpack, Pack and Spread have no room on the face: right-click the block → **Stereo Lanes** (a check mark; it
  is in the menu of every lane module, the Matrix too).
- **Try**: on stereo lanes the N chip's **16** is faint and does nothing (2 | 4 | 8 only). The cable badge reads
  **"4 st"** (hover: "4 stereo lanes"). A module between Lanes and Merge has N tabs, not 2N; a tab edits the lane (both
  its channels), a double-click switches the lane off. With a lane tab selected, switching Stereo ↔ Mono keeps the tab
  (16 mono → Stereo makes 8 lanes: a tab on lanes 9 – 16 goes back to All).
- **Judge**: the "4 st" badge wording; the faint 16 (rather than removing the cell: the cells do not move when the kind
  changes); Stereo | Mono squeezed beside "Lanes" / "Merge" (58 wide); menu-only on Unpack / Pack / Spread.
- **Fixed**: an EQ's response display on a lane tab now draws that lane on stereo lanes (it drew channel k, half the
  time another lane).
- Goldens: new `stereo-lanes-rack`, `lanes-face-lanes-stereo`; moved on purpose (the new cells on Lanes / Merge):
  see the PROGRESS entry. Not checked in a live pqdaw.exe.

## SL.3 · Compressor, Limiter, EQ L/R, Utility, Stereo Imager, Convolution Reverb on stereo lanes 👁 (2026-12-08)
- **Reach it**: a track with Lanes → Matrix → Merge, the Matrix set to **Stereo**. Put a Compressor (or Limiter, EQ in
  L/R or M/S, Utility, Envelope Follower, Stereo Imager, Convolution Reverb) on the cable between Matrix and Merge.
- **Before**: the cable into it turned red ("merge the lanes first"). **Now** it plays: one instance per lane, each
  with its own detector / filters / tail, all sharing the module's knobs.
- **Try**: a lane tab on a knob (Threshold on lane 3) changes that lane only; the lane dots switch lanes off (they pass
  untouched and cost nothing); on **Mono** lanes the cable is still refused and says to switch the lanes to Stereo.
- **Judge / known**: the Stereo Imager's image and phase scope show the **sum of the lanes**; the Compressor's and
  Limiter's meters and the Envelope Follower's scope show the **first lane** (Q?-SL.3-b: max over lanes, or the selected
  lane page, would need more). The Reverb module is not run per lane (out of scope: Q?-SL.3-a; untested on a lane cable). A new Stereo
  Imager / Convolution Reverb on MONO lanes is now refused instead of playing something undefined. Not checked in a
  live pqdaw.exe.

## 2026-12-08 · SL.4 · spread past 0 inverts
- **Try**: Spread tool on, drag a knob up (range opens), then down past where it closes: the ends cross and the lanes'
  ticks run the other way (hover text says "(reversed)"); Ctrl-drag one end past the other does the same. Not checked live.

## MX.11 · The circuit area on the Math face 👁 (2026-12-08)
- **Reach it**: Tab → Math, type an equation with more than one operation (`A * (1 - B) + sin(C)`). The face grows a
  framed **circuit area** across its width, under the letter rows and the Out scope, over Oversample / Tolerance / Out
  (284 × 132 on the full face; 164 × 96 on an inner module's compact face). One-operation equations look as before.
- **What is in it**: the inner Math modules as real blocks with their own (compact) faces and cables, the letters
  entering through sockets on the area's left edge (labelled A, B, …), Out leaving on its right edge. No open / close:
  **Ctrl+wheel into the area**. Zoomed out the inside is outlines only, then faces, and once the inner faces are about
  3/4 size on screen they become editable.
- **Try (zoomed in)**: drag a cable from one inner module's Out jack to another's input — the equation at the top
  rewrites itself; click an inner module and press Delete; click an inner equation box and type `cos(2 * A)` (that
  module then gets its own area: two levels); Tab over empty area space adds a node into the Math module. Ctrl+Z undoes
  each. At normal size a click on the area just selects / drags the whole module.
- **Decided**: the area always fits its inside (after a drop or an add the inside rescales a little: Q?-MX.11-a);
  dragging an inner block out of the area takes it out of the Math module (as out of an opened group); S-resizing an
  inner block does nothing (its size is the area's). Deep nesting needs a lot of zoom (max zoom 8: Q?-MX.11-b).
- **Judge**: whether 132 units is the right height for the area on the full face, whether the socket labels read, and
  whether the inner faces should stay hidden (outlines) at the zoom where the outer face is comfortable to read.

## SL.5 · Stereo Imager: its own curve and Scale per lane 👁 (2026-12-08)
- **Reach it**: Lanes (Stereo, 4) → Stereo Imager → Merge. Click a lane tab on the Imager (e.g. lane 3).
- **Now**: drawing on the image on lane 3's page draws **lane 3's own curve** (All's curve shows faintly behind it;
  the tab gets the "own values" mark). The right-click menu on that page has **Reset lane curve** (back to All); its
  presets and Reset curve apply to that lane. On All's page the curve is All's, as before.
- **Try**: Spread (the column's cell) then drag the **Scale** slider: Scale spreads over the lanes (ticks on the
  slider); on a lane page Scale / Boost set that lane only. Reset Lane / Copy Lane to All include the curves.
- **Judge / known**: a lane's Scale and Boost are always All's plus that lane's offset / spread, even when the lane has
  its own curve (Q?-SL.5-a). The Convolution Reverb's prep knobs get lane tabs and spread through the same mechanism
  (not tested by render). Not checked in a live pqdaw.exe.

## 2026-12-08 · MX.12 · Function plot on the Math face 👁
- Where: a full-width plot (284 × 88) across the Math face under the letter rows and the Out scope, above the circuit
  area. Chosen over "beside the Out scope" because the right column is only 136 wide and, with 1–2 letters, 70 tall: a
  plot there would be a thumbnail, and a log-frequency response needs width. The face grows by 96 units whenever the
  equation reads a letter; compact (inner) faces and the no-equation state have no plot.
- Look at: `A * (1 - B)` — a line whose slope follows B as you drag / type it; `A > B` or `floor(4A) / 4` — clean
  vertical steps; the dot riding the curve while audio plays; `0.1 * A + 0.9 * y[-1]` — a lowpass magnitude response
  (dB, 20 Hz … Nyquist); `tanh(A + 0.9 * y[-1])` — "nonlinear with memory: no single curve"; `A + y[-1]` — "unstable".
- Open: whether the extra face height is too much next to the circuit area on 4-letter faces (a fold / toggle for the
  plot would be the next step); goldens math-plot-{steps,response,nocurve}-{1x,2x}.

## 2026-12-08 · TD.2 · Transient Detector face, Envelope Mode chips 👁
- Transient Detector (434 × 182): a 2 s scrolling scope across the top-left — the input level in grey, Amount in the
  accent colour, a short ink mark at the top edge (and a faint line through the plot) at each bang. The Threshold is the
  dashed line on the scope: grab it and drag up / down (Shift: fine, double-click: default); a press elsewhere on the
  scope still moves the block. Below: Threshold / Retrigger / Focus knobs, the Amount source (drag onto a knob), the
  Amount and Bang jacks, the Lookahead chips; the Sidechain section on the right.
- Envelope: Gate | Trigger chips under the shape; the panel grows from 208 × 128 to 208 × 146 (the shape keeps its
  size). Where it is embedded (the Wavetable Synth's Envelope tab, the Operator, the Sampler) the embed rects were not
  changed, so the whole Envelope panel is fitted ~12 % smaller there — look at those tabs; the alternative (shrinking the
  shape inside a 128-tall panel) made the editor itself 15 % smaller everywhere.
- Open: whether the scroll span (2 s) and the tick colour (ink) read well on real drums; the scroll / ticks / level-line
  styles are general trace-scope features, so other faces can use them. Goldens transient-detector-panel,
  transient-detector-ticks, module-envelope-panel (moved). Not checked in a live pqdaw.exe.

## 2026-12-08 · MB.2 · Multiband Split face 👁
- The panel is 380 wide for every band count (it grows 24 per band row). Header: Bands 2 | 3 | 4 | 5, Slope 6 | 12 | 24.
  The filter display: log 20 Hz – 20 kHz, +24 … −36 dB; each band's region tinted faintly and its curve in its colour
  (Low coral, Low-Mid amber, Mid green, High-Mid cyan, High blue-violet: the colours follow the band's NAME, so "Mid" is
  green at 3 and at 5 bands), the total (what Out carries) as a thin mint line, the input spectrum faint behind.
- Crossover handle: the thin vertical line with a small knob on the axis — drag left / right (Shift: fine), its value
  shows at the top while dragging, double-click: back to its default; it stops 1/6 octave short of its neighbours.
  Band dot: on its curve at the band's centre — drag up / down for the gain (its dB shows), double-click: 0 dB.
- Rows: swatch + name + gain (or "muted"), a small Gain knob in the band colour, S, M, the range text, the band's jack
  at the right edge. A muted band, or the others while one is soloed, are dimmed on the display and in the row.
- To look at: the curve weights against the spectrum, the handle knobs' size (5 × 9 units), whether the total line is
  wanted. There is no light theme in the app yet, so "legible in light" is by choice of mid-lightness colours only.
  Goldens multiband-split-face, multiband-split-face-5, multiband-split-face-solo. Not checked in a live pqdaw.exe.

## 2026-12-08 · TI.1 · face type-ins behave like text fields 👁
- Every type-in a face draws (the Math equation box, panel knob / number type-ins, arp steps, the tempo micro bar, the
  rich knob's value / range / markers, the sampler's root and ratios) now draws its text unchanged with a thin caret bar
  in the ink colour (no more '|' character shifting the text), blinking at 0.53 s like the app's text fields, and a
  selection highlight (theme text.selection) behind the glyphs.
- Mouse: click places the caret, drag selects, Shift+click extends, double-click selects a word, triple-click all.
  Clicking the closed Math box opens it with the caret where you clicked (the typed text now keeps the closed box's size,
  12 px instead of 11, so nothing jumps). Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z) undo / redo inside the box (a run of typing is
  one step); Esc still drops the whole edit; Ctrl+Left/Right etc. verified through the window.
- Bug 2026-12-08_17-25-29: the Math box no longer stays on "?" after a rewire; while the circuit is no equation it shows
  "? — <reason>" in small text (e.g. "nothing reaches Out").
- Look at: golden math-face-typing-{1x,2x} (selection + caret), math-face-error (moved: no '|', 12 px). Selection colour
  on the light face bodies is the UI's text.selection — check it reads. Not checked in a live pqdaw.exe.

## 2026-12-08 · MX.14 · z-plane view on the Math face 👁
- Type a filter with memory (`0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 1.6 * y[-1] - 0.81 * y[-2]`): the plot opens on the
  z-plane — |H(z)| in dB as a lit, height-tinted surface over the disc |z| <= 1.3, the unit circle traced on it in the
  curve colour (the frequency response wrapped round), zeros o where it meets the floor, poles x on their peaks (a
  stalk down to each shadow on the floor; top-down: the classic plot). The chips at the top right
  switch to the Response curve and back (remembered while the module's panel is rebuilt; not saved).
- Drag to turn (sideways: azimuth; down: up to the top-down classic pole-zero plot at 90°), double-click resets.
- Your bug case `X - (A * X + X[-1] - A * y[-1])` now plots against X (the first letter read through a delay), so it is
  exact: one pole at A, a zero at 1 / (1 - A) — at A = 0.6 the zero (2.5) is off the disc and counted in a label.
- `tanh(A + 0.9 * y[-1])` shows its small-signal pole at rest (labelled); `A + 1.1 * y[-1]` shows the pole outside the
  unit circle in red with "unstable". Judge: is the surface legible at the face's 284 × 88 size; is the height tint /
  lighting readable; should the disc reach further than 1.3 (roots beyond it are only counted)?
- Goldens: math-zplane-{biquad,topdown,unstable,smallsignal,filter}-{1x,2x}; math-plot-response / -nocurve show the chips.
## 2026-12-08 · BP.1 · Bypass button on every module face 👁
- Every module in the circuit view (stock modules, user groups, native engines, plugins, visualisers, note devices; not
  atoms or value blocks) has a small Bypass square at its face's top right — the device chain activator's look: yellow
  while the module is on, grey when bypassed. Closed faces have no header, so it sits inside the face's top-right
  corner (2 units in, 10-unit square, 14-unit hit box, scaled with the face). An opened group has it in its title strip,
  left of the panel-window button; plugin editors / plugin faces left of their strip buttons.
- Compact Math faces (inside a Math module) show it only while the pointer is over them — and always while bypassed,
  so a bypassed one can be found again (the spec says hover only: say if it should hide then too).
- Click: bypass / un-bypass that module, or the whole selection when it is selected; one undo step; works inside open
  groups. A bypassed face keeps its "off" veil (dimmed) with the button drawn over it at full strength. Info line:
  "Bypass (on/off)".
- Sound: in a circuit a bypassed module passes its main input to its main output when both are the same signal
  (Compressor, EQ, Multiband Out …); oscillators / envelopes / LFOs give silence; a Multiband Split's band jacks go
  silent. In the device chain a bypassed device is still skipped (so a bypassed oscillator there passes what comes
  before it — unchanged).
- Look at: goldens bypass-stock-module / -off, bypass-user-group, math-area-bypass-hover-1x; the corner square over
  faces whose top-right corner has a control near it (Saturator's Type menu, Utility's Gain label). Not checked live.

## 2026-12-08 · MX.15 · long delays in the Math module 👁
- What to look at: type `A + 0.5 * y[-100]` (or any `X[-n]` up to 65536) into a Math module. Inside (zoom into its
  circuit area) the delay is ONE module whose compact face shows "100 samples" under its row; click that number, type
  another, Enter: the outer equation follows (one undo step).
- The z-plane of a 100-sample comb: 100 poles round the circle at radius 0.5^(1/100), 100 zeros at the centre, the mesh
  with 256 spokes so the 100 peaks are resolved; above order 64 the poles come from a background job ("computing poles
  ..." for a moment). Response: the comb's 100 peaks. Goldens math-zplane-comb-{1x,2x}, math-plot-comb-{1x,2x},
  math-area-delay-{1x,2x}.
- Behaviour change: a nonlinear loop that oscillates (e.g. `tanh(A + B - 2 * y[-1])`) now shows the small-signal poles of
  its unstable rest point (labelled unstable) instead of "no rest point"; "no rest point" is now only for an equation
  with no steady state at all (`softclip(A) + y[-1] + 1`). A very slow pole (`A + 0.99999 * y[-1]`) now draws its curve.
- Not checked live in the app.

## 2026-12-08 · BR.Y · Math tickets round one 👁
- Response plot (tickets 17-07-55): a second, mint line is the PHASE of the filter in degrees (legend under the chips,
  e.g. "phase 0 ... -180 deg", ticks at the right edge). Type `A * X + X[-1] - A * y[-1]`, pick Response: the amber
  magnitude stays flat at 0 dB (correct for an allpass) and the phase falls from 0 to -180. With A = 0.97 the fall sits
  right under 24 kHz (nothing audible); A = -0.97 puts it at 232 Hz. Goldens math-plot-allpass-{1x,2x}; moved:
  math-plot-response-{1x,2x} (the phase line added). No phase on dense combs (order above ~11) or in the z-plane view.
- z-plane / Response with coefficients on cables (ticket 20-36-25): now recomputed at every readout tick the values moved
  (30 Hz by default, 60 Hz with Preferences > Display at 60) instead of at most 15 a second. If 30 Hz is still not
  smooth enough for you, the readout rate is the knob; say if the plot should run faster than the other scopes.
- Inner modules in a Math face's circuit area (tickets 20-36-25, 20-51-34): no more empty rectangles. Until an inner
  module is large enough to edit (on-screen scale 0.75) it is a sketch: its box with its equation fitted at 8 to 16 px
  and its cables and jacks drawn; from 0.75 the real face, as before. Decision to check: the real miniature faces used
  to appear from scale 0.3 (unreadable 3 to 6 px text, not clickable); they now appear only at 0.75. Very small boxes
  (under 10 px tall) show no text, only box and cables. Goldens math-area-sketch-z{1,2,3}-{1x,2x} (the ticket's biquad
  at zoom 1, 2, 3.977); moved: math-area-face-{1x,2x}.

## 2026-12-08 · BR.Z · recording leftovers, cable deletes, refused cables after a Merge, crossover rings 👁
- Recording (ticket 12-06_12-07-47): record on an audio and a MIDI track, press Space. The red live waveform / red
  note marks / red top edge must be gone as soon as the take's clips appear (within a frame or two of the stop), with
  nothing red left on any row. Before, they stayed painted over the clips until the next transport action.
- Circuit view (ticket 12-07_16-53-42): delete a cable — a main-path cable, the notes' cable, the one into the mixer, a
  modulation cable; then Ctrl+Z. No module, group member, mixer or other track's module may move. Side effect to look
  at: a mixer that had to be held where it was now counts as PLACED (it no longer follows the lanes' right end; its
  menu's Home puts it back), and the band keeps the height it had (Reset Layout gives it the layout's own again).
- Matrix + Merge (ticket 12-07_07-32-17): NOT what the ticket asks for yet — see Q?-BR.Z-a. What changed: the red "!"
  cable is now consistent. With a Merge in the loop the cable back into the Matrix is red and says why (a stereo signal
  into a module set to 8 lanes), also after deleting and redrawing it; before, redrawing looked like a fix but the
  Matrix's own input stayed cut inside the closed module and it played nothing. Taking the Merge out makes the loop a
  lane cable of 8 again in the same edit.
- Multiband Split (MD.6): a cable into Crossover 1 / 2 shows its range as a band under the crossover's knob on the
  frequency axis (drag it = depth, Alt+click = polarity), like an EQ node's frequency; a band's dot shows its Gain's
  ring. No golden moved.
- Not checked live in the app.

## 2026-12-09 · MX.16 · Math programs (several lines), sr / nyquist, plot at display rate 👁
- Program editor: hover a Math module's equation box: three bars appear at its right end. Click them (or press
  Ctrl+Enter in the box): a bubble opens under the box with the whole text in a code field (line numbers, own undo).
  Type lines `name = expression`, the last line is the output; Enter = new line, Ctrl+Enter or a click outside sets
  it (one undo step), Esc cancels. A refused text stays open with the reason marked where it is wrong. Goldens
  math-program-editor-1x (the bubble), math-program-face-{1x,2x} (a program's face).
- A program's box shows its last line after "..." and keeps the bars lit; clicking anywhere on such a box opens the
  bubble (one-line equations still type in the box). Moved goldens: math-face-typing-{1x,2x}, math-face-error-{1x,2x},
  math-area-bypass-hover-1x (the bars show while typing / hovering).
- Your band-pass from ticket 2026-12-08_20-51-34: opening that project now shows the module's program instead of
  "? — a module inside feeds back on itself (y)". Its made-up names are W, m2 … m5 (your inner modules are all called
  "Math"); rename an inner module and the line takes that name.
- Decisions to check: (1) `A = B` on the last (or only) line is still the comparison; only `out = …` assigns there.
  (2) Single letters are case-insensitive as before, so a line named `a` IS the letter A and cannot coexist with an
  input A. (3) The z-plane / Response plot is shown only for programs that are one expression; a program with a
  feedback line (your band-pass) has no plot yet.
- `sr` and `nyquist` work in any equation (`2 * pi * A / sr`, `min(A, nyquist)`); they follow the module's Oversample.
- Plot with cabled coefficients: now repaints every display frame the values move (orders up to 64).

## 2026-12-09 · BR.Z2 + VC.1 · stereo cables fan out to lanes; the VCA's DC button 👁
- VCA (VC.1): the dial has a small **DC** button under its chevron. Off (the default, grey): the VCA is what it was. On
  (yellow) and nothing cabled into the VCA's input: the input reads a constant 1, so the VCA puts out its gain value —
  the knob plus whatever is cabled into the gain (an offset / adder / DC source); on a lane cable one value per lane.
  With a cable in the input the button stays lit but does nothing (the cable wins): say if it should dim instead. One
  undo step; saved with the project. Goldens module-vca-panel (off), module-vca-panel-dc (on): look at the button's
  place — it sits inside the dial's disc, close under the chevron, and the pointer line crosses it when the knob points
  straight down. VCAs in projects saved before this have no button (no migration): place a new VCA.
- Fan-out (BR.Z2, ticket 12-07_07-32-17): a plain stereo cable into a Matrix / Merge / Unpack set to N lanes, or joining
  a lane cable anywhere (an adder in a feedback loop, a Delay Tap on the lanes), is no longer red: it plays, copied to
  the lanes as the Lanes module would (L to the even lanes, R to the odd; on stereo lanes the pair to every lane), and
  is drawn as a normal cable with no "!" and no lane-count badge. The ticket's project now plays its Merge → VCA →
  Matrix feedback. Still red, with a reason: two different lane counts meeting, lanes into a mixer or a stereo-only
  module. The block menu's "Wrap in Lanes / Merge" is still there (its Merge is what lanes need before the mixer).
- Side effect seen in a golden (lane-values-slider): an EQ on a lane cable fed from a stereo source now draws its
  response curve where it showed "no curve".
- Not checked live in the app.

## 2026-12-09 · MX.17 · plots for programs with feedback lines; inputs by cable 👁
- Your band-pass (program or hand-built circuit) now has its plot: z-plane with the two poles and the zeros at 1 and
  -1, Response with the +6 dB peak at the cutoff and the phase. Type another cutoff / Q or cable them: it follows.
  Goldens math-program-bandpass-{1x,2x} (z-plane), math-program-bandpass-response-{1x,2x}.
- Inside a Math module's circuit area (zoomed in far enough to edit): press on an inner module's INPUT jack and drag: a
  cable comes out of it (no W key needed any more; W still works). Drop it on an output or on an edge point A, B, …
  to connect. Take it to the area's left edge where no point is: a ringed ghost point with "+ D" appears; release:
  the module gets input D (jack and value row on the face), cabled to that jack, and the text shows D. One undo step.
  Golden math-area-edge-input-1x (the ghost).
- To check: (1) the new edge point is placed with the others (evenly spaced, last), not exactly where you released.
  (2) A plain press on any still input pin now draws a cable, in every circuit view; orbiting main inputs still slide
  on a plain drag. (3) Dropping an inner output on the Out point still ADDS a cable (sums); "replace what feeds Out"
  is not built. (4) An input that ends up read by nothing keeps its jack and row until the text is typed again.
- The two math-face-error goldens re-recorded in MX.16 were viewed and are right (bars at the box's right end).
- Not checked live in the app.

## 2026-12-09 · CB.1 · orthogonal cables for signal wires 👁
- Every cable that does not end on a knob / parameter (audio, notes, lane ribbons, main-path links, group sockets) is now
  a right-angled path: out of the output to the right, one vertical at the midpoint, into the input from the left; a
  cable back to an earlier block goes out, round under (or over, or between) the two blocks, and in. No physics on
  these: they are simply where the ports are. Cables onto knobs still hang and swing as before.
- Try: hover a cable — the middle segment lights up and the cursor becomes a left/right (or up/down) resize arrow; drag
  it. It snaps lightly to its automatic place and to one lane beside any other cable's segment (hold Alt while
  dragging for no snap). Drag it across a neighbour: they swap order and stay a lane apart. Double-click a segment:
  back to automatic. Right-click a cable: Automatic Route, Tidy Cables (selected ones, or all in the view); Tidy Cables
  is also in the band / rack menu. One undo step per drag; saved with the project; the offset moves with the blocks.
- Cables sharing a channel are spread into parallel lanes automatically so they never sit on top of each other.
- Goldens to look at: ortho-bundle, ortho-feedback, ortho-lanes-1x / -2x (new); project-cables, project-patch-overview,
  lanes-cable, math-area-zoomed-1x (re-recorded).
- Unsure, say what you prefer: (1) the look — I kept the cable's colour, width, plugs, glow and shadow but made the
  tube flat (lighter along the middle) since it turns corners; corner radius 5. Thinner / sharper / no shadow is a
  constant away. (2) Main ports no longer swing round a block toward a signal cable (input stays left, output right,
  unless you dragged the port); they still turn for modulation cables. A port you pinned on top / bottom makes its
  cable leave vertically. (3) A feedback cable picks under / over by the shorter way; it does not avoid other blocks.
  (4) The cable you are drawing out is still the hanging rope until you drop it. (5) A cable pushed aside by a drag
  keeps where it was pushed (so the bundle stays as arranged) — Tidy / double-click frees it again.
- Not checked live in the app.

## 2026-12-09 · CB.2 · thinner cables, three arrows, modules over cables, arrangement pan, `z5` 👁
- **Thinner**: signal cables are 0.7 of their old width (glow, shadow, halo with them; lane ribbons too; bundles sit
  5.5 apart instead of 7). They never go under 1 px, and the grab width is as generous as before. Modulation ropes
  are unchanged.
- **Arrows**: three per cable, at 1/3, 1/2 and 2/3 of its length, never on a bend and not hugging one (two arrow
  lengths off the curve where there is room). Where the halfway point is a short jog or an L's corner, the middle arrow
  is left out (two arrows). A cable under about 200 px gets one arrow, in the middle of its longest straight piece.
  A lane ribbon's count badge takes the place of the arrow it would sit on.
- **Modules over cables**: drag a module onto a signal cable and it covers it. The cable still visibly reaches the
  jacks of the modules it connects (plugs are drawn on top of their own module). You cannot grab or hover a cable
  through a module; a selected cable's glow is hidden under modules too. While you drag a cable segment, or a module
  with its cables, those stay on top and go under when you let go. Inside a Math module's circuit area the cables lie
  on the Math face, under the small blocks. Modulation ropes still hang over everything.
- **Arrangement**: middle-button drag pans the view (time and tracks), like the circuit view; works on clips, empty
  lanes, automation and the ruler, selects nothing.
- **Node menu**: Tab, type `z5` (or `z-5`, `z^-5`) — first entry "Delay z^-5 (5 samples)": a Math module `A[-5]`.
  Over a cable it is inserted into that cable (one undo step); elsewhere it is placed at the pointer.
- Goldens to look at: ortho-under-module, ortho-arrows-2x (new); ortho-bundle, ortho-feedback, ortho-lanes-1x / -2x,
  math-area-zoomed-2x, math-area-sketch-z3-1x (much cleaner: cables no longer run over the boxes), project-patch-overview.
- Unsure, say what you prefer: (1) "the mouse button" — I took it as the middle button (what pans the circuit view).
  Alt + left drag also pans the circuit view; I did not add that to the arrangement because Alt-drag copies clips.
  The piano roll does not pan this way yet (separate code). (2) A cable crossing an OPENED group's frame still shows
  on it (the frame is a backdrop, not a module); closed groups and panels cover. (3) A cable hidden completely under
  a big module gives no hint it is there. (4) The delay entry's label is plain "z^-5", not superscripts.

## 2026-12-09 · MX.18 · deep zoom, cables inside Math areas, round one-operation faces 👁
- Cables inside a Math module's circuit area now take every cable gesture (hover highlight, drag a segment, snap,
  re-order, double-click reset, the menu's Automatic Route / Tidy): the press was being given to the Math module
  around the area. Same at any nesting depth.
- Zoom: Ctrl+wheel over a circuit area keeps going — into a Math module inside a Math module inside … (tested 8 deep)
  until its inside fills the view at full detail, editable, and back out. Nothing should jump or shimmer on the way.
  Also: double-click an area (or a small module in it) = show that interior whole; Backspace (nothing selected) = one
  container out; the path at the top-left (track › Math › Math …) is clickable; F = whole project. Zooming OUT now
  stops when the whole circuit with a margin is on screen (every circuit view). Zooming in where there is no
  interior under the pointer stops at 16× (was 8×).
- One-operation Math modules inside a Math module (A*B, A+B, sin(A), A*0.5, A[-1], min(A, B), A < B …) are small circles with the operation
  as a glyph: + − × ÷, SIN / TANH / MIN in capitals, z with −1 raised, "× 0.5" with the constant small beside it.
  Inputs on the left rim, output on the right. Hover: a ring, the typed values of uncabled inputs ("A 0.00") in place
  of the glyph, the Bypass button; bypassed: the circle veiled.
  Double-click: a one-line bubble to retype it (Enter sets; a longer equation turns it into the chunky face, and a
  chunky one typed down to one operation turns round; one undo each). Right-click: the equation wheel as before.
- Goldens to look at: math-op-sheet-1x / -2x (a Math module's area of round faces beside a compact one: + selected,
  − bypassed, 1 − hovered), deep-zoom-depth3, deep-zoom-depth8, math-area-segment-drag; re-recorded (inner modules now
  round): math-area-face / -zoomed / -nested / -delay / -sketch-z1..z3 (1x, 2x), math-area-bypass-hover-1x,
  math-area-edge-input-1x.
- Unsure, say what you prefer: (1) a one-operation module on a TRACK keeps its full face (scopes, plot, value boxes);
  only those inside a Math module are round. Say if top-level ones should be round too (it costs their scopes). (2) Hover shows the uncabled inputs' values but they are not editable there, and "selected" does not show
  them (only hover). (3) −A is drawn as "−" with one input; A^2 as x². (4) The typed values replace the glyph while
  hovering. (5) The path (crumbs) shows only while an area takes half the view. (6) A round A == B inside a Math module
  has no Tolerance control of its own (it reads the enclosing module's, as before).
- Not checked live in the app.

## 2026-12-09 · MX.19 · Math Reset (task/MX.19-math-reset)
- **Math face**: a "Reset" button (caption "State") in the foot between Tolerance and Out. After a feedback loop blows up
  (output stuck at inf / NaN), click it: the module plays again from rest at once — no recompile, no undo step. What the
  blown-up signal reached and broke (a filter after it, the master) is cleared too; anything still healthy keeps its
  state (a reverb tail, a sibling delay).
- **Any block's menu**: "Reset State" does the same for that block (the compact faces inside a Math module use this).
- Golden to look at: math-face-reset-1x (new); 45 Math goldens moved only by the button (4 viewed).
- Unsure: (1) the button is always shown, never highlighted when stuck; (2) the caption "State" above "Reset".

## MX.20 · z-plane of a circuit non-linear in its feedback (ticket 2026-12-09_09-27-16)
- Your `A + y[-1] * B * y[-1]`: the plot was linearised at A = 0, y = 0, where B·y² has no slope, so it never moved.
  Now it is linearised at A's live level (its RMS while audio flows; the typed value otherwise) and the rest y* there:
  one pole at 2·B·y*, moving with B and with how loud A is. The label says where: "small-signal at A level 0.21
  (live), y = 0.25". With A silent it is honestly flat and says ": no loop gain here".
- Loud enough that the loop cannot settle (4·B·A > 1): "no stable rest: unstable at this level", the pole on the unit
  circle (it was an empty plot for such cases).
- Response view: the same linearisation drawn as a curve (it said "nonlinear with memory: no single curve").
- Goldens to look at: math-zplane-square-loop-1x/-2x, math-plot-square-loop-1x/-2x (new); math-zplane-smallsignal
  (label text), math-plot-nocurve (now a step equation; tanh's loop has a curve now).
- Not checked live in the app.

## 2026-12-09 · MX.18b · round one-operation faces on tracks too (task/MX.18b-round-on-tracks)
- **Any Math module of ONE operation** (A * B, A + B, sin(A), A[-5] …) is now the small round face on a track (project
  patch, group interiors) as well, not only inside a Math module. A freshly added Math module (A * B) is round.
- On the track it keeps: its jacks on the rim (inputs left, Out right), the operation icon, hover for the typed values
  and Bypass, **double-click** (or Enter) for the one-line bubble — type a longer equation (Shift+Enter: more lines) and
  it becomes the full face with scopes, plot and Reset in one undo step —, **right-click** for the ready-made equations.
- Lost on the round face (by design): scopes, plot, Oversample, Tolerance (A == B uses the default), the Reset button, and
  the block menu (right-click is the radial; Delete / Ctrl+C work by key). See Q?-MX.18b-a.
- Goldens moved because their equation had to become two operations: math-face-gate-1x/2x (A == B * 2),
  math-face-reset-1x (A == B * 2), math-program-editor-1x (the box above the bubble reads "A * B + 1").
- Not checked live in the app.
- **MX.21** (same branch): a cabled Math input's value box (full face) now shows the cable's live value in the signal
  colour instead of the typed value (it showed 0.00). Goldens moved by it: math-zplane-square-loop-1x/2x,
  math-plot-square-loop-1x/2x (MX.20's A and B are on cables: their boxes read −0.01 / 0.59). The compact face inside a
  Math module has no tap, so its boxes still show the (dimmed) typed value.

## 2026-12-09 · MX.22 + MX.22b · Math impulse response; round face block menu (task/MX.22-math-impulse)
- **Impulse** chip on the Math plot (Response | Impulse | z-plane): h[n] of the circuit from the plotted letter to Out.
  Linear circuits: exact from the same H; non-linear ones (your `tanh(A) + y[-1] * B`): the circuit actually run with a
  small impulse on top of A at its level, labelled "small impulse at A level 0.21 (live), y = 3". Length is automatic
  (until −60 dB), axis in samples with the total in ms. Unstable / no rest / a step at the level say so instead.
- Your ticket's circuit on current main (MX.20) already showed a local Response curve and z-plane pole, not "no single
  curve".
- **Round Math face right-click** now opens the normal block menu (Copy, Reset State, Delete …) with **Equations…** at
  the top for the ready-made equations radial. Right-click on the full face's equation box still opens the radial
  directly.
- Goldens: math-plot-impulse, -impulse-long, -impulse-local (new, 1x/2x); all Response / z-plane goldens moved only by
  the third chip.

## 2026-12-09 · WT.1–WT.3 · Wavetable: live shaping drags, Print, the shaping panel (ticket 2026-12-09_17-16-07)
- Fold / warp / sync drags: the whole table (all 64 frames) is rebuilt per drag step (≈ 15–30 ms, parallel) instead of
  only the frames at the position, with the rest after the drag (≈ 0.1 s + 230 ms). Check that the stacked frames and
  the sound follow the knob while you twist.
- "print" (bottom right): bakes the shaping into the table (a keyframe per dense frame: the position slider then shows
  64 markers) and resets the shaping knobs; one undo step. Low notes and the picture with no note are unchanged; in
  Phase mode a rich wave (a folded saw) gets brighter high notes after Print (QUESTIONS Q?-WT.2-a).
- The chevron above "print" opens a panel under the face: phase distortion, drive, bias (Q?-WT.3-a for the pick).
  The chevron lights while one of them is set. Goldens: meta-wavetable-shaping-z2-1x/-2x (new); 61 faces / scenes with a
  Wavetable moved by the two new cells (looked at: device-path-broken, meta-wavetable-z2-1x).
- Not checked live in the app.

## 2026-12-10 · WT.4 · Wavetable: button stack (Print / os / Shape), Print = this frame only 👁
- Right of the fold / warp / sync knobs a stack of three outlined buttons: **Print** (top), **os auto / os xN** (middle),
  **Shape ▾** (bottom: opens the shaping panel under the face; ▴ while open; lit while open or pd / drive / bias in use).
  The stack is its own panel section, so it shows in the Wavetable module, the Wavetable Synth's Osc tab and the LFO
  Shape embeds. Labels 8 units, fitted to the button (never clipped).
- Print now bakes only the frame the position reads (that keyframe, or a new keyframe at that dense frame); other
  keyframes keep their data; the shaping knobs reset; one undo step.
- Goldens to look at: meta-wavetable-z1-1x / -2x, meta-wavetable-shaping-z2-1x, module-wavetable-panel,
  wavetable-synth-osc (2x), wavetable-synth-osc-1x (new: the embed at 1x), wavetable-synth-lfo1 (the 0.62-scale embed).
- Check live: sine at both ends, warp up, position at the far end, Print → the near end stays a sine.

## 2026-12-10 · MX.24 · spawned / simple Math modules, the plot's fixed view (task/MX.23-math-language)
- Tab → Math (or Create): a FULL face with the equation `A`, its box already typing with `A` selected — just type
  (`a + b`, Enter). No more round × on spawn.
- A round one-operation module shows its equation as a small label above the circle; hover underlines it (text cursor),
  a click opens the one-line editor over it.
- Shift+click the circle, or click the small chevron at its bottom: the module opens into the full face (rows + scopes,
  Out scope, plot, the operation as a small round module inside its circuit area). The up-chevron at the left end of
  its equation box closes it again. Saved with the project; undoable.
- Function plot (static curve): fixed −1 … 1 on both axes; `−` / `+` / `±R` chips at its top left zoom out / in / reset.
- While the one-line or program editor is open: Ctrl+wheel and middle-drag (over the canvas or over the editor) zoom /
  pan; the editor follows its module and keeps the text.
- Goldens: math-face-opened-1x (new); math-op-sheet, deep-zoom, math-area-* (labels, chevrons); math-face-* / math-plot-steps /
  math-program-face / math-face-reset (the plot's zoom chips, fixed ±1). Not checked live.

## 2026-12-10 · WT.5 · task/WT.5-fullband-bake (audible, not visual)
- Phase mode with static fold / warp / sync / pd / drive / bias now bakes the full-band shape: high notes keep the
  shaping's brightness (before, each octave up shaped a duller source), and Print sounds identical at every pitch.
- Modulating a shaping control (moving it onto the live path) can now change high notes, strongly for big folds
  (fold 1: the worst harmonic differs by about its own level; fold 0.1: −12 … −38 dB) — listen to an LFO switching
  on / off on fold.
- Print with Normalise on: Normalise switches off and the keyframes keep the level they had (exact level printed).
- Faster: a fold drag hears the whole new table ≈ 6 ms after each step (was ≈ 11–13).
- Golden moved: audio wavetable_morph.wav (its baked warp / fold+sync segments only; the morph part is identical).

## 2026-12-10 · WT.6 · Wavetable: shapers on the face, better drive, bias alone, marker reorder, tilt
- The "Shape ▾" button and its popup are gone; pd / drive / bias are a second knob row (captions under them) on the
  face, the module panel and every embed (Wavetable Synth Osc tab, LFO Shape). Drag a cable onto them: they take it
  and show the ring like fold / warp / sync. Goldens: meta-wavetable-knobs2-z2-*, module-wavetable-panel,
  wavetable-synth-*.
- Drive: tanh with level compensation (a sine stays within 0.3 dB of its dry level; the old one got up to +2.8 dB
  louder) and gain 0 … 10 spread over the knob — listen for colour that keeps changing over the whole travel, and a
  top that is rich, not a square.
- Bias alone now bends the wave (a sine gains its 2nd harmonic, −12 dB at 0.5); with fold / drive it still offsets
  into them too, so fold + bias sounds somewhat different from before.
- Markers: double-click a marker deletes that keyframe; drag one past a neighbour to reorder (a drop line shows where it
  lands; the cycles change places, the positions stay). Golden meta-wavetable-reorder-z2-1x.
- Tilt: drag down on the stacked display to raise the view (up to +45°), double-click resets. A press on the display
  no longer moves the module in the patch canvas (Q?-WT.6-a). Golden meta-wavetable-tilt-z2-1x.

## 2026-12-10 · WT.7 · Wavetable browser (task/WT.7-wavetable-browser)
- The six basic-shape buttons are gone. The top row's right half is a table selector: ◀, the table's name, ▶, Save.
  Golden meta-wavetable-selector-1x / -2x.
- Click the name: a menu under it — Init, the factory tables in categories (Basic, Harmonic, Formant, Bell, Stack,
  Noise, Digital: 32 tables, all generated by our own code; Basic Shapes morphs sine → triangle → square → saw), and
  User. Golden meta-wavetable-table-menu-1x. ◀ ▶ step through the factory tables, then yours, wrapping.
- Save types a name into the bar (Enter saves, Esc cancels) to User Library\Wavetables\<name>.pqwavetable; a name that
  exists asks "Replace It / Cancel". Right-click a User table in the menu to delete it.
- Loading keeps every knob (fold, warp, pd, position …) and is one undo step. Worth a listen: whether the factory set
  is the right mix, and whether a table name should show an "edited" mark after you draw on it (it does not).

## 2026-12-10 · BR.AB · Cable onto a cable = VCA (task/BR.AB-wire-vca)
- Drag a cable out of an output and let go on another cable (anywhere along it, not on a jack or a block): a VCA goes
  into that cable where you dropped it, and your cable drives its gain. One undo step. Works on the project patch and
  inside opened groups; a lane cable keeps its lanes through the VCA.
- While you drag over a cable it is shown selected and the status line says "Drop on the cable: a VCA there, this
  cable its gain". Moving off restores the selection.
- The VCA's knob is set to × 0 and your cable is at depth 1, so the result is cable × your signal (a real VCA). Before,
  a VCA from Z sits at × 1; check whether you'd rather have × 1 + your signal (Q?-BR.AB-a).
- Only cables started from an output drop on cables; a backwards cable (W from an input) does not.
## BR.AA · 2026-12-10 tickets (Imager Scale, pitch arrows, Matrix primes, Math impulse)
- Stereo Imager: drag a cable from an LFO onto the Scale slider — it should get a ring and the image should sweep with
  no clicks or "recompile" (Scale is a value block now; between the 25 % grid scales the filters are blended).
- Phase Accumulator on the canvas: click the Pitch arc, then Down / Up (a semitone) and Shift+Down / Up (an octave).
- Matrix / Reverb: delays are now prime multiples of Smear / 53 — listen to a Room / Hall / Plate tail for colour.
- Math `X + y[-1] * B`: the Impulse view now shows X → Out (B^n) and stays still while audio plays.

## GR.7 · piano roll Groove lane (2026-12-12)
- Open a note clip; the lane header (under the keys) now has **V / C / G** toggles instead of the Chance switch. **G** shows the Groove lane (taller) — golden `pianoroll-groove`.
- Per cycle: faint identity diagonal, the warped line through the nodes, node dots, drop lines up into the notes; with amount < 100 % a fainter line shows what actually plays.
- Drag a node sideways: notes, grid lines and ruler ticks above move to where they play (once per frame); snaps to simple fractions within 4 px, Shift free. One undo step per drag.
- Header: period (Beat / Bar / 2 Bars), ÷ divisions, amount %, Swing fader, Reset, Commit (bakes the notes, groove cleared). Check the header is legible at 76 px wide.
- Every other roll golden moved only in the lane header (the V/C/G row replaced the Chance toggle).

## 2026-12-12 · GR.8 · arrangement groove strip 👁
- Select a time range in the arrangement: a small orange **Groove** chip appears in the ruler's bottom row at the
  selection's right end. Click it: a groove region is added over the range (whole beats, straight, so nothing changes
  yet) and a strip opens under the ruler with the pattern per beat; its controls sit above the track headers.
- Drag a node sideways (snaps to simple fractions, Shift free), or the Swing fader: one undo step each. Target chip
  (selected track / its groups / Song), Auto (warp automation too), period, divisions, amount, Delete, Close; Esc closes.
- Existing regions: a bracket low in the ruler (song regions, and those of selected tracks), click it to reopen; a track's
  region tints its row with a thin orange line. Golden: `tests/views/golden/arrangement-groove.png`.

## 2026-12-12 · GR.11 · groove UI round 2 (task/GR.11-groove-ui2)
- Groove editor (arrangement strip and the piano roll's Groove lane): faint horizontal lines at each division, so a
  straight node sits where its line crosses the diagonal.
- One track selected (or a group) + time range → Groove chip: the strip opens directly above that track's row (rows
  below move down, it scrolls with them). A track's bracket in the ruler reopens its region there too.
- Several tracks (range over rows, or Shift / Ctrl header clicks, which now keep the time selection) → one region per
  track, strip at the top, every other row and header greyed out; all edits hit every region at once (one undo step);
  Delete removes them all. No track selected → a Song region, nothing greyed. The target dropdown is gone; the strip's
  title says what it edits ("Bass", "2 tracks", "Song").
- Goldens: `arrangement-groove.png` (two tracks, top, dimmed), `arrangement-groove-track.png` (new: inline above Bass),
  `pianoroll-groove.png` (division lines). Not checked live.

## GR.14 · groove UI round 3 (2026-12-12) 👁
- **Groove mode** (`G`, View > Groove Mode, also in the lanes' context menu; excludes automation mode): every track row
  shows its groove over its clips — per cycle a faint diagonal (straight time), the warped line and node dots; a flat
  line where the track is straight. Drag a node on the row to warp; drag a range over rows and the editor opens on those
  tracks × that range (a draft: nothing is stored until the first warp); click a section to open it (with its equal
  sections on the other selected tracks). Clip title strips still move clips; clip bodies select time in this mode.
  Golden: `tests/views/golden/arrangement-groove-mode.png`.
- **The editor box is always under the ruler** (never between rows). The tracks it edits get an orange edge bar + light
  wash (lanes and header), all others are dimmed. Golden: `tests/views/golden/arrangement-groove.png`.
- Out of groove mode the ruler's Groove chip does the same as the range drag and turns the mode on. Esc: drag, then the
  box; closing the box keeps groove mode; leaving groove mode closes the box.
- Small: "Automation" toggle label; swing as a number beside the fader (the roll's narrow header shows it in place of
  the word "Swing" while there is swing: `pianoroll-groove.png`); note clips in the arrangement are drawn as played.
- To look at: is the overlay strong enough over bright clips; the flat line for "straight"; the strip following a row
  drag (it opens on what you dragged when you release). Choices are in `Q?-GR.14-a`.
- **Live check (GR.14b, 2026-12-12)**: the release exe from main cd01a800, my own process on a copy of the arrangement
  fixture, real SDL key / pointer events through the window loop (the app's PQ_BUGREPORT_SCRIPT), screenshots by F12.
  - `docs/review/gr14-live-1-groove-mode.png`: G pressed: status line "Groove Mode on …", a flat line on every row.
  - `docs/review/gr14-live-2-range-draft.png`: a range dragged over Drums + Bass, bars 2–5: the box opens under the
    ruler ("2 tracks", ÷2, swing 0%), both rows show the draft's cycles and get the edge bar, the other rows are dimmed.
  - `docs/review/gr14-live-3-node-and-swing.png`: a node dragged on Drums's ROW snapped to 0.667 (both tracks moved, the
    fader read 33%), then the swing fader dragged in the box to 15%: both rows follow.
  - Not checked: an audio clip under a groove (the fixture has none); the roll's swing label; Esc / section click (tests only).

## GM.1 / GM.2 · MOS grooves: shared groove controls + the track grid (2026-12-12) 👁
- **The groove header** (the arrangement's strip and the roll's Groove lane share it): Period, **÷ Divisions**, Amount,
  **MOS** dropdown ("—", then every aLbs of the division count: 1L 7s … 7L 1s for 8), **Hardness** slider (centre =
  equal steps; the numbers at its ends are the equal divisions it collapses to; the L:s ratio is written beside the
  thumb; snaps to 1:1, 3:2, 2:1, 3:1, 4:1 and their mirrors, Shift free, double-click = equal), **R** rotation, **Reset**
  (clears the hand-moved nodes only), **Swing ± 100 %** (the arpeggiator's number: 67 % on eighths = triplet). In the
  roll "×" beside the period removes the section (was Reset).
- Picking a MOS starts at 2:1 (at 1:1 nothing would move). Dragging a node afterwards is an offset on top: hardness,
  rotation and swing changes keep it; a new division count or another MOS clears it.
- **Track grid**: a section's divisions are the grid of that track's piano roll inside the section (lines drawn as
  played, snap, quantize); the grid chip in the control bar reads "8 · 3L 5s" ("3" for a plain division). Every groove
  control now stores the section (a straight section is meaningful: it is the grid). The arrangement keeps the global grid.
- Goldens: `tests/views/golden/pianoroll-groove.png` (header with 3L 5s at 2:1, warped grid lines),
  `arrangement-groove.png` (the strip's controls).
- **Live check (2026-12-12)**: check exe of this branch, my own process on a copy of the arrangement fixture, real SDL
  events (PQ_BUGREPORT_SCRIPT), screenshots by F12. Bass A's roll → G lane → Period Bar (÷8 from the 1/8 grid) → MOS
  list → 3L 5s:
  - `docs/review/gm2-live-1-3L5s.png`: nodes on the /11 grid (2:1), the roll's grid lines and the notes move with
    them, the ruler's beat labels sit where they play, chip "8 · 3L 5s", hardness reads "5 … 2:1 … 3".
  - `docs/review/gm2-live-2-hardness-mirror.png`: hardness dragged across the centre onto 1:2 (snapped; status line
    "Hardness L:s 1:2"): the short-long pattern mirrors, grid and notes follow.
  - Found and fixed there: the roll header's amount read "10…" (now "100%": the ÷ box is fixed-width in the roll).
  - Not checked live: node drag + offset kept, note-drag snap, the strip's header, swing by ear (tests cover the
    first three through window dispatch; nothing was listened to).
- To look at: the chip keeps saying "3L 5s" left of centre where it sounds like 5L 3s; the roll's hardness slider is
  only ~48 px of travel (3:1 and 4:1 are 2 px apart: wheel / Shift there); is 2:1 the right starting hardness.
  Choices: `Q?-GM.1-a`, `Q?-GM.2-a`.
## DR.1 · Drum Sampler (2026-12-12) 👁
- **Where**: browser / node menu / Device view "+" → Instruments → **Drum Sampler** (on a MIDI track it takes the notes).
  Closed, the block is its face; opened, it is 16 parallel chains "Pad 1 … 16" (a rack inside the group), each
  `Sampler → Mixer`, rewirable like any chain.
- **Face** (goldens `tests/views/golden/drum-sampler-face-empty.png`, `drum-sampler-face-kit.png`, + `-2x`): the 4 × 4
  pad grid (pad 1 bottom left, C1 up: each pad shows its name, role, key; loaded pads are filled, the selected one
  outlined), under it the selected pad's **Role** pill (radial menu), **Choke** group (a number, 0 = none), its Sampler's
  closed face (waveform, Transpose · Filter · Volume) and the chain's **Volume / Pan**.
- **To try**: drop an audio file on a pad (it lights while you hover; the pad takes the file's name and — "kick", "bd",
  "snare", "hat", "open", "tom", "ride", "crash", "clap" … — its role; "Open Hat" and "Hat" land in choke group 1). Drop
  several files at once: they fill the pads from that one on. Click a pad: it plays (higher on the pad = louder). Draw
  notes on C1 … D#2 in the roll: each key is one pad, the sample at its own pitch, velocity → level.
- **To look at**: pad label contrast and size at zoom 1; whether the selected pad's controls under the grid read as
  belonging to it; the Sampler oval's chevron does nothing here (its settings open on the pad's own Sampler: open the
  Drum Sampler, then the pad) — should the face instead grow the full Sampler panel under the grid?
- **Not checked live** (no app run): tests drive the real window dispatch (pad click, role menu, file drop) and render the
  goldens. CPU and the open question about a native pad engine: `Q?-DR.1-a`, bench/RESULTS.md "DR.1".
## DR.3 + DR.4 · Drum Sequencer (2026-12-12) 👁
- **Where**: browser / "+" → Instruments → **Drum Machine** on a MIDI track: a **Drum Sequencer** (a MIDI effect, like the
  Arpeggiator) in front of a **Drum Sampler** whose pads 1 … 13 already have roles (Kick, Snare, Hat, Open Hat, Tom × 3,
  Crash, Ride, Bell, Perc × 2, Shaker). Or MIDI effects → Drum Sequencer before any Drum Sampler with role-tagged pads.
- **To try**: drop samples on the pads (a role counts once its pad has a sample), draw ONE long note in a clip (any
  pitch) or hold a key, play. The note is the gate: the bar it starts in is bar 1 of the phrase; a harder note plays
  busier (velocity 100 = the Density knob). Turn Feel / Density / Ghosts / Open / Subdivide / Fill / Flam / Humanise:
  a change is heard from the next bar. Add a groove section on the track (G lane in the roll: Period Bar, 8 divisions,
  MOS 3L 5s) and move its hardness: the drums follow the track's rhythm. Flatten to clip (as for the Arpeggiator)
  writes what it played as plain notes on the pad keys.
- **Panel** (goldens `tests/views/golden/drumseq-panel-default.png`, `-playing`, `-nokit`, `-2x`): row 1 Feel + the seven
  knobs; row 2 (setup) Phrase, Groups, L steps, s steps, Linear, Seed; below, the **pattern view** of the bar — a row per
  drum of the kit, dots at the moment they sound (size = loudness, hollow = between steps, blue = the fill), ticks under
  it for the figure's steps (long ticks = long steps), the playing step lit. Idle, click "Bar 1 / 4" to look at the other
  bars of the phrase (bar 4 has the fill). Hover any control: its help line.
- **Live check (2026-12-12)**: check exe of this branch, my own process, a generated project (Drum Machine, eight
  synthesized one-shots, a 16-bar gate note, a 3L 5s section over bars 5 … 12), real SDL events (PQ_BUGREPORT_SCRIPT;
  the recovery popup answered "Later"), screenshots by F12:
  - `docs/review/dr4-live-1-bar2.png`: playing at 2.1.4 — track and master meters move, CPU 2.6 %, the view on
    "Bar 2 / 4", 16 straight steps, the playing step lit.
  - `docs/review/dr4-live-2-groove.png`: at 6.2.3 inside the section — the view reads "8 steps, long + short", the
    steps at their 2:1 places, hollow dots between steps.
  - **Not checked**: by ear (nothing was listened to — whether it sounds "remarkably similar" to lattice is untested
    beyond the kernel's fixtures); knob drags, the Feel menu, the bar chip and the browser placement in the live app
    (tests drive them through the real window dispatch); real drum samples.
- **To look at**: the Device view was too short to show the whole 300 px panel in the default layout (the pattern view
  is cut off until the detail area is dragged taller); the view's row labels at zoom 1; is "Bar 2 / 4 … fill" (the half-
  phrase fill) wanted; Groups as a preset list (Q?-DR.3-a); the gate-velocity scaling (Q?-DR.3-b).
- Also: the roll's grid chip and the hardness status line now name the family that sounds ("8 · 5L 3s" left of centre;
  the MOS list keeps the stored key).

## DR.6 · Drum Sequencer audit fixes (2026-12-13) 👁
- **Panel** (goldens `drumseq-panel-default`, `-playing`, `-nokit`, `-2x` re-recorded): now 844 × 176 so all of it shows
  at the Device view's default height — left, the row of seven knobs, under it Feel / Linear / Phrase / Groups, then
  L steps / s steps / Seed; right, the pattern view over the whole height. Groups has 3+3+3 and
  3+3+3+3; Auto groups 6/8, 9/8, 12/8 in threes. A bar of more than 16 beats says so in the view's top line. Help lines
  say where a knob does nothing (Ghosts / Open in Even, Subdivide on an even grid, s steps without two step lengths,
  Flam with Linear).
- **To hear / try**: loop 2 bars with Phrase 4 (the fill now comes every second pass, the crash only after it); Fill
  just above 1 (a short half-phrase fill grows in; at 1 there is one fill per phrase); a hard note at Density 1 (busier,
  still on the Hat); Subdivide 0 at a slow tempo (no soft in-between hats); a kit without a Snare (fills on the Toms)
  and with neither (no fill, the groove plays through); drag the tempo while it plays (nothing doubles or drops);
  drop a sample on a tagged pad (the role stays).
- **Not checked**: by ear, or in the live app — tests only (the panel through the real window dispatch).

## GL.1 · groove layers: a bar layer and a beat layer per track groove (2026-12-13)
- **Groove strip header** (golden `arrangement-groove` re-recorded; the strip is 18 px taller): a new row under the
  title — `Bar | Beat` (which layer the controls, the lane's nodes and the rows' nodes edit) and the layer's figure over
  its span as text ("2 steps over 1 beat", "3L 5s over 4 bars"). The period menu gained **4 Bars**; Beat picks the beat
  layer, Bar / 2 Bars / 4 Bars the bar layer and its span. An off layer shows straight at the grid's divisions and comes
  on with the first edit. Where the other layer warps too, the lane and the rows draw the composed warp (what plays)
  fainter under the edited layer.
- **Piano roll Groove lane**: its period menu picks the layer the same way (Beat = beat layer; Bar / 2 / 4 Bars = bar
  layer). Remove deletes the whole section (both layers).
- **Drum Sequencer panel** (goldens `drumseq-panel-default`, `-playing`, `-nokit`, `-2x` re-recorded; now 956 wide): a
  narrow "Groove follow" column between the controls and the pattern view — a small Both | Bar | Beat menu per drum;
  Kick and Snare default to Bar. DS.2's per-drum pages will replace it.
- **Arpeggiator panel**: a "Groove follow" menu (Both | Bar | Beat) under the velocity decay.
- **To hear / try**: a 3L 5s bar layer over 1 bar with a swung beat layer on a drum track: kick and snare keep the
  bar's shape, hats add the swing on top; set Kick to Both and its off-beat kicks move with the hats.
- **Not checked**: by ear, or in the live app — tests only.

## GL.2 · groove circle in the circuit (2026-12-13)
- **Where**: every MIDI and audio band now has a GROOVE plate in the gutter left of its TUNING plate (same size, same
  look, G-R-O-O-V-E, the step count under it). Double-click (or its menu) opens it leftward; its right edge stays.
- **Open** (goldens `project-patch-groove-one`, `-two`, `-playing`; `-closed` for the plates): header GROOVE + Bar | Beat;
  the groove circle in the MOS circle's look — title "3L 5s 2:1 over 1 bar", ◀ mode ▶, the word (LsLssLss), "1 / 8";
  onsets where they PLAY, faint rim ticks where they are written, L / s coloured slices, a faint polygon; two layers =
  two rings (bar outside); under it the same controls as the arrangement's groove header (one groove: edits show in
  both). No section yet: "Create Groove over the Song" (or "… over the Loop" while the loop is on).
- **Modes**: ◀ ▶ or dragging round the ring steps through the MOS's modes brightest → darkest (a generator step each).
  The stored rotation now MEANS the mode (M1 = brightest; the header's R0 chip is now M1…), so existing 3L 5s grooves
  start on LsLssLss instead of LssLssLs (re-recorded: `pianoroll-groove`, `drumseq-panel-playing`, `arrangement-groove`).
- **Playing**: a hand per ring sweeps clockwise from 12 o'clock, passed onsets glow; stopped, a dim hand where play resumes.
- **Moved goldens** (the new plates in every circuit picture's left gutter): project-patch-overview, -group, -group-panel,
  -nested, -tuning, -tuning-wheel, -arp, project-meta-faces, project-circuit-device, project-cables-far, ortho-*.
- **Not checked**: live, by ear.

## 2026-12-14 · DS.1 · Drum Sampler: the full Sampler per pad; Sampler Pitch Envelope
- **Drum Sampler** (new goldens `drum-sampler-face-open`, `-2x`): the chevron under the selected pad's Sampler oval opens
  that pad's full Sampler panel in place (mode row, root, warp, waveform editor, Sample / Warp / Slices / Granular /
  Envelope / Pitch Envelope / Filter / LFO). The block grows down and to the right (362 wide; the pad grid stays left),
  Volume and Pan move under the panel. One open state for the whole kit: switching pads keeps it open; the chevron
  closes it again. `drum-sampler-face-kit` re-recorded: only the Filter mini knob's modulation-ring colour changed (the
  new blocks shift the pads' wire ids).
- **Sampler panel** (goldens `sampler-panel-*` re-recorded; the classic / warp scenes 440 high now): a new **Pitch
  Envelope** section under Envelope — On switch beside the header, an Amount knob (cents, ± 4800) left of the
  envelope's own panel (attack 0, decay 0.3 s to sustain 0 by default: a drum's pitch drop). Off by default.
- **To hear / try**: a kick on a pad, Pitch Envelope On, Amount +1200: the octave drop at the hit.
- **Not checked**: by ear, or in the live app — tests only.

## DS.2 · Drum Sequencer: layout and per-drum pages (2026-12-14)
- **Layout** (goldens `drumseq-panel-default`, `-playing`, `-nokit`, `-2x` re-recorded): the knob group is a narrow column
  (two columns of four: the seven knobs and the Seed) with Feel, Phrase, Groups, L steps, s steps and Linear stacked
  beside it; the pattern grid takes the width.
- **Pages** (new goldens `drumseq-panel-pages-density`, `-pages-bars`): tabs right of the grid — Density · Level · Nudge ·
  Chance · Bars · Follow — and a column per drum row: a vertical fader (neutral marked; the fill shows the change), the
  phrase's bar cells (Bars: click to switch a bar; the shown bar brighter), or Both / Bar / Beat cells (Follow; GL.1's
  column moved here). Density mixes each drum 0 … 2 (0: gone, fills too); the Density knob still scales everything.
  Chance drops notes repeatably (the Seed decides which).
- **Select**: click a drum's name in the grid: its row is lit and its values are on one line under the grid.
- **To try**: Kick density 0.5 + Snare 1.5; Crash on bar 1 only, Toms on the last bar; Hat chance 0.7; Snare nudge +15 ms.
- **Not checked**: live, by ear.

## GL.4 · One groove tool: shared layer, one write path, the composed curve (2026-12-14)
- **One layer per track**: the Bar | Beat switch in the arrangement's groove strip, the circuit's groove block (circle)
  and the piano roll's Groove lane period menu is now ONE value per track: switch it anywhere and the others follow.
- **Groove-mode rows draw what plays**: the bold curve on a row is the composed warp (bar layer after beat layer). The
  edited layer's nodes show only where they lie on that curve (the other layer is straight) or on the strip's open set;
  elsewhere click the section to open the strip, then drag. Golden `arrangement-groove-mode` re-recorded (Bass now has a
  3L 5s bar layer over its pushed 16ths: its row shows the composed curve, no dots).
- **Grid chip**: the control bar's "8 · 3L 5s" now follows groove edits made in the circuit or the arrangement while the
  roll keeps the chip (it was stale until the roll got focus again). The section grid and the Drum Sequencer now use
  one rule: the bar layer when it shapes the bar (on, divided, not straight), else the beat layer.
- **Defaults**: an off layer shows the grid's cells over its span in every editor (the circle no longer uses 8 / 4).
- **To try**: ticket 08-43-50's project: put the circle on the bar layer, step the mode, then look at track 4's row in
  groove mode (G) and the roll's grid chip.
- **Not checked**: live.

## GL.5 · Named grooves like tunings: the Master, Inherit, the groove chip, copy / paste (2026-12-14)
- **Model**: the project has named grooves and a **Master** groove, which starts **off** (straight). Every track
  inherits the Master through its group unless it (or its group) picks another groove or Off. Editing a groove in
  the circle, the strip or the roll edits the shared groove: every track playing it follows.
- **Groove chip** (new, in each track header's right column, under the output; an audio track: under Monitor; the
  strip's header; the groove block): Inherit / every named groove / Off / New Groove / Duplicate / "<groove> On" /
  Delete. With several tracks selected (or a group) the choice applies to all of them in one undo step.
- **Master switch**: "Groove" on the control bar, left of the tuning chip; each groove block's chip row has the
  shown groove's On switch and "N tracks". (Not built: a separate groove block on the Master band; see report.)
- **Copy / paste**: Ctrl+C with the pointer on a groove block copies its groove; Ctrl+V on another block links it,
  Ctrl+Shift+V pastes an independent copy as a new named groove (also in the block's right-click menu).
- **Goldens re-recorded** where the header chip, the control-bar switch or the block's chip row appear (list in the
  report); the scenes now give tracks their own named grooves, `arrangement-groove` switches the Master on.
- **To try**: switch the Master on, draw a groove in the strip on one track: every track moves; then give the drums
  their own groove from the header chip with all drum tracks selected.

## BR.AK · Piano roll Legato / ×2 / ÷2 / Arpeggiate (2026-12-14)
- **Where**: two rows above the clip box's Loop switch: Legato · ×2 · ÷2, then Arpeggiate with its step menu (Grid,
  ÷3 … ÷16 per beat). Also in the note right-click menu. Nothing selected = the whole clip (×2 / ÷2 then scale the
  loop too). Each is one undo step.
- **Choices**: the button says "Arpeggiate", not "Arp" (the Arp row above is the Arpeggiator device's); Arpeggiate
  runs Up through each chord (Down exists in the op, not in the UI); an unlooped clip's end is not scaled.
- **To try**: draw a C-E-G chord a beat long, pick ÷5, press Arpeggiate; then ×2 / ÷2 and Legato.
- **Not checked**: live.

## DS.3 · Drum Sequencer: the selected drum's values, collapsible (2026-12-14)
- **Where**: the Drum Sequencer's panel. A chevron strip at the grid's right edge; closed (the default) the device is
  286 units narrower and the line under the grid says the selected drum's values. Open: the selected drum's name on
  top, then a column per value: Density, Level, Nudge, Chance (vertical sliders), Bars (the phrase's bar cells,
  bar 1 at the top), Follow (Both / Bar / Beat). Click a drum's name in the grid to pick it (Kick by default).
- **Choices**: the open state is per device view state (like the Sampler's chevron: saved, not undoable); the pick
  is not saved (back to Kick on reopen); the Toms share one set of values, so all Tom rows light together; the old
  page tabs are gone.
- **To try**: open the chevron, click Snare, drag Density up; close it again.

## GL.6 · Nested layers: the groove is the metric grid, and the drums play it (2026-12-14)
- **Model**: the bar layer's ÷N is now the number of BEATS in the bar (÷7 over a 4/4 bar = a song in 7; the bar keeps
  its length), and the beat layer's ÷n cuts each of those beats into n (bar ÷4 · beat ÷7 = septuplets, mishra). A
  straight groove still sets the grid. ÷4 × 4 in 4/4 plays exactly as before.
- **Grid**: inside a groove section the roll's grid is the N beats (beat lines) with n sub-lines in each, drawn where
  they play; the arrangement now snaps to that grid for the track you press / drag on (else the first selected track).
  The grid chip reads e.g. "7 × 3 · 2+2+3".
- **Drum Sequencer**: it plays N beats × n steps. Odd counts are played as conventional groupings, not flat tuplets:
  kick and snare alternate on the group starts (7 = 2+2+3: kick 1, snare 3, kick 5), hats accent the groups inside the
  beat (5 = 3+2, 7 = 3+2+2). New **Grouping** menu (was Groups): Auto, Vary (another grouping every other phrase), or
  one of the listed groupings for that count. The pattern view's beat lines sit where they play, group starts strong.
- **Circle / strip header**: the title / span reads the meter ("7 × 3 · 2+2+3  over 1 bar"); with both layers the inner
  ring shows the n sub-beats inside each beat, and the outer ring marks the grouping starts with long ticks.
- **Defaults changed**: an off bar layer now comes on as the signature's beats (4 in 4/4), not the grid's cells.
- **Renders to listen to** (your 09-05 ticket's Drum Machine kit, Backbeat, defaults, 8 bars at 86 BPM):
  `bug_reports/2026-12-14_09-05-40/renders/drums_N<beats>_n<sub>.wav` for 5, 7, 9 × 3, 4, 5, plus
  `drums_N4_n4_reference.wav` and `drums_N7_n4_vary.wav` (Grouping Vary: bars 5–8 switch to 3+2+2). The projects are
  beside them (`renders/projects/…`, open with `pqdaw --project <folder>`). Whether it "sounds sick" is yours to judge.
- **Goldens re-recorded**: drumseq-panel-* (6: "Grouping" label, beat lines; the 3L 5s scene now has 8 beats),
  project-patch-groove-one / -two / -playing (title, nested ring, group ticks), pianoroll-groove (÷8 lines are beats
  now), arrangement-groove (span text), arrangement-groove-mode (the scene's Bass bar layer is now 1L 3s over 4 beats so
  its 16ths stay 16ths).
- **Not checked**: live.

## DS.4 · Drum Sequencer pitch: transpose, variation, fill ramps, bends (2026-12-14)
- **Where**: the Drum Sequencer's drum values (open the chevron) have five more columns for the selected drum: Pitch
  (± 2400 c), Var (each note moved up to ± this, the Seed decides), Fill (cents reached at the end of a fill), Bend
  (cents each note glides by) and Time (the bend's ms). The Drum Sampler has a new "Pitch from notes" button under
  Volume / Pan.
- **Choices**: pads follow pitch only with Pitch from notes on (off by default, so a clip in another tuning does not
  detune the kit). The first press on a pitch column while it is off sets the value and switches it on in one undo
  step; it does not start a drag (the next press does). The bend is a straight (linear) glide. Flatten keeps the pad
  keys, not the pitch.
- **To try**: Drum Machine, hold a note, open the values, pick Tom, Fill +1200; pick Snare, Var 100; Kick Bend −1200
  over 80 ms.
- **Not checked**: live.

## DF.2 · Drum Sequencer: values below the grid, grid follows the groove (2026-12-15)
- **Where**: the Drum Sequencer's chevron (the strip right of the grid) now opens the drum values BELOW the grid, as
  wide as the grid. Closed, the device is the same size as before. Open, it is about 160 px taller and the Device view
  grows down to fit (up to half the window, then it scrolls). The chevron points down while closed and up while open.
- **Grid**: the steps and beat lines already went through the groove. The bug was that the grid did not redraw when
  only the groove changed: a hardness, swing or division edit on the circle or strip, or a GL.7 groove lane on any
  track, showed the old grid until something else changed. It now redraws, using the warp the engine plays: both
  layers composed, with automated values at the shown bar. Bars whose beat count is capped (more than 16) now also
  draw their beat lines warped. Straight or Off grooves draw exactly as before.
- **To try**: Drum Machine on a track with a 3L 5s groove. Change the hardness in the circle: the dots and lines
  move with it. Open the values: the sliders appear under the grid.
- **Not checked**: live.

## 2026-12-15 · GC.1 · groove circle panel controls
- **What changed**: under the opened groove block's circle there is now a row of MOS tiles: Even, then one tile per
  family (1L 7s, 2L 6s, 3L 5s, 4L 4s for ÷8). 3L 5s and 5L 3s are one family. When the hardness is left of centre
  the tiles read mirrored ("5L 3s"), so each tile names the rhythm you hear. With five tiles or fewer, each tile also
  draws its rhythm as a row of long and short bars. Six to ten tiles go in two rows of names. Past ten (÷20 and up),
  the last tile is "More ▾" and opens a menu with the rest.
- Under the tiles is a notched **Mode** slider showing "Mode 3 / 8" and the mode's word. Click a notch, drag, or use
  the wheel. Esc during a drag cancels it. The ◀ ▶ buttons in the circle's title are gone; the ring drag still works.
- Captioned rows below: **Steps** `[−] ÷ 8 [+]` (drag sideways, wheel, double-click to type), Hardness, Swing (with
  its number), Amount, and Reset Nodes. The block opens taller (540, was 432).
- The arrangement strip and the piano roll keep their MOS dropdown, now one entry per family, labelled the same way.
- **To try**: open a track's groove block, click through the tiles, drag the mode slider, and step ÷ with + and −.
  Then move the hardness left of centre and watch the tile labels flip.
- **Not checked**: live (goldens project-patch-groove-one / -two / -playing only).

## 2026-12-16 · EV.1 👁 · Envelope: A · D · S · R knobs (task/EV.1-envelope-knobs)
- Look at: a new MIDI track's Basic Synth, its Envelope (golden module-envelope-panel; the Operator's envelope in
  stock-operator-panel). Under the Gate | Trigger chips a row of four knobs, Attack · Decay · Sustain · Release, each
  with its name above and its value underneath (5.0 ms · 400 ms · 0.60 · 250 ms). The panel is now 208 × 208.
- Try: drag a knob (Shift: fine), double-click it (default), and watch the curve's breakpoint follow (same param).
  Drag a cable from any output onto a knob: it wires that param and the knob shows its ring like the oscillator's.
- Judge: the readout under the knobs near the panel's bottom edge (6 units); Sustain reads as the param's own value
  (0.60), not dB or %; at small zooms the knobs scale with the panel like the other modules' knobs. Envelopes saved in
  older projects keep their old panel (no migration); a new Envelope has the knobs.

## MM.1 · MIDI Map (ticket 2026-12-16_17-10-24)
- What: any automatable param maps to a controller — device knobs, track volume / pan / activator / sends, cable
  depths, tuning params (the Tuning block's hardness slider = its generator), groove hardness / swing / mode. Ctrl+M
  (MIDI Map mode) opens a mapping list at the top right (source, target, Min / Max, Takeover, encoding, ✕). In the
  mode the circuit canvas tints every mappable knob (mapped ones show "CC 21"); a click picks one; outside the mode a
  mapped knob has a small accent dot. Right-click → "MIDI Learn" on device knobs (Device view and circuit), mixer
  volume / pan / activator / sends, the Tuning slider, tunings-panel rows, groove controls: the next controller maps
  it without entering the mode. Endless encoders are detected (repeated 1 / 127 or 63 / 65 steps).
- Try: Ctrl+M, click a knob on the canvas, turn a controller knob; edit Min / Max in the list. Right-click a mixer
  fader → MIDI Learn → move a fader. Map the same CC onto two knobs: both move.
- Judge: tint strength and the label pills on the canvas; the list's place (it floats over the top right).
- Not done: the control bar's MIDI switch (its layout shift moves every shell golden: left for a pass that re-records
  them), Esc to cancel a one-shot learn, map-mode tints on the Tuning / groove controls (right-click works there).

## MM.2 · MIDI Map finished (ticket 2026-12-16_17-10-24)
- What: a **MIDI** switch in the control bar, right of MACRO (lit while MIDI Map mode is on; Ctrl+M still works). In the
  mode the **Tuning block's hardness slider**, the **groove controls** (Hardness, Swing, Mode: circuit groove block and
  arrangement groove strip) and the **tunings panel's rows** are tinted like the canvas knobs; a click picks one (it
  does not move), a mapped one shows "CC 21" at its right end, outside the mode a small accent dot. **Esc** cancels a
  pending right-click MIDI Learn, else ends MIDI Map mode; with neither, Esc does what it did before.
- Try: open a track's Tuning block (MOS tuning), click MIDI, click the hardness slider, turn a knob, Esc, turn it again:
  the circle moves. Right-click the slider → MIDI Learn → Esc: nothing gets mapped.
- Judge: the tint over the thin sliders (the pill sits at the right end so the thumb stays visible); the MIDI switch's
  place and orange-when-on look next to MACRO. To fit it in a 1280-px window the tuning chip (132 → 120), CPU meter
  (84 → 76), grid readout (96 → 84) and keyboard readout (52 → 48) got narrower; long tuning names elide sooner.

## 2026-12-17 · CB.3 👁 · Feedback cables go round their own block (task/CB.3-feedback-cable-route)
- What: a modulation cable whose jack is on a block's side and whose target lies back across that block (the default
  Basic Synth's Envelope → Fold) no longer hangs over the block's face. It leaves the jack, drops past the block's
  corner, runs under its bottom edge (over the top edge when the target is above the block) and then hangs to its
  target. Each stretch is a hanging rope, and the cable swings and is clicked along the drawn path. Forward cables and
  a block into itself (BR.F's deep U) are unchanged.
- Try: a new MIDI track with the Basic Synth in the Project Patch: Envelope → Fold. Drag the Envelope around: the
  route follows it. Click the cable under the block to select it.
- Judge: the corners where the stretches meet (a small kink), and the 10-unit gap from the block's edge.
- Goldens: project-patch-free, project-node-menu, project-node-menu-midi, project-node-menu-plugins, project-cable-drag
  (a phase orb's cable to the Wavetable's Drive now goes over the orb's top instead of dipping into it).

## 2026-12-17 · TF.1 👁 · Note transform menu: Ctrl+Q radial + live popover (task/TF.1-transform-menu)
- What: Ctrl+Q in the piano roll (or the clip box's new Transform… button, or the arrangement with MIDI clips
  selected) opens a ring of twelve transforms at the pointer: Arpeggiate, Strum, Ornament, Connect, Recombine, Invert,
  Reverse, Time ×÷, Quantize, Span, Humanize, Velocity. Clicking one shows it on the notes at once and opens a small
  band popover beside them (never over them) with its chips / knobs, a Seed + Re-roll for the random ones, and
  Apply / Cancel. Enter applies (one undo step), Esc or a click elsewhere puts everything back. Settings are remembered
  for the session; Ctrl+Shift+Q repeats the last transform.
- Try: draw a chord, select it, Ctrl+Q over it → Arpeggiate → Up-Down, 1/32, drag Gate → Enter. Then Invert a major
  triad (minor), Connect two notes a fifth apart, Strum with Tension.
- Judge: the ring's size (12 labelled bubbles), whether the popover sits where your eye is, the chip labels.
- Goldens: the 38 roll-showing ones (pianoroll-*, arrangement-selection, mos-wheel-popover*) for the clip box's new Transform… row; the pianoroll-help* ones also for the new help entry.

## 2026-12-17 · TF.2 👁 · Generators in the transform ring (task/TF.2-generators)
- What: the Ctrl+Q ring has a Generate category: Rhythm (Euclidean steps / pulses / rotate, length, velocity, accent),
  Seed (random notes: density, low / high degree, shortest / longest, softest / loudest, seed + Re-roll) and Stacks
  (Triad / Seventh / Custom chords of the tuning's own degrees, rate, walk, inversion, spread). They write over the
  selected notes' span (from the lowest selected note's degree), else the clip's loop brace, replacing what starts
  there (Replace switch off: added). Same popover: shown at once, Enter keeps (one undo step), Esc reverts. Ctrl+Q /
  Ctrl+Shift+Q now also work on a clip selected in the Project Patch's lane windows.
- Try: select one long note, Ctrl+Q > Generate > Rhythm, drag Pulses / Rotate; Stacks in a 19-EDO clip vs a 5L2s clip.
- Judge: the Generate sub-ring's placement, the Seed popover's width (four knobs a row).
- Goldens: pianoroll-help-scrolled, pianoroll-help-moved (the longer help entry moves the scrollbar thumb).

## 2026-12-17 · DU.1 · Ctrl+D everywhere (task/DU.1-ctrl-d)
- What: in the piano roll, Ctrl+D's copies (right after the selection, stepping on with each press, selected) now replace
  the notes of their pitch they land on, as a paste does — before, a copy over a note of its pitch left two notes
  stacked. In the Device view, duplicating a module / rack / group selected only the copy (it selected every hidden
  member too, so a second Ctrl+D copied members out of their groups); plugins and racks duplicate like any effect.
  The Project Patch canvas (and a group's embedded canvas) has Ctrl+D (and Duplicate in the block menu): the selected
  blocks, groups with their contents and inner cables, copied into the same group, placed to the right, selected.
- Try: select a phrase in the roll and press Ctrl+D a few times; in the Project Patch select a module and Ctrl+D.
- Goldens: none.

## 2026-12-17 · LK.1 👁 · Lock Envelopes (task/LK.1-lock-envelopes)
- What: a "Lock" switch at the right end of the control bar (Live's Lock Envelopes; saved with the project, one undo
  step). Off (default): moving, nudging (arrows), Alt-copying, Ctrl+D duplicating, pasting or range-duplicating a clip
  takes the automation of its time range on its track with it (a paste: when it lands on the track it was copied
  from); several clips, adjacent ones and several tracks move their envelopes together in one undo step. On: the
  envelopes stay put. To make room at 1280 px the grid readout went from 84 to 52 px (long grids such as "4 Bars 3:2"
  may be cut on the left).
- Try: draw a volume ramp under a clip, drag the clip; then press Lock and drag again.
- Goldens: 172 re-recorded, every one only in the control bar row (its right group shifted; the scaled ones at 1.5x /
  2x, the bar crops control-bar-keyboard-on / -off, sampler-panel-radial's top strip).

## 2026-12-17 · LF.1 👁 · The LFO like Live's (task/LF.1-lfo-live)
- What: the LFO's panel is rebuilt around a large display: the current shape with Depth, Offset and Phase applied,
  and a dot that moves with the live output (Jitter and Smooth included). Above it, seven shape icons (Sine,
  Triangle, Saw Up, Saw Down, Square, Random, Wander). Beside it: Rate with an Hz / ♪ switch (♪: note values 1/64 …
  16/1 with triplets and dotted, locked to the song), Depth, Offset, Phase, Jitter, Smooth, Hold, Retrigger (Off /
  Note / Bar) and a Trig jack (cable a track's note gate into it for Note on a track-level LFO). Random and Wander have
  no fixed curve: the display draws what the output did over the last cycle.
- Try: drop an LFO, cable its jack to a Utility's Gain, play; switch shapes, turn Phase / Depth / Offset, flip to ♪,
  turn up Jitter and Smooth, toggle Hold.
- Judge: the icons' legibility at 1x (Wander's glyph especially), the display's ±1.15 headroom, the ♪ glyph, the
  Trig jack's place under Retrigger. Jitter and Smooth recompile only when they cross 0 (Q?-LF.1-a).
- Goldens: stock-lfo-panel (the new face), lfo-panel-live (new: Triangle, synced 1/4D, a live dot).

## 2026-12-17 · SP.2 👁 · Tab sample picker as a sidebar (task/SP.2-tab-sample-picker)
- What: in the Tab sample picker a click plays a sample (again: stops it), a double-click / Enter places it, a row
  dragged onto a lane places it there. The right and bottom edges (grip in the corner) resize it, remembered in the
  settings. Long names show whole when there is room (the folder / length text gives way first), else shortened in
  the middle with the whole name in the tooltip / info view. At the bottom, the browser's preview strip: the clicked
  sample's waveform with its playhead (click to scrub), Prev / Sync and the preview volume.
- Try: Tab over a lane, click a few samples, drag the right edge wider, drag a sample onto another lane.
- Judge: the strip's height (64 px), the default size (580 × 520), the grip's look.
- Goldens: arrangement-sample-picker (the strip, taller default).

## 2026-12-17 · LK.1b 👁 · Lock Envelopes as a padlock (task/LK.1b-lock-icon)
- What: the control bar's "Lock" text switch is now a small padlock icon at the right end (open and plain while
  unlocked, closed and lit while locked; tooltip and info "Lock envelopes"). The grid readout is back to its full 84 px
  (the right group's gaps went from 6 to 4 px to make room).
- Goldens: the same 172 control-bar rows as LK.1, re-recorded (only the bar's right group moved / changed).

## 2026-12-17 · SP.3 👁 · Places and filter chips in the Tab sample picker (task/SP.3-picker-filters)
- What: a row under the picker's search: a places switch (All places, or one place of the library) and the browser's
  own filter chips (duration, BPM, rate, channels: a click steps, a right-click back to Any; the library's tags: a
  click filters by the tag). They narrow the list (with no text too). The chips are now one shared part of the browser
  and the picker.
- Goldens: arrangement-sample-picker (the filter row).

## 2026-12-17 · FX.1 👁 · Auto Pan, Auto Filter, panel editor basics (task/FX.1-autopan-autofilter)
- What: two new modules with the LFO built in. Auto Pan: the whole LFO panel plus Pan / Tremolo, Amount, Invert,
  Stereo Phase and Spin. Auto Filter: an EQ Band's curve, type, frequency, Q and slope, Drive, Dry/Wet, LFO Amount, Env
  Amount, an Envelope Follower's Attack / Release / sidechain picker, and the LFO panel underneath. Both panels are
  made of the existing modules' own panel pieces. The panel editor (a group's panel window, Edit) can now copy / paste
  elements between panels (Ctrl+C / Ctrl+V; a control the other group does not contain comes over unbound), add any
  element kind from the right-click Add menu, embed a group's whole panel (right-click > Embed Panel), and edit the
  width, visibility and shared style of several selected elements at once.
- Try: drop Auto Pan on a track with a pad, Tremolo and Pan; drop Auto Filter, turn LFO Amount and Env Amount. Open a
  group's panel window, copy a knob from the LFO's window into it.
- Judge: Auto Filter's layout (the empty band left of the LFO under the filter controls), the embedded LFO's frame.
- Goldens: auto-pan-panel, auto-filter-panel (new).

## 2026-12-17 · AL.1 · Ableton Live Set import (task/AL.1-als-import)
- What: File → Import Ableton Set… (and an .als picked in Open) makes a new project from a Live Set: tracks with
  names, colours, groups, returns, volume / pan / mute / solo / sends, tempo (and its automation), time signatures,
  locators, loop, arrangement MIDI clips with Live's note properties, audio clips (samples found beside the set,
  warp markers and mode, gain, transpose, fades), volume / pan automation. Dropping an .als on the arrangement adds
  its tracks after yours. The status line says what came in; its Report button lists what did not (Session clips,
  devices — those come with AL.2 —, missing samples, other automation).
- Try: import one of your own sets; check the Report.

## 2026-12-17 · FX.1b 👁 · Stereo Auto Filter, Auto Pan's Phase (task/FX.1b-stereo-filter-pan)
- What: Auto Filter's LFO is stereo now: Stereo Phase and Spin knobs beside LFO Amount; the left and right cutoffs
  move apart by them (Stereo Phase 0: together). Auto Pan's Pan mode uses Stereo Phase too: at 0.50 (the default) it is
  the classic left-right pan, at 0 both sides dip together.
- Try: Auto Filter on a pad, LFO Amount up, turn Stereo Phase; Auto Pan in Pan mode, Stereo Phase 0.5 → 0.25 → 0.
- Judge: where the two new knobs sit on Auto Filter's panel. The filter curve shows the left channel only.
- Goldens: auto-filter-panel (two more knobs).

## 2026-12-17 · BR17.A + BR17.E 👁 · Transform menu round 2, the padlock (task/BR17.A-transform-round2)
- What (Ctrl+Q): an inner ring next to the centre with ×2, ÷2, Legato, Reverse, Invert — a click applies at once, the
  menu stays open, click again to apply again (one undo step each). Every entry shows what it does in the Info view
  while the pointer is on it. Q applies an open popover (as Enter). Arpeggiate has the Arpeggiator module's 18 styles
  plus Steps and Distance. Arpeggiate and Strum now treat notes that overlap in time as a chord (they need not start
  together); with no chord the popover says so. Strum moves the notes later and keeps their length; "Keep end" gives
  the old behaviour, never shorter than a quarter of the note.
- What (paste / Ctrl+D in the piano roll): the new notes land on top, selected, and nothing under them is removed —
  drag them off and the originals stay.
- What (padlock): redrawn (open = the shackle lifted with one leg free, inside its box) and moved to the left of the
  computer-keyboard button.
- Judge: the inner ring's size and spacing; the open padlock at 1× and 2×. (Time… and Invert… on the outer ring keep
  ×3/2, ×2/3 and the lowest / highest axis.)
- Goldens: the control-bar rows (the padlock moved and changed).

## 2026-12-18 · BR17.B 👁 · Duplicate like Live (task/BR17.B-duplicate-like-live)
- What: in the piano roll a drag over empty space now leaves a highlighted time range (the grid cells it covered);
  Ctrl+D copies the notes one range later and moves the range and the selection to the copy, so pressing again tiles.
  Notes picked by clicking go their span later, rounded to the grid (a bar's worth of notes lands a bar later). In the
  arrangement, duplicating a time range also copies the automation of the whole range.
- Judge: the range's highlight in the piano roll.

## 2026-12-18 · BR17.C 👁 · Clicking clips, Ctrl+L (task/BR17.C-selection-loop)
- What: a click in a clip highlights the whole clip (its length is the selection), the playhead still goes where you
  clicked (a thin line inside the highlight); Ctrl+L loops the clip, Ctrl+L again turns the loop off. A click on the
  loop brace selects the looped section. In the piano roll Ctrl+L loops the highlighted range or the selected notes.
- Judge: the click line inside the highlighted clip.

## 2026-12-18 · BR17.A2 👁 · Transform menus clear of the notes, Space plays (task/BR17.A2-transform-placement)
- What: the Ctrl+Q ring opens above the selected notes (below or beside them when there is no room), not on the
  pointer; a transform's popover sits above the notes too, beside them when the selection is too tall. Space plays /
  stops while the ring or a popover is open, so the previewed result can be heard.
- Judge: where the ring lands for a selection near the top of the roll.
- Goldens: pianoroll-transform-ring (the ring moved above the notes).

## 2026-12-18 · BR17.D 👁 · The Tab sample picker as a small browser (task/BR17.D-picker-browser)
- What: the picker has the browser's left column (Collections, Places) instead of the places dropdown; with nothing
  typed it shows the chosen place's folders (only those holding samples) to open and close — click, Enter, Right /
  Left — and their samples; typing gives the ranked list within that place. Tab closes the picker.
- Judge: the left column's width at the picker's default size; the folder triangles.
- Goldens: arrangement-sample-picker.

## 2026-12-18 · BR17.J 👁 · VCA menu, spread range on number boxes (task/BR17.J-vca-smear)
- What: on the VCA (and every dial) a click anywhere under its "⌄" — beside or below the DC button — opens the dial's
  Range and Curve menu (the DC button still switches DC). A number box with a spread over lanes (a Math constant
  smeared by a matrix) shows the range in units ("25.2 Hz … 334 Hz") while the pointer is on it or it is dragged (and
  while the Spread tool is on); the Info view said it already.
- Judge: whether the click target under the chevron feels right.
- Goldens: lane-values-number-range (new).

## 2026-12-18 · BR17.F 👁 · Math: `y=` in Tab, X default, ordered variables, loops print (task/BR17.F-math-y-equals)
- What (Tab menu): type `y=tanh(x)` — the first row is "Math: tanh(X)"; Enter places a Math module set to it (over a
  cable: into the cable). A new Math module is `X`.
- What (variables): an ordered list; the first one is the module's first port. Drag a variable's NAME (the letter on
  the face) up or down to reorder; the rows and jacks move, one undo step. A renamed letter keeps its place, value and
  cables; a new letter goes last.
- What (ticket 23-30-27): a loop patched by hand inside a Math module with no delay now shows its equation, with the
  engine's automatic one-sample delay as `[-1]`, instead of "?".
- Judge: the drag feel (the letter follows the pointer, a line marks where it lands); whether the name is a good handle.
- Goldens: math-area-sketch (z1/z2/z3, 1x/2x) — the biquad's module starts as X, so its rows (and the left jacks'
  cables) are in a different order.

## 2026-12-18 · BR17.K 👁 · Send / Return nodes (task/BR17.K-send-return-nodes)
- What: two new blocks in Tab (type "send" / "return"): **Send** adds its input into a return track's bus (exactly as
  a track's send knob at 0 dB does) and passes it on; **Return** plays that bus (everything sent to the return, before
  its effects). Right-click › Bus picks the return. The mixers' send knobs and the return lanes are unchanged. A loop
  through them (a Return whose track sends back into the same bus) is closed with a one-sample delay.
- Judge: the names "Send A-Reverb" / "Return A-Reverb" on the blocks; whether a level knob on the Send is wanted.

## 2026-12-18 · LF.3 👁 · LFO draws its real output; Audio range (task/LF.3-lfo-real-curve)
- What: the LFO's display now draws what the LFO actually outputs. With Jitter or Smooth on, the line follows the dot
  (what came out over the last cycle) instead of the ideal shape; with both at 0 it is the ideal shape as before.
- What: a new **Audio** button under Hold (only in Hz mode) switches Rate to 1 Hz … 20 kHz, so the LFO can be used as
  an oscillator. At those rates the Saw and Square edges are smoothed against aliasing (aliases about 13 dB lower than
  a raw saw at 5 kHz); Sine is clean, Triangle is left as is.
- Judge: whether "Audio" is the right word on the button (the ticket said "FO"); the 1 Hz floor of the Audio range;
  how the display looks with Jitter on at slow rates (it fills in as the dot passes).
- Goldens: the LFO panel (right column moved down for the button) and every panel embedding it; a few project / device
  views where an LFO face or a ring colour shows.

## 2026-12-18 · FX.3 👁 · Tuner (task/FX.3-tuner)
- What: a new **Tuner** module (Tab › "tuner", or the browser's analysers). Put it on a track (or anywhere in a circuit):
  it names the pitch passing through as the nearest note of the **track's tuning** (12-EDO names like "A3"; other
  tunings as the piano roll labels them, e.g. "5/4" or a degree number), the cents off it (green within 3 cents), the
  Hz, the tuning's reference, a needle and a few seconds of pitch history. The needle's ends are where the next note of
  the tuning would be nearer (±50 c in 12-EDO, ±19.4 c in 31-EDO).
- It uses the Oscilloscope's pitch detection; it only runs while its face is on screen. SET: detector range, clarity
  floor, history length.
- Judge: the look (big grey name, amber when off, green when in tune); whether the reference line is useful; the
  history strip's speed.
- Goldens: tuner-panel (new).

## 2026-12-18 · BR17.G 👁 · No hidden latency; latency tags on cables (task/BR17.G-no-hidden-latency)
- What: a module that adds latency (a Limiter, a Stereo Imager set to Lin, a lookahead you chose) shows a small
  "3.0 ms" tag on the cables leaving it, a quarter of the way along, in the z⁻¹ tag's colours.
- Defaults: Stereo Imager Min (zero latency), Transient Detector Lookahead 0 ms.
- Judge: the tag's place and size; whether "ms" or samples reads better.

## 2026-12-18 · FX.2 👁 · Chorus-Ensemble, Phaser-Flanger, EQ Three (task/FX.2-chorus-phaser-eq3)
- What: three new modules in the Tab menu. Chorus-Ensemble and Phaser-Flanger embed the LFO's panel (as Auto Pan /
  Auto Filter); Phaser-Flanger also has the Envelope Follower's Attack / Release / sidechain.
- EQ Three: High / Mid / Low knobs with kill buttons under them, the two crossover frequencies and 12 | 24 dB chips.
  (Live's 48 dB slope is not offered: the crossover atom stops at 24 dB/oct.)
- Judge: the panel layouts (goldens chorus-panel, phaser-panel, eq-three-panel). The Notches knob reads "4.00" (a stepped knob shows decimals).

## 2026-12-19 · PR.1 👁 · Floating piano roll (task/PR.1-floating-roll)
- What: Preferences → Display → Windows → Clip Editor: Docked (as before, the default) | Floating. Floating, clicking
  a MIDI clip (arrangement, project-patch lane, double-click, Shift+Tab) opens it in a movable / resizable window over
  the app ("Track · Clip" title, Pin and × in its title bar); the detail view shows the device chain. Another clip
  retargets the window; pinned, the next clip opens a second window. Esc in the roll deselects; Esc on the title closes.
- The window holds the same ClipView as the docked editor (moved in and back), so every key and gesture is the same.
- Judge: where it first opens (bottom of the panels, 960 × 440), the Pin button's look, whether a single click should
  open it (now: yes, as the docked view follows the selection). Not checked in the live app.

## 2026-12-19 · PR.2 👁 · Tethers from the floating clip editor (task/PR.2-tethers)
- What: a faint dotted cable (notes-cable amber, 30 %) from the floating clip window's nearest edge to its clip's box in
  the arrangement or in its project-patch lane; a dot where it lands; scrolled off screen, it ends at the lanes' edge
  with a small arrow. It follows window drags, scrolls, zooms and canvas pans; nothing redraws while idle.
- Goldens: clip-window, clip-window-offscreen, clip-window-patch (new).
- Judge: visibility (30 % may be too faint on the patch canvas), the arrow's size, whether the tether should stop at the
  window's edge or come from its title bar.

## 2026-12-19 · CW.1 👁 · Floating circuit window (task/CW.1-floating-circuit)
- What: Preferences → Display → Windows → Circuit: In place (as before, the default) | Floating. Floating, Ctrl+Alt+P
  (or Open in Circuit View / Ctrl+Alt+C) opens the project circuit in a movable window over the right part of the
  screen; the arrangement stays visible beside it. Clicking a track header frames its band in the window; clicking a
  block selects its track in the arrangement. A faint tether runs to the selected track's lane.
- Goldens: circuit-window (new); display-prefs (the Circuit row); plugin-param-strip and project-patch-lane-edit lose a
  stray cable badge: the Device view's cable layer drew ends on the hidden device chain (stale jack places); it now
  draws nothing while that view is hidden.
- Judge: where it first opens (62 % × 75 % of the panels, bottom right), whether framing the band on every track click
  is too jumpy (it zooms), the tether to the lane (vs. the header). Not checked in the live app.
## 2026-12-19 · TH.1 👁 · Theme presets (task/TH.1-theme-presets)
- What: Preferences → Display → Look → Theme: Slate (today's), Oxblood, Amber Scope, Verdigris, Plum Orb, Night Etch,
  Cream Board (light). The switch repaints at once and is kept in the app settings.
- Colours only (the cable / frame / knob / background styles of the mocks are TH.2). The four colour presets leave the
  devices in their normal form (the F mocks); Night Etch and Cream Board turn them into dark chips with red values.
- Judge: goldens theme-<preset>.png (the mocks' project), theme-cream-board-{arrangement-basic, pianoroll-velocity,
  display-prefs}.png (the light theme's text / grid / selection contrast). Palettes are recipes in
  tools/themes/make_themes.mjs (hue, darkness, cable colours): tweak and rerun. Not checked in the live app.

## 2026-12-19 · TH.2 👁 · Style flags (task/TH.2-style-flags)
- What: a theme now also says how cables, group frames, knobs and the canvas background are drawn. Night Etch: glowing
  cables, glossy orb knobs, faint etched squares behind the circuit. Cream Board: cables as three thin traces, toothed
  group frames. New presets: Ribbon & Silicon (striped ribbon cables, knobs as LED bars on dark plates) and Mandala
  Tiles (red line field, cream ornate tiles for groups, hex-rosette knobs, trace cables).
- Judge: goldens theme-night-etch, theme-cream-board, theme-ribbon-silicon, theme-mandala-tiles (the mocks' project).
  Not done from the mocks: hazard stripes, chip-shaped devices, the medallion for collapsed groups, the robot-head
  master meter, LED digits; mixer faces keep their own knobs. Not checked in the live app.

## 2026-12-19 · SW.U1 👁 · UI consistency round 1 (task/SW.U1-ui-consistency)
- What: every views/ui golden was rendered under Cream Board and Night Etch (a local, uncommitted switch) and looked
  over. Broken in Cream Board: the Tab / node menu and the sample picker drew the chrome's dark ink on their black panel
  (names, the selected category, descriptions, port and parameter names nearly invisible); now new face.text /
  textDim / textOff tokens (same values as before in the dark presets). A device's preset box drew light title text on
  the chrome field (light in Cream): now the chrome's text (Slate: the "Default" label a shade less bright). Keyboard:
  F10 opens the menu bar's File menu; Left / Right walk the menus.
- Judge: in Cream Board, Tab in a circuit (node menu) and a device with a preset box. Goldens moved: the preset row of
  device-meta-{bandwave,chain,loudness,scope,spectrogram,spectrum,stereo}, midi-map, plugin-panel. Not done: hover
  help audit, the track volume box's dark digits on teal in Cream Board (3.3:1). Not checked in the live app.

## 2026-12-19 · SW.P3 👁 · Far-zoom panel tiles (task/SW.P3-patch-incremental)
- What: a closed module (group panel) under 16 device px on its longer side is now a flat tile: a 1-px frame, the
  plate, a title bar along the top and its 6 largest controls as rects of their averaged colour (made once per layout,
  not per frame); no jacks or live values. It was a 6-px threshold with every element's static layers and a live swatch
  each, every frame. Selected / hovered: the frame takes the selection / hover colour.
- Judge: golden project-patch-far (64 tracks fitted). Zoom out from one band towards the whole project: the switch to
  tiles happens where the controls are a couple of px; check it does not pop visibly. Not checked in the live app.

## 2026-12-19 · SW.U2 · UI round 2 (task/SW.U2-ui-round2)
- What: every control of every built-in module's panel now says what it does in the info view ("<what it does>. Now:
  <value>. Range <min> to <max>." — the range for continuous controls, a switch as Off / On, a menu / tabs by its item
  name instead of a bare index). The mixer's volume / send boxes: the digits over the value bar take light or dark ink
  by contrast where the field's ink does not reach 4.5:1 on the bar (Cream Board's dark digits on teal; Slate's cream
  digits on teal were 4.2:1, now white there). Any text on a track / clip colour that reaches neither the dark nor the
  light clip ink at 4.5:1 falls back to black / white (ui::textOn). Cream Board: the circuit's port / band name pills
  drew light text on its light pill (now the chrome's text); the MOS circle and chart's interval / mode labels darkened
  until they read on the cream chart.
- Judge: hover knobs of a few modules (Compressor, Sampler in Granular, the LFO) and read the Info view; the mixer in
  Cream Board and Slate; the MOS circle in Cream Board. Not checked in the live app.

## 2026-12-19 · TH.3 👁 · Mock extras (task/TH.3-mock-extras)
- What: four new theme style flags (chosen once per paint), set by the styled presets. Ribbon & Silicon (mock C):
  device panels drawn as chips (a row of pins down each side, a notch on top, a pin-1 dot); numeric readouts as LED
  digits (knob readouts and number boxes in a dark framed window, digits in the value colour); a hazard-stripe block at
  the right end of a group capsule's title strip. Mandala Tiles (mock D): a closed group without a panel shows a
  medallion tile (toothed inner frame, hexagram rosette) instead of its miniature.
- Judge: goldens theme-ribbon-silicon (moved), theme-ribbon-silicon-group, theme-mandala-tiles-group (new) beside
  tests/views/fixtures/themes/ref/C_ribbon_silicon.png and D_mandala_tiles.png. Not done from the mocks: hazard stripes
  on track headers / the separator above the master, the robot-head master meter, chips for native-engine faces
  (Wavetable, Envelope) when shown inside an open group. Not checked in the live app.

## 2026-12-19 · SW.U3 👁 · UI round 3 (task/SW.U3-ui-round3)
- What: hover help for menu entries and ports. Highlighting an entry of any stock menu (menu bar, track header, clip,
  lane, the project patch's block / band / mixer menus and their submenus) puts its label and a one-line "what it does"
  in the info view (with its shortcut); the Tab menu shows the highlighted node's description there. Hovering a module's
  main pin or a jack on its panel in the project patch says what the port carries ("Utility · output Out — The input
  after the channel matrix, gain and mute."). TH.3 leftovers in Ribbon & Silicon: a hazard block after each band's name
  (in its title strip, or beside its name pill zoomed out), a hazard strip across the gap above the master, and engine
  faces (Wavetable, Envelope …) drawn as chips (pins down both sides, frame, pin-1 dot), in open groups and elsewhere.
- Judge: goldens theme-ribbon-silicon, theme-ribbon-silicon-group (moved: hazards, chip pins), project-cable-drag (its
  info line now the port's text). Hover a few menu entries and module pins in the app and read the info view; the help
  lines are first drafts (menu_help.cpp, module_help.cpp kPorts) worth a read. Not checked in the live app.

## 2026-12-20 · SW.U4 👁 · UI round 4: keyboard, help text, error states (task/SW.U4-ui-round4)
- What: the keyboard reaches what the pointer reaches. Module panels: Tab / Shift+Tab walk a panel's controls in reading
  order with a focus ring (accent.focus), arrows step, Enter types or presses, Space presses, Esc gives the keys back
  (Device view / panel window: Tab into the panel; project patch: arrows select blocks, Enter enters the selected
  block's panel). The Menu key / Shift+F10 opens the context menu of the selection (clip, track, block). Focus colour
  changed in Cream Board (#B01E25) and Mandala / Night Etch / Ribbon & Silicon (#FF7479): ≥ 3:1 on every surface.
  Help lines: a pass over the SW.U2 / U3 drafts (43 rewritten, 6 were wrong). Error states say what to do next: missing
  samples (status button Relink…, the Sampler well says "Sample file missing"), no audio device (status line + Audio
  Settings… button), missing plugin / device, a project that does not open (and `--project` with a bad folder no longer
  quits: the window opens with the message).
- Judge: open a module panel, press Tab a few times, arrows / Enter / Space; select a clip and press the Menu key; look at
  the focus ring colour in the four changed themes. Not checked in the live app.

## 2026-12-20 · TT.1 👁 · tethers as loose cables (task/TT.1-loose-tethers)
- What: the line from a floating clip editor / circuit window to its clip or track lane is now a hanging cable drawn by
  the circuit view's own cable painter and rope (plugs at both ends, the theme's cable style: plain tube, Night Etch's
  glow, Ribbon & Silicon's striped ribbon, Cream Board / Mandala's bundle), thinner and at 60 % opacity so it reads as a
  tether. Its sag is ≈ 11 % of its span at any length (circuit cables tighten when long; a long tether would be almost
  straight). Dragging the window swings the cable, which settles within ~1.75 s. Off-screen target: the cable runs to the
  lanes' edge and ends in an arrow.
- Judge: open a clip in a floating window and drag it around; Circuit → Floating and select tracks; scroll the clip off
  screen; try a styled theme. Goldens: clip-window, clip-window-offscreen, clip-window-patch, circuit-window,
  circuit-window-ribbon-silicon (new). Not checked in the live app.

## 2026-12-20 · OS.1 · Preferences → Project tab
- New tab "Project" (settings saved with the song): Feedback-Loop Oversampling Off / ×2 / ×4 / ×8 (default) / ×16, with hover help. Golden: project-prefs; the other prefs goldens gain the tab label. Check: wording of the help, whether the tab belongs in Preferences at all (it is the first per-project setting there besides the MTS-ESP source).

## 2026-12-20 · BR20.E · theme parts (task/BR20.E-theme-parts)
Preferences → Display → Look: under Theme, Palette, Knobs, Cables, Group Frames, Background and Extras (Chips, LED
Digits, Medallions, Hazard). Pick a theme, then change one part: the rest stays and Theme reads "<theme> (modified)";
picking a theme again resets every part. Look at: tests/views/golden/theme-mixed-cream-ribbon.png and
theme-mixed-cream-ribbon-group.png (Cream Board colours with Ribbon & Silicon's chips, LED digits, ribbon cables and hazard
stripes), and the Display tab golden with the new rows. Not checked live.

## 2026-12-20 · BR20.A / BR20.B · Note Hz through Math, lane UI on a Phase Accumulator, a note-less In cable marked
- What: a lane cable onto any control inside a module (the Matrix → Phase Accumulator Frequency of ticket 13-16-44) now
  gives that module the lane UI: lane tabs, the Spread column and the lane dots, as a lane cable into its main input
  did. A new cable that carries a note's Hz through a Matrix / Lanes / Math onto a knob starts at depth 0 (it used to
  throw the knob to its end); the status line says so. A note's Hz into a Matrix: the status line says it is not a
  splitter and points to Lanes + a Spread on Pitch (and the Matrix's hover help says so too). BR20.A: a cable from an
  instrument's In that carries nothing shows a small warning "!" at its input, explained on hover and in the readout.
- Judge: the ticket projects (tests/app/fixtures/br20a_math_hz, br20b_lane_knob); unison as Lanes (8) → Phase
  Accumulator In + Spread on Pitch. The warning "!" uses BR.K's dead-end mark (Q?-BR20.A-a). No goldens changed. Not
  checked in the live app.

## 2026-12-21 · PU.1 👁 Phaser-Flanger panel: knobs per mode, folded Envelope, live knob icons
- Look at: tests/views/golden/phaser-panel{,-flanger,-doubler,-open,-lit}.png and panel-glyphs.png. The mode tabs carry
  a glyph + name (notch comb / swept comb / doubled wave); the first row shows only what the mode uses (Phaser: Notches,
  Center, Spread, Feedback, Ø; Flanger: Time, Feedback, Ø; Doubler: Time), packed left; the common row (LFO Amount,
  Stereo Phase, Safe Bass, Warmth, Dry/Wet); the LFO; then "Envelope" (Env Amount, Attack, Release, Sidechain On /
  Source), folded by default: the panel is 332 high folded (380 before), 396 open. While folded, a lit dot beside
  "Envelope" says Env Amount ≠ 0 or the sidechain is on.
- Every knob has a small live glyph in the gap under its dial that follows its value (Warmth's soft clip bends harder,
  Safe Bass's corner moves right, Feedback's loop thickens, …). Judge size / legibility at 1x in the app; they may want
  to be brighter or larger. Not checked in the live app.

## 2026-12-21 · PU.2 👁 Modulation / space panels: Auto Filter's Envelope folded, Chorus per mode, icons
- Look at: tests/views/golden/auto-filter-panel{,-open}.png, chorus-panel{,-vibrato}.png, auto-pan-panel.png,
  convolution-face.png. Auto Filter: Drive / LFO Amount / Dry/Wet and Stereo Phase / Spin beside the filter, the LFO
  right under the filter's controls (the empty band gone), then the "Envelope" fold as the Phaser's (Env Amount, Attack,
  Release, Sidechain), folded by default with its lit dot: 376 high folded (392 before, Envelope always shown), 440 open.
  Chorus: Dry/Wet hidden in Vibrato (the wet alone); icons on Feedback, Width, High-pass, Warmth, Stereo Phase; Invert is
  a Ø button. Auto Pan: Ø button, Stereo Phase icon (the mode tabs stay text: "Tremolo" with a glyph did not fit 54 px).
  Convolution: Low Cut / High Cut / Width icons.
- Left as they were (nothing hidden per mode, no set-once section): EQ Three, Delay, Reverb, Stereo Imager, LFO.
  Not checked in the live app.

## 2026-12-21 · PU.3 👁 Dynamics / drive panels: sidechains folded, Utility per mode, icons
- Look at: tests/views/golden/compressor-panel{,-open}.png, envelope-follower-panel.png, transient-detector-panel.png,
  limiter-panel.png, stock-saturator-panel.png, stock-utility-panel.png. The Compressor, Envelope Follower and Transient
  Detector lose their right-hand Sidechain column (520 → 394, 434 → 302, 434 → 302 wide): the sidechain is a "Sidechain"
  fold under the panel, folded by default, its dot lit while On (or the Compressor's Listen) is on; open: On, Listen,
  Source, Gain, Mix, EQ (+ its frequency only while EQ is on).
- Icons: Compressor Ratio / Attack / Release / Dry/Wet; Limiter Ceiling / Release; Saturator Drive (soft clip bending),
  Soft Clip, Dry/Wet; Utility Width / Balance. Utility: Mono hides Width / Mid/Side and the Mid/Side switch.
- ~50 scene goldens with a Saturator / Utility in them moved for those icons only (checked several diffs).
- Not checked in the live app.

## 2026-12-21 · BR21.D 👁 Patch gestures: Delete heals, warning popups, modulated controls, LFO voices
- Delete on a selected module now heals (what fed its main input is wired to what its main output fed); Ctrl+Delete and
  the block menu's "Delete and Unwire" delete plainly. The menu's "Dissolve" item is gone (Delete does it).
- Hover any "!" warning mark (a group's dead end, a note-less input, a refused cable's input): its reason pops up in a
  tooltip right above the mark (no delay), gone when the pointer leaves.
- A control with a cable plugged into it (the Wavetable's position slider with an Envelope on it) takes click-drags
  again: the plug drawn on the control no longer grabs the press (it dragged the module). Over a control, the plug is not
  hit for hover / select either: pick a modulation cable by its rope.
- LFO in an instrument (poly): the display draws one trace per sounding voice — the newest solid, the others dotted and
  faded, a dot each — never the voices' sum, always inside the plot. No golden shows it (needs a running engine).
- Not checked in the live app.

## 2026-12-21 · BR21.F 👁 Tuning wheel as a floating window; MIDI-learned generator full range
- The MOS wheel (Ctrl+Shift+W, a tuning chip) is a floating window like Circuit / the piano roll: clicks on the app
  under it work and leave it open; title bar moves it, edges resize; "–" in its title bar folds it to the MOS circle
  alone, "+" unfolds. × / Done / Esc (while focused) / Ctrl+Shift+W close it. It follows the document (a controller or
  lane moving the generator shows on its slider).
- Its hardness slider (the Generator) is MIDI-mappable (MIDI Map mode: click the slider; or right-click → MIDI Learn) and
  automatable (right-click → Show Automation), with the mapping mark as on the tuning block. Discrete choices stay clicks.
- MIDI-learned generator now follows the knob over the whole collapsed – equalized – collapsed span (it re-armed Pickup
  at every move and locked near where it was picked up). Pickup itself still waits until the knob reaches the slider's
  position once — that is the "locked for a few seconds" at the start; set Takeover None/Scale if unwanted.
- Goldens moved: mos-wheel-popover(.png, -1.5x): the window's title bar. Not checked in the live app.

## 2026-12-21 · BR21.C 👁 Math language: names, no built-in constants; impulse zoom + trace
- Math text keeps your case: `b = 2*a` stays `b = 2 * a` (letters and names are never capitalised; `f` and `F` are two
  names — the ticket's `T = 1/(pi*F/48000)` with a line `f = …` now works once `pi` is defined).
- Names are whole words (`b1`, `gain`, `ab`); `ab` is one name, not a * b. Write `*` for every product; only a number
  may stand before a name / bracket (`2x`, `3(a+b)`). pi, tau, e, phi are gone: define them (`pi = 3.14159265`); an
  undefined name is the usual red error ("'pi' is not defined").
- Impulse view: the wheel over it zooms out (×2 per notch) to 1024 samples and back in to 8; double-click = automatic
  length. Stems now carry a faint traced curve — the band-limited waveform through the samples.
- No golden moved. Not checked in the live app.

## 2026-12-21 · BR21.G 👁 Sidechain from your own chain; a jack to drag a cable onto
- The Source picker of every sidechain (Compressor, Envelope Follower, Transient Detector, and the Envelope section of
  Phaser / Auto Filter / … ) now lists "This chain: Pre FX" and "This chain: <block>" for each block before it, then
  other tracks as before — a single track can sidechain from an earlier point of its own chain.
- A small jack (ring) sits at the right of the Sidechain (or Envelope) fold header, visible folded or open: drag a
  cable onto it from any earlier block's output; that also switches Sidechain On (one undo step).
- Goldens moved for the jack only: compressor-panel(-open), envelope-follower-panel, phaser-panel(-flanger, -doubler,
  -open, -lit), auto-filter-panel(-open). Not checked in the live app.

## 2026-12-21 · CI.1 👁 The circuit inside the normal views (experiment: four modes to compare)
- **Ctrl+W** opens and closes the circuit (was Ctrl+Alt+P). View > Circuit Opens (or Preferences > Display > Windows >
  Circuit) picks where: In place, Floating, **In device**, **In track**.
- In device: the selected device's frame grows with its circuit (beside its panel; under it when the circuit is wide) and
  the Device view gets taller; closing gives the old height back. In track: the circuit opens under the track's row;
  drag its bottom edge for height, × closes. Both show only the selected device, and several can be open.
- Floating opens on the selected track with every other track minimised.
- Minimised tracks in the circuit view are now a lane with the coloured header on its right, no bars between lanes.
- Goldens: new circuit-in-device, circuit-in-track; moved circuit-window(-ribbon-silicon), display-prefs,
  theme-cream-board-display-prefs. Not checked in the live app.

## 2026-12-21 · BR21.B 👁 Mix + OS strip on every module (tickets 2026-12-21_07-58-27, _08-02-07)
- Every module face has a strip along its bottom: a horizontal **Mix** bar (0–100 %; drag it, automate it, MIDI-learn it,
  or cable into it like a knob) and an **OS** menu (1× / 2× / 4× / 8×, the group's oversampling). Sources, analysers
  and lane utilities show OS only. Round faces (the Phase Accumulator, the VCA, the Sampler) show no strip.
- The modules' own Dry/Wet / Mix knobs are gone: Saturator, Compressor, Auto Filter, Chorus, Phaser, Reverb and
  Convolution. Their defaults moved to the strip (Chorus 50 %, Reverb the preset's, Convolution 35 %). The Oversample
  menus on EQ, EQ Band and Math are gone too.
- At Mix 100 % / OS 1× a module costs exactly what it did. Below 100 % the dry is time-aligned to the module's latency.
- Check: the strip's look under a folded section (Phaser / Auto Filter Envelope folded); Chorus Vibrato now needs Mix
  100 % for a pure vibrato. Not checked in the live app.

## 2026-12-21 · BR21.E 👁 Utility, Auto Filter, Chorus-Ensemble compact (tickets 2026-12-21_08-04-22, _08-14-48, _08-23-42)
- Utility: Width sits under the mono controls and greys out (with Mid/Side) in Mono instead of disappearing; Gain over
  Balance over Mute on the right.
- Auto Filter: the type is a row of icons (no dropdown) under the curve; Frequency, Q, Drive (Gain for the shelf / bell
  types) are knobs. One LFO amount: the LFO's own Depth knob is gone from this panel. Rarely used LFO controls and the
  Envelope are folded sections. Folded it is 240 x 328 (was 432 x 376); opening both sections makes it much taller.
- Chorus-Ensemble: the same LFO section, two rows of knobs; 240 wide (was 604), a little taller than before.
- Check: whether the LFO section should start folded, and the open Auto Filter in the Device view. Not checked
  in the live app.

## 2026-12-21 · CI.2 / RV.1 👁 Mixer column in the floating circuit, Reverb controls (tickets 2026-12-21_20-23-15, _20-31-44)
- Floating circuit: the mixer sits under its track's label in the right column and stays at the window's right edge while
  you pan and zoom. Click a label to expand or fold the track. Only the floating window does this.
- Reverb: Size, Mod and Predelay start at 0 ms; new Low Cut, High Cut, Damp Freq, Mod Rate, Mod Spread; Mod is in ms (to 10).
- Check: zoomed in past the point where the column would cover 60 % of the window, it scrolls away; the sound of Size
  near 0 and of deep Mod. Not checked in the live app.

## 2026-12-22 · BR22.E 👁 Lane count stepper, pitch zoom (tickets 2026-12-21_23-09-57, _23-13-22)
- Every N chip (Lanes, Merge, Unpack, Pack, Matrix, Spread, Reverb) is a stepper: minus, the count, plus. 1 to 16 lanes
  (1 to 8 stereo). A click on the count lists them all; Up / Down step it.
- An odd count has a middle lane that goes to both ears; the others alternate left and right.
- Phase Accumulator: a small button by the lower end of the Pitch arc steps it through ±96, ±12 and ±1
  semitones. Value, spread and modulation depth drags all get finer with it. A value outside the range shows an arrow at the
  arc's end and keeps its readout.
- Check: the button's size and place at 100 % zoom; the sound of repeated notes with long releases (they now overlap
  instead of being taken over); Wavetable Drive with Bias away from the centre. Not checked in the live app.

## 2026-12-22 · BR22.A 👁 Windows, keys, small UI (tickets 2026-12-21_21-23-01 to _22-44-26)
- **S** tapped solos the selected tracks (all of them soloed: unsolos) from any view; holding S and dragging a block in
  the circuit still resizes it. Ctrl+D held keeps duplicating. Tab opens the picker of the view under the pointer.
- Clicking a floating window brings it to the front; a new one opens on top. Preferences is now such a window: drag its
  title; a click outside no longer closes it (Esc, x or Ctrl+, do).
- With the floating circuit open, clicking a track shows and expands it there; it folds again at the next click unless
  you folded or unfolded it yourself.
- Sends always show in the arrangement's headers: with return tracks every row is one line taller by default. In a very
  low row they replace the tuning chip / audio input line (in automation mode the parameter chooser has that line first).
- Ribbon & Silicon: switches that are on are a warm white (not yet those inside module faces: Q?-BR22.A-a). Three other themes have on = about the record red and were
  left alone: Cream Board, Mandala Tiles, Night Etch.
- MOS wheel: no Revert button ("reset intervals" is the one reset); a middle drag pans the chart.
- Check: the taller default rows, and the warm white in the Device view. Not checked in the live app.

## 2026-12-22 · GU2.1 👁 Groove window (plan docs/plans/GU2.md)
- Highlight bars on any tracks (or click a clip), press **G** or **Groove** in the control bar. The window has the curve, the
  circle and the controls; it follows the selection while open. Ctrl+A first grooves the whole song.
- Only the highlighted tracks and bars change. A coloured line and label ("Swing 48%") mark where; click a label to reopen it.
  What most tracks play is one line in the ruler; rows show only where they differ, "Straight" included.
- **Vary Over Time** draws swing, hardness or mode across the bars. The swing fader then moves the whole curve.
- Gone from the screen: the strip under the ruler, the Master groove switch, the header's groove chip, the roll's G lane tab.
  The old curves on the rows: View > Groove Curves on Tracks.
- Check: how it sounds (tested on a silent device only), and whether a track added later should pick up a whole-song groove
  (it does not: Q?-GU2.1-a).

## 2026-12-22 · BR22.B 👁 Circuit layout and drawing (tickets 2026-12-21_22-04-16, _22-26-09, _22-42-41, _22-57-31, _22-59-10, _23-26-11, _23-32-36)
- Ctrl+G packs the modules: rows and left-to-right order kept, empty space closed; one undo puts every module back.
- Every group you make has a Mix + OS strip: bottom of its open frame, bottom of its closed face. Instrument groups have
  OS alone.
- Notes come out of one jack on the track's left edge; drag as many cables from it as you like. Tuning and groove are
  plain panels left of the track, without cables.
- There is always room for a module between the last block and the mixer (160 units), also with a mixer you placed. No
  group or module goes past the track's left edge; a group growing left pushes the rest right.
- Cables from a folded track are drawn, from its row (the Envelope Follower's sidechain).
- Ribbon & Silicon: switches inside module faces and the automation-mode button are warm white when on.
- Check: the size and place of the strip on an open frame; the packing on your own patches; the text of an opened tuning
  panel in the floating window while zooming. Not checked in the live app.

## 2026-12-22 · BR22.C 👁 Parallel instruments, depth rings, Math names (tickets 2026-12-21_23-00-23, _23-03-38, _22-14-19)
- Two instruments in one track: paste a second one, or wire modules by hand and press Ctrl+G. Drag cables from the track's
  jack into both and from both to the mixer's jack. Whatever reads the notes becomes an instrument, with its own title and
  voices.
- Ctrl+Shift+G works on such a group too. Deleting an instrument no longer sends the note's Hz into the effect after it.
- Every cable on a knob, slider or time bar shows its depth ring faintly at rest, also at depth 0. A Raw cable has a hollow
  handle: drag it to give it a depth.
- A note's Hz through a VCA is a pitch: 50 % bipolar on a Delay's Time follows the notes. Outside an instrument the newest
  note counts, and its pitch is held after it ends.
- Inside a Math module, inputs keep the equation's letters; a result has a letter the equation does not use:
  `x * (b - 1)` holds `b - 1` and `x * a`.
- Check: how strong the faint rings are on a busy panel; the notes cable to a second instrument runs behind the first.

## 2026-12-22 · BR22.H 👁 A song made by hand in the app, and what got in the way
- Tab, "drum machine": sequencer and kit arrive wired. Fold a section of a module: its jacks and cables move with it.
- Draw Mode: a quick stroke leaves no gaps. Shift+click on a second clip selects the clips between too. Home / End / arrows
  move the play start; the zoom keys (= / -) hold the time selection or the play start in place.
- Automation menu (A, a track's parameter menu): one entry per module with its knobs by name ("Auto Filter: Frequency",
  it was "Frequency: value"), without the constants of its circuit.
- Two blocks close together: the cable goes straight across the gap instead of looping round them.
- Check: menu labels are 5 px further right where a colour dot is shown (tuning menu); the step grid's drum names.

## 2026-12-22 · GU3 👁 Groove mode (plan docs/plans/GU3.md)
- **G** works like automation mode for grooves: every track shows its groove as a line, dotted and faint where it plays
  straight. G again closes it. The same settings have the same colour on every track.
- Highlight tracks with different grooves: the window lists each one with its tracks, bars, a small circle and a swing fader,
  and each edits only its own tracks. Click one for the big circle and the other controls; click again to fold them.
- **All grooves** moves every swing by the same amount; **Make All the Same** puts the picked groove everywhere.
- Ctrl+C / Ctrl+V copy grooves while the window is open; Delete makes the highlighted bars straight.
- Check: how it feels by hand (tested through the app's own input handling and screenshots, not with the real mouse), and the
  colours over your own clip colours.

## 2026-12-22 · BR22.L 👁 Small things found while making a song (ticket 2026-12-22_07-44-57 and seven follow-ups)
- Groove window: drag a dot round the circle; it moves that step like the point on the curve (snaps, Shift: free, Esc puts it
  back). A drag on the ring between the dots still changes the mode. The downbeat's dot stays.
- Tab: "eq", "delay" and "noise" + Enter place the EQ, Delay Tap and Noise modules; the atoms of those names come after them.
- An equation that is not valid yet stays in the box, underlined, when you click elsewhere; the last valid one plays on and
  Esc returns to it.
- The control bar fits down to 840 px; the window cannot be made smaller than 840 x 500.
- Opening the circuit no longer marks the project as modified. An opened song fills the arrangement's width.
- Piano roll: = and - zoom the time (they did nothing there before); Shift+Up / Shift+Down scroll the moved notes into view.
- Automation menu: a module's inner modules are in its own entry ("Basic Synth", then "Phase Accumulator: Frequency").
- Check: the hand and the ring round a dot under the pointer; the control bar at your usual width; the length of a synth's
  automation submenu. Not checked in the live app.

## 2026-12-22 · BR22.F 👁 Displays that keep moving (tickets 2026-12-21_21-30-26, _21-33-32, _21-41-29, _22-33-16, _22-19-18)
- Spectrum (EQ, Auto Filter, Spectrum panel): a new picture every display frame, also while a filter sweeps.
- Math z-plane: cabled coefficients keep their value while stopped, before the first play and after loading; turn a knob
  while stopped and the poles move.
- Stereo Imager: its displays show the sound after Mix; at Mix 0 % the dry signal.
- A Phase Accumulator cabled to nothing audible turns while you can see it, also stopped. Off screen it costs nothing; on
  screen a moving display keeps the engine running while stopped. A still picture lets it sleep after 10 s.
- Knobs of a plugin editor in the circuit: the editor gets one mouse move per frame, the latest.
- Check: a filter sweep on the EQ; an ST4b knob dragged fast. None of it was
  checked by eye, and ST4b itself was not tried (test plugins only).

## 2026-12-22 · VS.0 👁 The Waterfall on the GPU, and scrolling without stutter (PQ Meter's fixes)
- The Waterfall draws every slice, smoothed, coloured and lit per pixel, solid and wireframe. A new slice no longer shifts
  or rescales the others: each stands at its own time, and the box is always the whole Span, so history fills it from the
  front (it used to stretch what there was over the box).
- Crests have no dark ragged line any more (PQ Meter still has it: its light flips where the normal tips over).
- The Spectrogram, the Waterfall and the Stereo Spectrogram move the same distance every frame whatever the audio buffer
  size, about 30 to 50 ms behind the newest audio. After Stop the picture runs out to the last sample and stands still.
- The Spectrogram has no blank sliver at its right edge.
- Dragging the browser's edge or the detail splitter no longer waits for the disk on every move (the settings file).
- Check: the Waterfall while playing, alone and with several open, also zoomed in on the canvas; a turned camera with
  Perspective; whether the first second after Play looks right. Checked in offscreen pictures only, not in the live app.
## 2026-12-22 · BR22.M Sound bugs found by the audit
- Undo of adding an instrument plugin: the track plays again. Adding or re-routing a track while playing no longer cuts holes
  into plugin instruments. An edit on a track with a Convolution Reverb or an Imager curve no longer clicks.
- Status line: a change the engine cannot play is named there until the next one that works.
- A take that ends while you still hold a drag is kept, also when you press Esc.
- Groove: flattened, bounced and recorded audio sounds as it did before; it was grooved a second time.
- Plugins: echoes and reverbs ring out (10 s of silence before a plugin is skipped); keys in a plugin's own window sound while
  stopped. The price: while a plugin's window is open the engine does not sleep.
- A meter that got an infinite peak falls again. Projects in folders with e.g. Japanese names no longer crash.
- OS on a group with a Sampler, Convolution, Imager, Tuner or Noise no longer changes pitch, length or level.
- Two tracks can record Resampling at once; both on Monitor In is refused as a loop.
- Check: a plugin delay's tail after Stop; a flattened track under a groove. Not checked in the live app.


## 2026-12-22 · VS.2 part A 👁 The Visualizer window: its spectrogram (no menu entry yet: nothing feeds it)
- Every top-level group / track in its own colour over the song's time; the hue is whoever is loudest there, the
  brightness the whole mix. Solo decides who is shown; click a name: only it, double-click (or its arrow): the group's
  members, Esc: back; point at a name: the others dim.
- Tracks of nearly one colour are pushed apart, and keep their colour when others come and go. Grey tracks get a hue.
- Hatched: never played. Darker: printed before the track was last edited.
- Time and frequency zoom and scroll as in the arrangement; a click places the start marker (the ruler still plays from
  where you click, as everywhere).
- Pictures from test signals: `build/check/tests/visualizer_*.png` (test case "visualizer pictures"). Check: whether the
  colours are far enough apart, how dark quiet sound is, how strong "outdated" and the hover's dimming are.

## 2026-12-22 · VS.1 👁 The Visualizer hears the project: View > Visualizer (Ctrl+Alt+V)
- Open it and play: every track prints its sound along the song, at the place where it is heard; playing a part again
  overwrites it. What played while the window was closed is not printed (hatched).
- After an edit the tracks it changes are darker until that part is played again: their own notes, clips, devices,
  automation and fader, what feeds them, the group they are in, the returns they send to. Names, colours, solo and zoom
  change nothing. A tempo change makes every track darker.
- Solo never erases: only what sounds as it would without the solo is printed (the soloed tracks and what is in a soloed
  group). A mute prints silence.
- Check: play a real song once through with the window open and look whether tracks stand where their clips are; loop two
  bars and turn a filter; solo a track, play, unsolo; delete a track and undo (its print is gone, on purpose); close and
  open while playing. Not tried in the live app.

## 2026-12-22 · VS.2 part B 👁 The Visualizer's stereo image
- Above the spectrogram: every track between left and right (bottom: lows, top: highs) in its own colour, over the others:
  louder is brighter, wide is wide, narrow sounds lie on top of wide ones. Playing: what you hear. Stopped: what was
  played at the start marker (the first 1/24 note), so a click in the spectrogram shows that place. Two switches in the
  window hide either view.
- Point at it: frequency, note, pan and the track. Point at a track's name: the others dim, in both views.
- Fixed: where the analysis came too late (a stall), the old print is kept; it was overwritten with silence.
- Colours, both views: where two tracks sound together the louder one's colour wins sooner (less brown), quiet sound keeps
  its colour, the lows are black where only the analysis' own smear was (the curtains beside every kick), and up to ten
  tracks are also told apart with red-green colour blindness (orange next to yellow becomes pale or shifts its hue).
- Pictures from test signals: `build/check/tests/visualizer_stereo_*.png` (test case "visualizer stereo pictures"). Check on
  a real mix: whether wide sounds are bright enough, whether parts in the middle (kick, bass, vocal) can be told apart,
  whether 1/24 note at the marker is the right length. Not tried in the live app.

## 2026-12-22 · CD.1 👁 Circuit view: drop a block onto another block or a cable to change the order
- Drag a block onto another one: its left half lights up (it goes before it) or its right half (after it). Onto a cable, or
  close to a single one: that cable lights up and the block goes into it. Nothing lit: the drag only moves the block.
- The place it left closes, the row makes room, one undo takes both back. Works inside groups, in and out of them, onto
  another track, and for several selected blocks at once. Onto a track's mixer: last in the chain.
- Ctrl+drag only moves. Shift+drag takes the pressed block alone. Esc puts it back.
- Tab and Ctrl+V follow the same rules where the block lands. Ctrl+D goes right after the original when that has one
  output cable, else beside it, unwired.
- Never wired by a drop: blocks without a main input and output (an LFO), and an oscillator near an effects cable (put it
  straight onto the cable if you want that).
- Check: whether tidying up rewires blocks you only wanted to move (the reach is 10 px: `kNearPx`), and whether the
  highlight is strong enough. Not tried in the live app.

## 2026-12-22 · VS.3 👁 The Visualizer: highlight a place and read who is in it; the stereo image is accurate, and set by you
- Highlight: draw a loop around something in either picture, or Shift+drag a box. A card beside it lists the tracks in it,
  loudest first, with their share and how many dB below the loudest each one is. Drag the highlight to move it; Esc or a
  click takes it away. With a time highlighted in the spectrogram the stopped stereo image shows that stretch.
- Fixed: a mono sound after a wide one was drawn wide for a third of a second and more, whatever the pause (the same for left
  and right). Now a sound is where it is and as wide as it is from its first moment on. Quiet mono sounds beside a loud wide
  one are no longer drawn half as wide. The Stereo Image device had the same fault and has the same fix. Widths printed before
  this keep their old values until that part is played again.
- "Response", at the bottom right of the stereo image (or a right click on it): attack, release, width smoothing, the range of
  levels, contrast (loud brighter and quiet fainter at once), hold position. The card stays open while you work; drag it by
  its free ground. Kept for you, not in the project. New start values: -82 to -18 dB, contrast 60 %.
- Pictures: `visualizer_contrast_*.png` (test case "visualizer contrast pictures"). Check on a real mix: contrast and range;
  whether reverbs and other wide noise move too nervously now (Width smoothing calms them). Not tried in the live app.
- While pqdaw is minimised the Visualizer goes on printing what plays, but draws nothing.
- The Stereo Spectrogram device's ribbon had the same fault (a width of 0.8 and a wrong side for a second) and has the same fix.

## 2026-12-22 · VS.4 👁 Draw EQ lines into the Visualizer
- "EQ Line" in the new row under the track names: click into the spectrogram and a cut (or Boost) runs over the whole song at
  that frequency. Drag a line to move it, wheel over it for its width, right click or Delete takes it away, Strength and Width
  in the row change the selected one. The picture shows it at once, without playing.
- It is an ordinary EQ at the end of the chain of what is shown: everything = the master, a split group = that group, one soloed
  track = that track. An EQ that is there already is used; the box in the row says which one, and offers the others and a new one.
  The EQ buttons in the highlight's card show that track alone with the tool in hand.
- "≈" in the box: something after the EQ reacts to level (a compressor, a limiter), so the picture is an estimate until played.
- With several tracks shown that have no chain of their own together, the tool is off and says why.
- Check: whether the lines are easy to hit and to read over a dense mix, and whether New EQ on the master is what you expect when
  everything is shown. Heard about 50 ms after the click, a dragged line at once. Not tried in the live app.

## 2026-12-22 · BR23.A / GR.15 👁 Six tickets and the groove window's automation switch
- Ctrl+E cuts a clip at the place you clicked, also in groove mode and automation mode (17-08-03).
- Circuit: a drag on the empty background inside any open group draws a selection box over that group's blocks; the header
  moves the group (17-17-46).
- The tuning menu starts on 12edo, on the line between 5L 7s and 7L 5s; the project's tuning is not touched (17-19-12).
- A click on a MIDI clip opens the editor around the clicked place, at most four bars of a longer clip (17-23-18). Check
  whether four bars is the right zoom (`kFocusSpan`).
- Drag a track by its header, out of a group or into one (18-03-31). A line shows the place, the group it goes into is
  framed. Under a group's last track: the upper part of the lower half stays in the group, the lower part is outside.
- Alt+click and Alt+drag in a plugin's editor are the plugin's (19-53-01). Not tried with a real plugin.
- Groove window: Move Automation is off until you turn it on, also in songs saved before today.
- None of it was tried in the live app.

## 2026-12-22 · ZW.1, ZW.2 👁 Sample window: the clip panel, magnified under the clip
- Turn it on: Preferences > Display > Windows > Sample Editor: Zoom (Docked is the default and changes nothing).
- Click an audio clip: its panel opens in a window under it, joined to the clip's corners; × closes it, the next press on a
  clip opens it again. It never covers what is highlighted: below, else above, else beside; no room: the panel is docked
  for that selection. It hides while you drag a clip.
- Drag over a part of a clip: the window shows that part, the rest is dimmed; edits are the whole clip's.
- Several clips: no waveform. A knob moves each clip from its own value; dragged to its end, typed or reset, all get the
  same one. Different values show as a range. One undo step per change.
- Pictures: tests/views/golden/sample-window.png, -part, -several. Not tried in the live app.
- Check: does the place feel the same from click to click; are the tinted faces too much over neighbouring clips; is the
  window too large on your screen (it keeps the size you give it).

## 2026-12-23 · VS.5 👁 Paint the EQ into the Visualizer
- "EQ Brush" beside "EQ Line": paint into the spectrogram and the sound there gets quieter (or louder, Boost), only where and
  when you painted. The wheel makes the brush larger, Alt+drag larger and softer; going over a place twice does nothing more.
- Ctrl+click selects a stroke, Ctrl+drag moves it (Shift: along one axis), Strength and Cut | Boost change it, Delete or a
  right click removes it. One undo step per stroke, Esc drops the one under your hand.
- The picture follows while you paint; the sound follows when you let go. A long scribble takes a moment: its tint breathes until
  it is heard. Whatever you do next (save, export, quit, any command) waits for it, so nothing painted is lost.
- It is automation of bands of the ordinary EQ of what is shown (the same one the lines use), up to 32 bands at one moment.
- Check: whether strokes are where you painted them on a real mix, whether the lines along finished strokes say enough, and the
  brush's first strength (30 %). Fast scribbles can sound uneven at single spots. Not tried in the live app.

## 2026-12-22 · VS.10 👁 The spectrogram turns: Flat | 3D | Front
- Three buttons at the right of the tools (in a narrow window: beside the names). Flat is the spectrogram as it was. 3D is the same
  picture as a landscape: louder is higher, the front edge is what sounds now, older sound runs back and fades. Front is
  the spectrum of now with the EQ over it. The window remembers which one.
- Drag in 3D to turn it; let go near Flat or Front and it goes there. Shift+drag moves it, Alt+wheel comes closer, Ctrl+wheel
  shows more or less time. In Flat, with Find in hand, Alt+drag turns it too.
- The EQ of what is shown (the master's with everything shown) stands in the front edge: drag a band, wheel for Q, double-click
  for a new one, right-click for more. Its cuts are valleys and its boosts ridges, at once.
- Dynamic bands (with VS.11): the front edge is pushed down under a sheet in the band's colour, stronger the more it takes away;
  the dents run back into the landscape.
- Stopped: it shows the place at the start marker. A highlight is lit, the rest goes dark.
- Pictures: `visualizer_turn_*.png` (test case "visualizer turn pictures"). Check on a real mix: whether 3D is calm enough while
  playing, whether Front with many tracks can be read. Not tried in the live app.

## 2026-12-23 · AF.3 👁 Heavy tracks flatten themselves (off until you switch it on)
- Preferences > Audio has a new section, CPU: "Flatten heavy tracks in the background" (off), what counts as heavy (one track 2 %,
  the whole song 40 %), how much disk it may use (2 GB, for all songs together), how much is used, Clear. The window is a
  little taller for it.
- Switched on: a track you leave alone plays a recording of itself. Muted: after 20 s from 0.5 %. Otherwise after 2 min from
  2 %. When the CPU meter would go over 40 %, the heaviest go after 15 s until about 30 % is left.
- Selecting the track or changing anything on it makes it live again. Nothing shows that it sleeps, except the CPU meter's info
  text: what it would read with every track live.
- Look at: whether you ever hear or see the change, and whether the wording in Preferences is clear. Not tried in the live app.

## 2026-12-23 · VS.11 👁 EQ bands that answer to the sound
- On an EQ: every Bell and shelf has a small **Dyn** switch (right-click → Dynamic too). On, the band gets Threshold, Ratio, Attack, Release
  and a Sidechain, and its Gain is the most it does. The faint curve is that most, the strong one what it does now ("now −3.1 dB"). A dynamic
  shelf has one stage: switching Dyn on sets it to ×1 (undo brings the old number back), and the box, the menu and Alt + wheel say why it can't go higher.
- In the Visualizer, with EQ Line or EQ Brush in hand: **Static | Dynamic** for the next one and for the selected one. A dynamic line or stroke
  sets its Threshold from the sound under it: about half of its Gain at the loud moments, little in between. On a held pad or noise, which has no
  loud moments, it does about 2 dB all the time. Threshold and "Listens To" (another track) are in the strip while Dynamic is chosen.
- What a dynamic band will do is not predicted: play it, then the picture is right. On the master (everything shown) the flat picture never
  shows it, because tracks are printed before the master's EQ; 3D and Front do.
- The EQ's own display has a button that opens the Visualizer on its track with that EQ in hand.
- On a lane cable of mono lanes such an EQ works lane by lane, each by its own level. An EQ made before this change has no Dyn chip in its strip
  until a band is added or removed; the band's menu has Dynamic.
- Pictures: `visualizer_dynamic_{3,9}_{3d,front}.png` (test case "VS.11 3D view pictures"); goldens `eq-dynamic`, `eq-band-dynamic`. Listen for: is a new
  dynamic line's effect about right without touching anything, are 10 ms / 100 ms good starts. Not tried in the live app, not heard.

## 2026-12-23 · VS.12 👁 The Visualizer shows the sum, and the sound behind the effects
- Two new buttons left of Stereo Image | Spectrogram (in a narrow window: under them). Off, everything is as it was.
- **Summed**: all tracks as the one sound they are together, as loud as it really is, for Flat, 3D and Front. Two tracks that cancel
  each other show nothing, partials 2 Hz apart pulse. The colour is a blend by how much each track puts in; one that dominates
  keeps its own. With tracks picked that are no whole group the button is off and says why.
- **After**: the sound behind the effects and the fader of the group (of the master at the top level). With it the names have one more,
  **Added**, in grey: what the effects put in themselves (reverb, echoes, saturation). Click it to see it alone: it is quiet, so alone
  it is shown louder, and a line at the top left says by how much ("Added, shown +21 dB"); the dB at the pointer stay the real ones.
  Of a slow compressor or a low-pass it says "Nothing added", of an EQ of some 6 dB only with a whole song in view. Zoomed in, or on a
  single instrument, such an EQ leaves some faint sound in it that nothing added, and so do a fast compressor and a limiter. Under
  long held notes most of a reverb is missing from it, and so are three quarters of a saturation (also of one behind a low-pass).
  "≈ After" without Summed is an estimate of each track by itself; with Summed it is the real sound.
- Grey in Summed is sound that none of the shown tracks explains ("Other sound" at the pointer): a track you did not pick, or one that
  you changed since it was played.
- Change an EQ on a track: the sum's older parts turn dull until they are played again, but only where the change is heard, and undo
  makes them right again at once.
- **Ø** (beside Summed, while that is on): hatches where tracks cancel each other out. A fader, an EQ, a compressor or a mute is never
  hatched.
- Remembered with the window. The sum is recorded while the window is open, also with Summed off: press it after playing and it is there. A
  group's is recorded while its tracks are the ones shown; what comes behind the effects only while After is on. While something is soloed, the sum is not recorded, and what was recorded before stays.
- Pictures: `visualizer_sum_*.png` (test case "visualizer sum pictures"). Check on a real mix: whether the blend can be read where many
  tracks overlap, whether Added is quiet enough, whether you want After to come with Summed. Not tried in the live app.

## 2026-12-23 · VS.13 👁 Paint on the landscape, and see where the EQ acts (Marks)
- EQ Line and EQ Brush now work in 3D: the ring lies on the land under the pointer, and the land sinks or rises while you paint.
  The words at the pointer say which frequency, note and beat it is.
- A stroke starts where you see the pointer on the land. From there it moves on a level plane at that height, so a straight drag
  is a straight stroke and never jumps behind a ridge. Over a valley the ring is then below the pointer; a thin line joins them.
- While you paint, the landscape stands still even if the song plays. Let go, and it glides to where the song is.
- With one of them in hand the left button paints and **the right button turns**. A right click without moving still takes a
  stroke or line away, the middle button moves the view, and dragging beside the land with the left button turns it too.
- From the front there is no time to see: EQ Line works, EQ Brush is off and says why. It is back in hand in 3D and in Flat.
- New switch Marks, left of Flat | 3D | Front: every stroke, and every line of the EQ named beside the tools, leaves a tint and a
  thin outline where it acts, blue for a cut, amber for a boost. The outline is where it does half of its dB. In 3D the outline
  lies on the land, with a dark edge so that it shows on a track of the same colour, and the land there has the colour too. Off,
  the picture is exactly as it was before. The window remembers it.
- Dynamic lines and strokes (VS.11): their mark is hollow and fills up from its middle, as far as the band worked at that moment, to
  the dashed outline when it did all of its strength. Also in Flat, and also for the master, whose past Flat shows nowhere else.
- With Summed and After: a stroke goes to the EQ named beside the tools, is heard in the picture once, and its mark lies where it acts.
- The rows at the top are settled: Marks, Flat, 3D and Front stand at the right of the tools, everything about the sound above them.
  From 640 px on the tools' controls have their names and the Strength slider, in a row of their own; from about
  1170 px on beside the tools (Threshold from about 1390 px). Below 640 px they are bare numbers. No button moves when a tool or Dynamic is picked; the picture moves down by a row.
- Pictures: `visualizer_land_*.png`, `visualizer_marks_dynamic_*.png`, `visualizer_widths_*.png` (test cases "visualizer land pictures…").
- Check: whether the pointer above its ring feels right over valleys, whether painting far back in 3D is precise enough (Flat is
  for precision), whether the marks are too strong or too weak over a full mix, and whether right = turn sits well in the hand.
  Not tried in the live app.

## TB.5 / TB.6 · Project tabs · 2026-12-23 · tests/views/golden/project-tabs.png
- The open projects are tabs right of Help. Click shows one (playback stops), the cross or a middle click closes, "+" is a new
  project. A dot marks unsaved changes; it turns into the cross under the pointer. The tooltip is the project's folder.
- File > Open and New use a new tab (an untouched untitled project is replaced). Ctrl+Tab / Ctrl+Shift+Tab go through them,
  Ctrl+F4 closes the one shown. Moving the keyboard focus was on Ctrl+Tab and is on F6 / Shift+F6 now.
- A project's folder or its project.pqd dropped on the window opens it, except on the browser, where a folder becomes a place.
- With more than fit: the tabs shrink, then the wheel moves them and the arrow lists all.
- Devices, racks and blocks copied in one project paste into another with their samples and recordings; clips and notes
  too (TB.10 below). After a crash Recover All opens every project that was open.
- Check: a switch on your ASIO device (listen for a click or a gap when the engine changes), a project with plugin windows open
  in two tabs, and whether the strip is quiet enough beside the menus. Not tried on real audio hardware.

## VS.22 · The 3D view stands upright, simple mouse controls (your report of 2026-12-23 11:59)
- Look: Visualizer, 3D. Peaks, the front wall and the edges are upright at every angle, in a wide and in a tall window. The way from Flat
  to 3D and to Front and back.
- Try, in Flat, 3D and Front, also with EQ Line or EQ Brush in hand: right drag turns, middle drag moves, the wheel zooms towards the
  pointer (in Flat it scrolls as before), a double-click of the middle button or 3D once more gives the opening view.
- Find: drag with the left button on the land, that is the highlight now.
- Tell me: is 0.3 degrees per pixel right, or too fast or slow? In a low, wide window the land gets small when it is seen steeply from
  above (all of it stays in the window): all right, or rather larger and cut off?

## 2026-12-23 · VS.20b, VS.24 👁 Copies of a painted EQ, strokes that stay on, the 3D mouse
- Paint on an EQ, then Ctrl+C / Ctrl+V or Ctrl+D it: the copy has the strokes. Load a preset: the painted bands stay as they are.
- In the EQ's panel painted bands look different from yours; turning one's Frequency, Gain or Q turns its strokes.
- Paint a few strokes of different sizes: "its automation is off" must not come up any more.
- 3D: move the land aside, then resize the window: it stays in sight. In Front, zoomed in, a right drag that begins above the land doesn't throw it away. Press Flat and touch the wheel: it arrives. In Flat with EQ Line, scrolling doesn't change a line that comes by.

## VS.21 · Long songs stay known, and the stopped stereo image counts the EQ
- Look: Visualizer, Stereo Image, playback stopped. A cut or boost shows in it at once, as in the spectrogram and on the highlight's
  card. While it plays nothing is new there: it shows the tracks before the EQs of the group and the master, so with an EQ on one of
  these, or with After on, it still changes when you press Play or Stop.
- A long song with many tracks: after minutes of playing the first bars are still there. Close up they are coarser (steps of up to a
  third of a beat) until they are played again; the whole song looks as before.
- Only beyond that are bars forgotten. The card and the picture then say so ("the memory was full, play it again") and no longer claim
  "not played yet".
- Tell me: whether the coarse steps in old bars bother you when you zoom in.

## DC.1 · Dictation in the bug report · 2026-12-23
- F12, then Dictate over the description (or Ctrl+D): red while it listens, with the level beside it. Speak; whenever you pause,
  what you said is written at the caret. Click again to stop; Submit waits for the last words.
- DC.2: pause in the middle of a sentence and go on within 4 s: the sentence is written anew as a whole, in the place of its first
  half (so words can still change shortly after they appear). Words you have corrected by hand stay; only the rest is added.
- English. It runs on this computer (Whisper small, 190 MB in %LOCALAPPDATA%\pqdaw\models); nothing is sent or kept.
- It listens to Windows' default input, not to the DAW's audio device. Music from speakers is heard too: use headphones or stop it.
- Check: your own voice (it was only tried with synthetic voices), names of modules it gets wrong, and whether 0.7 s is the right
  pause.

## TB.10 · Clips, notes and grooves between open projects · 2026-12-23
- Ctrl+C on clips in one tab, Ctrl+V on a track in another: they bring their sample and sound in the tuning they had. If that
  project has no such tuning, it is added under its name; the status line says what was added. One undo takes it all back.
- The file of a sample is used where it lies, not copied into the project folder.
- Notes of the clip view paste into any project's clip; there they follow the tuning of the clip they land in.
- Grooves (G, then Ctrl+C) and groove blocks (Ctrl+C / Ctrl+V) as well.
- Clips go onto tracks of their kind only, from the clicked track down: a clip that finds none is left out and counted.
- Automation of the track a clip lay on does not come along to another project.

## VS.17 · Marks that leave a track its colour, and three looks for them
- Look: Visualizer with EQ lines and brush strokes, Marks on. Under a cut the sound gets darker, under a boost brighter; blue and amber
  are only a tint, stronger in Flat than in 3D. A yellow track under a cut should still be yellow.
- The arrow beside Marks opens the looks: Cloud, Outline (a tint and a line around each) and Contours (lines of equal gain, as on a map;
  in 3D they are the cloud). Off is there too, and the look you chose comes back when Marks is switched on again.
- A dynamic stroke that has not acted yet shows wide stripes with some colour between them.
- Tell me: whether a stroke of 0.5 to 1 dB is seen well enough in Flat, and which look you leave on.

## VS.23 · The 3D view never pauses
- Try, while the song plays, in 3D: hold the brush still on the land. The land runs on under it, and the stroke gets as long as you hold.
  In Flat the page isn't turned under a brush: near its right end the picture begins to run instead, and is a page again when you let go.
- Where a loop jumps back under the brush, the stroke ends and goes on at the new place; nothing is painted between the two.
- Tell me: whether painting on a moving land feels right, or whether you miss that it stood still.

## 2026-12-23 · VS.19 👁 Solo in the highlight's card
- Draw a highlight in the Visualizer: every track in its card has an S. Click: that one alone; the next one: that one instead; Ctrl: together;
  the lit one: off. Group rows have it too; "others" and Added have none.
- It is a way of listening and no edit: nothing to undo, nothing unsaved, and an export or a freeze meanwhile is the whole song. Your own solos
  come back when the highlight goes (Esc, a click beside it), when the window closes, and when the last track you listen to is deleted.
- The mixer and the track headers show what is heard now. Full blue S: soloed in the project, as ever. Only an outline: soloed in the card,
  just to listen. Dimmed blue without an outline: your own solo, which waits. Pressing an outlined S puts that one out; any other S is a solo of
  yours and ends the listening, as undoing one does.
- "Show only soloed" below the rows: off, only the sound changes; on, the pictures and names follow and come back at the end. It is remembered.
- Check: whether the outline is told from the full S at a glance in the header, the mixer and the circuit's mixer; and by ear, whether going from S
  to S is as smooth as in the mixer (on the bench it is the same samples). Not tried in the live app.
- Pictures: `build/drafts/solo2/pictures/headers.png`, `mixer.png` in the worktree pqdaw-vs (Drums and Pad listened to; Lead, the user's own solo, waits).

## VS.23 · Ahead: the 3D view shows what comes too
- Look: Visualizer, 3D, the button Ahead at the top right of the picture (off at first). While the song plays, what comes next lies in
  front of now, lower and darker, and runs towards it. In a loop its beginning follows its end; nothing jumps there any more, with Ahead
  or without.
- Paint on what comes: it is seen at once and heard when the song gets there. A brush goes on over the loop's end; an EQ line stays on
  the side where you began.
- A highlight can be drawn there too, also over the loop's end: it is lit on every round, and in Flat it is two parts.
- Where nothing was played yet the floor stays empty.
- Tell me: whether you leave Ahead on, and whether what comes is bright enough to paint on.

## VS.25 · EQ Plane: the EQ as a pane of glass over the 3D land
- Look: 3D, the button EQ Plane beside Flat (on at first). A boost is a hill, a cut a dent, over the sound it acts on; the ribs stand on
  the bars. The front edge is the EQ's curve: drag its nodes up there, double-click for a new band.
- Its full height is 6, 12 or 24 dB, whichever holds what is there; the range is written beside the front edge.
- It is the plane of the one EQ that is named beside the tools, not of all of them, and it is away while that EQ does nothing. An EQ in
  L/R or M/S has none.
- Tell me: whether the land is still seen well enough under it, and whether it should be on at first.

## VS.28 · Turning the 3D land is only a turn
- Look: 3D, drag with the right button. The land keeps its size, its proportions and its middle; only the angle changes. Zoomed in or
  panned, it turns about the middle of what you see, no longer about the place under the pointer.
- So it is no longer made to fit: from high up it can be taller than a low window. The wheel makes it smaller.
- Only in the last degrees before Flat and Front does it take on their proportions.
- Tell me: whether it now feels like a turn and nothing else, and whether you miss turning about the pointer.

## VS.29 · The EQ panel moves with what was painted
- Look: paint something in the Visualizer, open that EQ in the Device view and play. The painted bands' nodes, the curve and the numbers
  move with the song, as other automated controls do. Where a stroke does nothing its node lies faint on the 0 dB line.
- Dragging such a node still changes all of its strokes together, by the same factor.
- Tell me: whether many moving nodes at once are helpful or too restless.

## VS.33 · Follow: the Visualizer shows what is selected in the arrangement
- Look: the button Follow, left of the names (on at first). Select a track and it is shown alone, a group and its tracks are shown one by
  one, several tracks and they are shown together, the master track or nothing and everything is shown.
- The names in the Visualizer select in the arrangement too; Esc goes up by one. It never changes under a stroke you are painting.
- Off: what is shown stays, and the names only pick what is seen in there, as before.
- Tell me: whether it should be on at first, and whether a click on a name should really change the selection in the arrangement.

## VS.31 · 3D in a loop shows what was heard, once
- Look: 3D, a loop playing. Behind now lies only this pass; right after the jump, the end of the last pass. Older passes are gone. Behind
  the loop's beginning the floor is empty.
- A clip that you move or switch off still shows at its old place in Flat, with Ahead on and when stopped, until that place is played
  again; that comes next.
- With Ahead on, what comes lies before now, as in VS.23.
- Tell me: whether something old still stays in the picture, best with an F12 report right when you see it.


## 2026-12-23 · ZW.4, ZW.5 · the clip editors' window 👁
- The piano roll's window (Clip Editor: Floating) is joined to its clip by the same lens as the sample window; the cable is only left for a clip
  that is out of view. The two windows are one place: open a sample while the notes are open (or the other way round) and it takes over right there.
- Drag the window anywhere, over the sample too: it stays there and opens there from then on, for both. Double-click its title: by the clip again.
- Highlight several clips of one track: they are shown side by side. Click one: it alone is edited (and selected). All, at the right of the ruler, or
  the name again: every one. Double-click a name: that clip by itself. Clips on several tracks: the settings alone, applied to all.
- In the sample: a click puts the marker there (Space plays from it, Ctrl+E cuts there and both pieces stay in view), a drag selects time, the
  middle button scrolls, the wheel zooms.
- Warp: with Warp on, a pale marker shows over a transient in the strip above the sample; drag it to warp. Double-click the BPM to type it.
- Clip edges in the arrangement can be grabbed from further away.
- Check: whether the edge grip is now wide enough or gets in the way of moving short clips; whether the change from clip to clip feels continuous.
- Pictures: `tests/views/golden/clip-window.png`, `sample-window-group.png`. Not tried in the live app.
## 2026-12-23 · CV.2 👁 The circuit shows only the tracks you selected
- Click a track in the arrangement with the circuit open: only that track is there. Ctrl+click more tracks: they are all there, with the cables
  between them, so a sidechain is dragged from one to the other. In place (without the window) it is what was selected when the circuit opened.
- My choices, say if one is wrong:
  - Nothing selected: the whole project.
  - A selected group: its own strip, and its members folded under it. A member selected alone: only the member.
  - A cable to a track that is not shown is not drawn. The title strip says so: "cabled with Drums, Bass (not shown)"; a right-click there has
    "Show Drums, Bass Too".
  - A right-click also has "Show All Tracks": the whole project whatever is selected, until you switch it off or close the app.
  - Clicking blocks or clips inside the circuit never changes which tracks it shows.
- The sum node of a group sits at the start of its strip, right after the input (your ticket of 18:52).
- Tell me: whether several tracks at once are big enough to cable in, and whether a group's members should be there open instead of folded.

## VS.34 · A small mixer along the bottom of the Visualizer
- Look: the names have left the top. Along the bottom each track or group that is shown has its name with volume, meter, pan, on / off
  and solo under it; at the left the group they are in, at the right the master. More than fit scroll (Shift + wheel, or the wheel over
  the names).
- They are the mixer's own controls: same undo, same automation, same MIDI mappings. In a low window they take one line.
- Volume, pan and on / off do not change what is shown; a click on a name does, and so does S: what is soloed is what you see, inside an
  opened group too (the other strips stay, dimmed). The button Mixer leaves the names alone.
- The tracks have their own colours in the pictures now, as in the arrangement; only nearly equal ones are moved apart.
- Known: over a blue track a cut is seen less than over others, and under strong marks a beige track can look like a grey or a gold one.
- Not yet: a volume change does not show in what is already printed until it is played again.
- Tell me: whether the strips are large enough to work with, and what you miss from the mixer.

## VS.32 · Ctrl+Z in the Visualizer takes back what you did to the view
- With the Visualizer in hand (click or drag in it once) Ctrl+Z takes back the last thing you did there, whatever it was: a turn, a
  move, a zoom, Flat | 3D | Front, a highlight, a switch, a stroke or a line, in the order you did them. Ctrl+Y brings it back.
- A click on a name is one step too: what is shown goes back, and with Follow on the selection in the arrangement with it. Selecting in the
  arrangement itself is none, as before.
- The camera glides back; press Ctrl+Z again on the way and it goes on from there. The status line says "Undo Turn View", and so does
  the Edit menu.
- None of it is an edit: the project is not unsaved after a turn, and what could be redone still can.
- With the arrangement or another view in hand Ctrl+Z is the project's alone, as before.
- Not a step: the solo in the highlight's card, the tools and their settings, the page that follows the playhead.
- Tell me: whether the glide back (a third of a second) is right, and whether the wheel alone, without a click in the window first,
  should count as having it in hand. Not tried in the live app.

## VS.35 · A low-pass and a high-pass from the spectrogram's edges
- With any tool in hand: drag in from the top edge of the picture for a low-pass, from the bottom edge for a high-pass. A click there brings one in at
  12 kHz or 40 Hz. It goes into the EQ that the box beside the tools names; there is one of each, the next drag takes the same one.
- Its line can be dragged with every tool (Shift: finer), the wheel over it changes the slope in steps of 12 dB per octave, a right click or Delete
  takes it away, and so does pushing it back out at its edge. One drag is one undo step.
- Where the picture has no EQ of its own (a mix of some tracks, an EQ on left and right apart) there is no handle; the status line says why.
- The line of a filter that is there is now also seen, thin, with Find or the brush in hand.
- In 3D and from the front they are pulled in from the two ends of the EQ plane's front edge; back at the end they are gone. The plane goes down
  to its lower limit for them and no further. In 3D with Find or EQ Line in hand; with EQ Brush a click there paints on the land behind.
- Tell me: whether the 8 pixels at the edge get in the way of a loop you want to begin there, and whether the thin lines disturb with Find. Not tried in the live app.

## 2026-12-23 · ZW.6 👁 The clip editors' window stays up; Ctrl+Alt+E opens and closes it
- Open, the sample window is there all the time: while you highlight, drag, click empty space or select something else. It changes to the
  new sample when you let the button go. Nothing audio selected: it keeps the last sample.
- Ctrl+Alt+E (View > Clip Editor Window) or × closes it, and it stays closed whatever you click, also after a restart. Ctrl+Alt+E
  again, or a double-click on a clip, opens it. The floating piano roll's window has the same key and the same rule.
- New: × used to last only until the next click on a clip.
- A window you never dragged anywhere still steps aside when it would cover what you highlighted, after you let go.
- Picture: `tests/views/golden/sample-window-empty.png`. Not tried in the live app.

## VS.37 · Marks off hides the EQ lines; Lines
- **Marks** off: only the EQ line or stroke you point at, have selected or are dragging is drawn, in Flat, 3D and Front. (Before, the EQ tools drew a
  line along every one however the marks were set.) The last EQ Line you drew stays selected: Esc lets go of it.
- In the menu beside Marks: **Lines**, a line along the middle of each, with Cloud, Outline and Contours alike. Off at first, remembered, Ctrl+Z takes it back.
- Try: is Contours without lines enough to see where a stroke runs; is anything hard to find again with Marks off.

## VS.38 · Flat and 3D turn into each other without a dark moment
- Your ticket of 21:02: nothing goes dark on the way any more, by the buttons or dragged by hand, forwards and backwards. The song around the
  playhead stays seen and only moves; what the two views do not share (in a loop: what comes after its end in Flat, the next round in 3D)
  fades from one into the other. Where Flat is scrolled far away from the playhead the whole picture does.
- Let go of half way, the nearer of the two stays, and the tools act on what you see there.
- Found on the way and fixed: in 3D a loop longer than about the view had wrong colours and dark patches from its second round on.
- Tell me: whether half a second for the whole way is right. Not tried in the live app.

## HK.1, BR25.B, BR25.C · Window keys, tracks, Groove
- **Windows** open on Shift + a letter of the left hand; F1 (or Help > Hotkeys) shows all of them. The lines between a clip and its window are fainter,
  and there are four now: the fourth can run across the clip itself. Tell me if that disturbs.
- **Tracks**: a selected track has a frame and a tint, in the arrangement and the mixer. Shift+click selects the range, Ctrl+click one more. Ctrl+D, C, X, V
  and Delete work on clicked tracks. Ctrl+Shift+X is Delete Time. New tracks, groups and bounces get a colour unlike their neighbours.
- **Groove**: the window says how many notes it moves and by how much, and a bounce made before can be moved with one click. A bounce made under a groove
  since 22 December already has the groove in its sound and now swings twice: take the groove off it, or bounce it again.
- Try: is the frame enough on a track in the frame's own colour; does the Groove window's line say what you hear.

## BR25.A 👁 Mono lanes into stereo devices
- Three mono delays into a Stereo Imager play now, and so do lanes into any other device, plugin, Send or mixer that takes a stereo
  signal. No red cable; it sounds as with a Merge on it: lane 1 left, lane 2 in the middle, lane 3 right.
- Try: your circuit of the ticket, then the lanes straight into the track's Out. Is the level what you expect after the three delays?
- Still red: a Merge, Unpack or Matrix set to another number of lanes, two cables with different numbers of lanes at one block.
- Lanes on a knob of such a device (a Spread on a Utility's Gain, on an Imager's Wide) make it run once per lane, up to 8, each lane with its own left and
  right. They come out as stereo lanes; into the track's Out three equal ones are 4.8 dB louder than one, as with a Merge.
- A Merge, an Unpack or a Matrix you have not set takes the number of lanes of the cable you plug in.
- Tell me: with mono lanes going in as well, lane 1 goes through the first knob value and is heard in the middle, not on the left. Is that what you expect?
- Not tried in the live app.

## 2026-12-23 · VS.16 👁 The EQ Brush builds up
- Its strength is now **Per pass** (1 dB at first, 0.1 to 24, remembered): what going over a place once gives, however fast or slow, a click too. To
  and fro in one stroke adds each time; holding still adds nothing. Paint there again later and it adds to what is there: one stroke, in the same
  bands, as if it had been painted at once. Cut over a boost takes it back; where nothing is left the stroke and its band are gone.
- While you paint, a small box beside the brush says how much is painted under the pointer now ("−2.5 dB"; a dynamic stroke: "up to −2.5 dB") and
  goes up with every pass, in Flat and in 3D. Without the button down it says so beside the names ("−2.5 dB painted").
- In 3D, while a loop goes round: where the brush lies over the seam it paints the loop's end and its beginning, each place once for each pass.
- All strokes of an EQ together boost at most 24 dB at any place and cut at most 36, Static and Dynamic (at the most it does) counted together.
  Painting on adds nothing then; a stroke moved onto others becomes weaker there (the status line says so, Ctrl+Z gives it back); the Strength of
  a selected one stops where there is no more room. A stroke that was turned up by hand stays as it is, and the EQ's other bands do not count.
- With a stroke selected (Ctrl + click) the strip says **Strength** again: all of that stroke, as before.
- A stroke is not added to when it is of the other kind (Static | Dynamic) or was changed by hand (another type or slope, a sidechain, a Ratio,
  Attack or Release of its own, a knob, a point of its lanes): the new one lies on top, and what was set by hand stays as it is. Strokes painted
  before this version count as changed by hand too. A dynamic stroke keeps the Threshold of its first pass.
- A copy of a painted EQ (Duplicate, copy and paste) can be painted on too: it adds to the copy's strokes.
- Try: is 1 dB a good first step, does the slider (most of its way for small steps) feel right, does a hand that trembles stay clean. Not tried in the
  live app, not heard.

## VS.34 · Volume and mute are seen in the Visualizer at once, for the whole song
- Turn a track's fader, in the small mixer or anywhere else: its picture gets darker or brighter at once, everywhere it was printed, and it is
  exact, also behind a compressor or a limiter. Nothing is marked as outdated by it any more. Mute takes the track out of the picture, unmute brings it back.
- What was printed muted, or more than 28 dB quieter than now, cannot be told: only that stays marked until it is played again.
- A group's fader and mute dim its tracks in the picture, too: every track is shown as loud as it leaves the groups it is in. The master's fader does
  not: it is for listening. It is seen in Summed + After. The highlight's dB go with the picture.
- What hears the track (its group's own sound, the master's: Summed) is estimated at once from the tracks, as with an EQ, and stays marked until it is played.
- Pan, and a volume that is automated, still have to be played again: those come next.
- Tell me: whether a group's fader should dim its tracks (one line to turn round), and whether the master's should count as well. Not tried in the live app.

## VS.43, VS.44 👁 Tilt; many boosts on one place in 3D
- **Tilt**, beside Ahead in 3D and Front: how much the highs are lifted. It starts at 1.5 dB per octave (it was 4.5, fixed), so the highs are clearly
  lower than before; 0 is the plain spectrum, as Live shows it. Range -3 to 6, remembered, Ctrl+Z takes it back. Flat and the colours stay as they were.
- Sounds of the same level now stand equally high at every frequency (narrow peaks were cut off, the lows were drawn too low). Front has dB lines for
  the sound at the left.
- Many boosts on top of each other no longer end in a flat table top: beyond 24 dB the EQ's plane goes on rising, closer together, with marks at +48
  and +96. From the front the axis gets wider when a sum needs it.
- Tell me: whether 1.5 is right for you. Not tried in the live app.

## VS.18 👁 The words of the Visualizer; cut a sound where you point at it
- Right click on a sound with nothing in hand (Flat, 3D, the front edge), or the EQ button on the highlight's card: **Cut here, whole song**, **only this
  moment** or **when it gets loud**. It cuts 3 dB on the track you point at; again at the same place takes 3 dB more in the same band. Grey items say why.
- EQ Line in hand: you see the line before you click, and the box at the pointer says what a click does. Its Strength starts at 6 dB (it was 12).
- "Ø" is called **Cancelled**, "Marks" is **EQ Marks**, After says after what ("After Drums"), "All" is always the first name. In a narrow window the switches get
  shorter, and below 560 px they are behind one View button.
- Tell me: whether 3 dB is a good step. Not tried in the live app.

## BR25.D 👁 Audio clips: clicks, sliding the content, the waveform
- Quick clicks on a clip were counted as double clicks, which opened it and left the marker where it was. Every click places the marker now.
- **Ctrl+Shift-drag** on a clip slides its content under its edges, audio and MIDI, all selected clips together; with Alt too it is off the grid. The same in the
  sample window. Clips that are not warped slide too (in Live only warped ones do); audio stops where its file ends.
- The clip view and the sample window draw one waveform, without the darker core inside it.
- Not tried in the live app.

## AU.1224 👁 An icon on each track for its background render, and the audit's visible changes
- **Track icon** (arrangement and mixer; needs Preferences > Audio > Heavy Tracks > Flatten Heavy Tracks): dots = waiting its turn, ring = being rendered, bold
  snowflake = the render plays, faint snowflake = rendered but playing live now, "!" = failed. Hover it for the words, also for why a heavy track can't be flattened.
- Attack, Decay and Release go down to 0 ms on new devices; devices already in a project keep their old range.
- Shift in the middle of a drag goes on finely from where the value is. A bare number typed into a control takes the unit it shows.
- Discarded takes go to the Recycle Bin. "Don't save" and "Discard" are still the words to be careful with.
- Tell me: whether the faint snowflake is clear, and whether typing "5" on a 20 Hz to 20 kHz control should mean 5 kHz (now) or stop at 20 Hz.
- Not tried in the live app.

## BR26 · Bug reports that stay complete (2026-12-24)
- F12 on a song you never saved: beside Attach project is "Only <track>" (the track open in the circuit view, else the selected ones), and the size with the recordings.
- Open a report's folder with Ctrl+O: the recordings play, also after the song was closed with "Don't save".
- Tell me: whether "Only" should be on by default for songs with many recordings.
- Not tried in the live app.

## SD.1 · Drawing on F12 screenshots (2026-12-24)
- F12, then click the screenshot: it fills the window with a tool bar. P pen, A arrow, L line, B box, C circle, E eraser, 1 to 8 colours; Shift makes circles and squares even; Ctrl+Z / Ctrl+Y; Esc or Enter goes back to the report.
- Not tried in the live app.

## BR25.A3 👁 Displays inside a module that runs once per lane
- A Spectrum, Stereo Image or Phase Scope inside a module with lanes on a knob showed the lanes added up: at the module's input 9.5 dB too much
  with 3 lanes. It shows the input as it is now, and at the output what the mixer plays (3 equal lanes: 4.8 dB over one). The Stereo Imager's
  own two displays too: with 3 stereo lanes they read 4.8 dB lower than before.
- A display put on the first cable inside a Utility with lanes changed its sound (left and right mixed up) or stopped the track. It changes nothing now.
- Try: 3 lanes on a Utility's Gain, a Spectrum inside it at the input; compare it with a Spectrum before the Utility.
- As before: the gain reduction meters and small scopes show the first lane. Not tried in the live app.

## GZ.1 👁 The grid menu everywhere (2026-12-24)
- The grid was adaptive all along, but the control bar did not say so. It reads "1/16 Narrow" now while the step follows the zoom, and "1/16" alone while it is fixed.
- Try: click that readout, choose Adaptive Grid > Narrow, zoom. The same menu is under a right-click in the piano roll and the sample display (Grid).
- The density (or the fixed value) and the tuplet are there again at the next start; Snap is always on then.
- Fixed on the way: after Ctrl+1 to Ctrl+5 the readout kept the old step until the next zoom.
- Inside a groove section the grid is the groove's own divisions at every zoom, as before.
- Not tried in the live app.

## CX.1 · Ctrl+X in the circuit view (2026-12-24)
- Ctrl+X does what Delete does (the cable under the pointer, else the selected blocks, their neighbours joined) and keeps the blocks for Ctrl+V. Also "Cut" in a block's menu.
- An instrument cut or deleted and pasted back gets the notes again (it was silent), when nothing else on the track plays them.
- Not tried in the live app.

## 2026-12-24 · VS.26 👁 The playhead moves in every frame
- While it plays, the playhead and what follows it (the 3D view, paging, the position text, the automation values shown at it) move with every picture
  of the monitor, evenly. Before, about a third of the pictures at 144 Hz showed the same place twice.
- **To look at:** the arrangement zoomed in, the piano roll, the circuit's lanes, the Visualizer in Flat and in 3D; then a loop: the line must jump
  back exactly at its end, never past it; stop and start again; change the tempo while it plays.
- **To listen to:** live MIDI on your ASIO device, held chords and fast notes while you use the interface: they are placed by the same clock now. If
  notes ever come early or late in clumps after a click in the sound, please file it.
- The 3D view takes less CPU than before although it draws more: its EQ curve is worked out only when it changes.

## QZ.1 👁 Quantize a sample (2026-12-24)
- Right-click in the sample display (window or docked): "Quantize" (Ctrl+U) puts the nearest hit on every grid line; "Quantize Settings…" (Ctrl+Shift+U) has the grid (the current one, 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32) and the Amount, heard and seen before Apply.
- With a part of the clip highlighted, only that part. Several clips of a track: the pressed one, or every one with All.
- Try: a drum loop with quiet hats, 1/16 at 100 %, then 50 %. The hats should be on the lines, not late.
- Changed on the way: quiet hits over a kick's tail were detected up to 20 ms early; slices and Beats warping use the same positions. Warp markers already in a song stay where they are.
- Not tried in the live app, not heard.

## BIGSET-1 👁 Your big Ableton set, and DO.1 Stream Copy (2026-12-24)
- Open the set and press Ctrl+W: it took about 9 s here instead of more than 50, the second time at once.
- Import the .als again to hear the import fixes: plug-ins with their own settings, EQ Eight bands that work, the set's tuning. Tracks whose instrument we cannot import yet are silent and named in the report, not a sine.
- Stream Copy: Preferences (Ctrl+,) > Audio > Stream Copy > a second Windows device that is not your output, for instance "Voicemeeter VAIO3 Input"; in Discord share the pqdaw window with sound. Off by default. Not tried in Discord.

## VS.50 · Cut from the highlight's card: only in the section, or in the whole song
- Your ticket: over the end of the loop "only this moment" was grey, and "when it gets loud" always made a band for the whole song. Now the EQ button on the
  card offers **Cut in this section**, **Cut in this section when it gets loud**, **Cut in the whole song**, **Cut in the whole song when it gets loud**.
  In the section means every highlighted stretch, also both sides of the loop's end, with short ramps at the edges; the rest of the song stays as it was.
- The bars are the highlighted ones: "Bars 6.3.2 – 7.4.2 and 5.1.1 – 5.1.3" where it read "Bars 6.3.2 – 5.1.3".
- Again takes 3 dB more at the same place; change the highlight and it is a new cut. One Ctrl+Z takes back one cut, all stretches together.
- What only acts when it gets loud is seen in the picture once these bars were played again; the menu says so.
- Try: draw around a sound over the loop's end while it plays in 3D, EQ, Cut in this section; look at the EQ's Gain lane.
- Not tried in the live app.

## ZW.7, LK.1, SEL.1, GU3.1 · Four of the tickets of the morning of 12-24
- **Several clips in the sample window** are the timeline, larger: highlight a stretch with gaps; the playhead and the grid go on between the clips, and the clips can be moved, trimmed and copied there as on the track.
- **A selected track** has its tint and a narrow bar at the edge instead of the glowing frame: in the mixer, the track headers and the circuit.
- **Highlight from right to left**: the start marker goes to the left edge, whichever way the highlight was made.
- **A new groove** starts on a MOS whose large and small steps are the same length (7 steps: 4 large, 3 small), never on Even.
## PS.1 👁 Presets for modules (2026-12-24)
- The strip under a closed module (left of Mix) shows its preset, or a quiet "Presets". Click it: the built-in ones, then yours. Up / Down puts one in place while the song plays, Enter keeps it, Esc puts back what was there; one undo step, cables and automation stay. The same list: an opened module's title, a panel window's title bar, "Presets…" in a block's right-click menu (plug-ins too; there the arrows only move, Enter loads).
- A star after the name: something was changed since. "Save Preset…" asks for a name, and once more before it replaces one of yours.
- In the browser a module unfolds into its presets; its search (All, or a category of modules) and the Tab picker's find a preset by name.
- **To judge by ear:** the values were set by reading the modules, nobody has heard them. Compressor: Vocal Level, Drum Punch, Bus Hold, Parallel Squash. EQ: Low Cut, Less Mud, Air, Telephone. Saturator: Soft Warmth, Bass Edge, Crunch. Auto Filter: Slow Sweep, Eighth Pulse, Touch. Chorus: Gentle Width, Thick Ensemble, Slow Vibrato. Delay Tap: Slapback, Dotted Eighth, Quarter. They are one table in `src/document/src/module_presets.cpp`.
- Not tried in the live app.

## SV.1 👁 The Device view and the mixer view are switched off (2026-12-24)
- The status bar has only Clip. Shift+Tab, Shift+X and Ctrl+Alt+M do nothing now, and View has no "Arrangement / Mixer", "Clip / Device View" or
  "Cables". Volumes are in the track headers and under the Visualizer, devices in the circuit view (Ctrl+W).
- If your circuit was set to open "In device", it opens in its floating window. "In track" opens the selected track's instrument, or its first device
  with a circuit; on a return or the master it shows the project's circuit instead, and the same key closes it.
- Create > Insert Instrument Rack / Audio Effect Rack / Arpeggiator put it at the end of the selected track's chain.
- Only the Device view had these, so they are gone until it is back: a rack's chain list with its zones, a rack's Map mode for its macros and their
  variations, the arrow keys from device to device. What such a rack holds is in the circuit as blocks and cables (TASKS SV.2).
- Both come back with one word each in `src/views/include/pq/views/shelved.h`.
- Not tried in the live app.

## SV.1b 👁 The circuit's blocks have what the Device view's menu had (2026-12-24)
- Right-click a block: Rename (or select it and press Ctrl+R) types over its title; Enter or a click elsewhere takes the name, Esc leaves it. Groups too.
- Save Preset, Save as Default Preset, Hot-Swap Presets, as before: the browser opens for the preset's name, or with the presets to pick from. A group of
  your own has Save as Group Preset instead.
- A plugin's block: Parameters… lists all its parameters with a search; those you check show on the block. It is the only way to one the plugin's window
  does not show, or when it has no window. Configure works as before.
- MIDI Map mode: click a control and press Delete, and its mapping goes (Delete took the selected block until now). Right-click and the × in the list work as
  before.
- To judge: a closed stock module shows its panel and no name, so after a rename you see the new name only when it is opened. Should the name stand on it?
- Not tried in the live app.

## SI.6 👁 The Phase Scope shows a spectrum (2026-12-24)
- Stereo Imager (its lower strip) and the Phase Scope module: the blue line is the spectrum of the sound in mono. It dips where the
  channels cancel. What mono takes away stands over it: amber, red where it is more than 6 dB.
- The old picture: right-click the strip, "View: Phase" (the module: SET, Display, View).
- Try: a mix, then a sine with one channel inverted: the line falls to the floor under a red peak. Delay one channel by 0.4 ms: a comb.
- Point at a frequency: its stereo level and its mono level. "-0.8 dB in mono" at the left is what the whole sound loses.
- The strip is 20 units higher than before (70): at 50 the bite of a wide sound would be two pixels thin. Say if it is too much.
- Not tried in the live app.

## SI.7 👁 Stereo Imager: Mono Low and Mono High (2026-12-24)
- Drag the small tab at the bottom of the Stereo Image up: everything below its line is mono. The tab at the top, down: everything above.
- Double-click a tab: off. Shift: fine. Right-click: the control's menu. The pan curve can still be drawn in the tinted part.
- The bright line of the pan curve shows what comes out: in the tinted part it runs into the centre. Your own curve stays there, faint.
- Listen: a bass panned a little, Mono Low at 120 Hz. It should sit in the middle, and the highs should stay where they were.
- What is in the middle keeps its spectrum, but its phase turns around the line. Listen to a kick with Mono Low on and off.
- With Mix below 100 % the dry sides come back, and the sound around the line is coloured a little.
- Not tried in the live app.

## SV.2 👁 A rack's chains in the circuit: M and S (2026-12-24)
- Each chain of a rack has the M and S of a track's mixer on its block, beside the Bypass square; on a closed chain at its lower right. M is lit
  while the chain is on. A chain your Ableton set had switched off or soloed shows it.
- S: this chain alone; Ctrl+click: beside the ones that are soloed. With several chains selected, both do it to all of them. One undo step.
- Right-click a chain, or its Mixer: Chain On, Solo Chain.
- A chain that is silent is dimmed: switched off, another one soloed, or its volume all the way down.
- The Bypass square beside them is something else: a bypassed chain of an effect rack lets its input through, one switched off with M is silent.
- To judge: are M and S large enough when you look at a whole track? They are left out where they would be smaller than 8 pixels.
- Not tried in the live app.

## VS.49 (a), VS.51, VS.53, VS.54, BR25.E · Painting without a limit, and four more tickets of 12-24
- **EQ strokes** add up as far as you paint. When nothing comes of a stroke, the pointer says why. Watch your ears and your limiter: a boost of 60 dB is 60 dB.
- **The 3D view** fades out softly to the ground; the highs are no longer cut off, whatever the Tilt.
- **The Visualizer** draws its first pictures while plug-ins are still loading; tracks whose plug-in is missing yet come later.
- **An LFO, a Spread or another block without a sound** put on a track no longer silences it: it stands beside the path, ready to be cabled.
- **The panel of an EQ on a frozen track** shows its curve.
- Not tried in the live app.

## MC.1, BIGSET-2 👁 The Multiband Compressor, and the big Ableton set
- **Multiband Compressor**: Tab menu or browser; presets OTT and Flatline. Three bands; in each band's strip you drag the edge of the block above or below for the threshold and the block itself for the amount.
- **To judge by ear**: OTT and Flatline beside Ableton's. Their numbers are Ableton's; the timing between them is not documented and is a guess.
- **The set**: import the .als again, then see what the report says is lost. Plug-ins load one after the other with their name at the bottom; one that is switched off loads when you switch it on.
- Far zoomed out, blocks of a few pixels are plain boxes.
- Not tried in the live app.

## SV.3a 👁 A soloed chain gone: the others play again (2026-12-24)
- Solo a chain of a rack in the circuit, then delete it, cut its cable, or ungroup it: the other chains play again, and are no longer dimmed.
  Ctrl+Z brings back the chain and its solo, in one step. Before, they stayed silent with no S lit anywhere.
- Wire a soloed chain into another rack: it solos there, and no longer in the rack it left.
- A chain copied while another one's solo silences it: the copy plays as long as it is on its own.
- Ungroup a chain that was switched off: its devices play (its M is gone with the group).
- Not tried in the live app.

## VS.48, VS.52, VS.53, ZW.8 and repairs · A still 3D view, "Added" by itself, the warped wave
- **3D and Front** stand still like Flat and show the same stretch of the song; "Follow Playhead" scrolls all three. "Follow" in the header is now "Follow Selection".
- **S on "Added"** (the strip of a group or the Master, and the card): you hear only what the effects add. Volume and pan are taken out; an EQ is heard as the band it changes, a reverb as its tail. A sign in the title bar shows that it is on.
- **The sample window** shows the wave as it is played while you drag a warp marker.
- **Frozen tracks** in the circuit look frozen everywhere.
- **Shelves** no longer whistle at a high Q or with many stages. Sharp ones (sharpest section over Q 8) above about 12 kHz sound a little different near the top: up to 6 dB louder beside the peak, at Q 40 and single corners a lower peak.
- **More than 256 automation lanes** in a song play now (up to 4096); beyond that the status line says which are left out. Before, no change of any lane was heard from there on.
- Not tried in the live app, nothing heard.

## IS.4, IS.5 👁 The circuit as islands: first version to try (2026-12-25)
- Open the Circuit window, top right: **Classic | Islands** (also View > Circuit Layout). Classic is the default; the choice is remembered.
- Select tracks in the arrangement: the camera goes to their islands. The bar under the title says where one is; click a step to go there, the arrow behind a step lists what is in it. Zoom out: the button, or Esc with nothing selected. F: the whole song.
- Look at: the shapes and double lines, the size of the names, the cables between the islands, dashed sends, switched-off tracks, modulation cables to other tracks (dim until an end is pointed at).
- IS.7a: drag a module onto a cable or beside another module, onto another track's island, into or out of an opened group (the island that takes it lights up; nowhere to go: it glides back). Drag a track by its name into a group, out of it, or above / below another track.
- IS.8: open a group (right click, Open Group): its Mix / oversampling strip and preset stand at its lower right. With the pointer in it, buttons beside its name: panel window, bypass, close (a chain: M and S). Double click a group's or a track's name to rename it.
- IS.8c: open and close several groups in an instrument in any order (Islands and Classic): nothing should lie on anything, the signal runs left to right, and the picture stays where it is. Places by hand in groups of older songs are given up when a group there opens or closes (new ones stay).
- IS.7b: drag a module, a mixer or a track (by its clip block or its name; far out by any part of it) onto open ground: it stays there, the lines follow while you hold it. Several selected tracks go together. Ctrl+Z puts it back. Right click on the ground: Reset Track Layout, Reset Layout. Double click a closed group: into it.
- IS.8d: a block with something wrong has a small "!" at every zoom: red for a plugin that is missing, amber for the rest; the reason is in its tooltip.
- NV.1: click a group: it fills the view; click a track in it: that one does; a neighbour: straight there. Double click: straight to the track clicked (on a name: rename). `Q`: one layer out, `F`: the whole song. What a click would go to is lit under the pointer. Far out (zoom under 0.5) a click on a module goes to its track; `Shift`+click selects it.
- NV.2: `Shift+F` makes the window you clicked last as large as the app, again: back to its place. Or double click its title.
- IS.14: the Circuit window opens as Islands now; "Classic" at its top right brings the strips back, and that choice is kept.
- PL.1, PL.3: play a song with the circuit open in Islands: from every track and group that sounds faint contour lines drift outwards, brighter where it was louder; silent ones stay still. Too faint, too strong, too fast (a line every half second)? Do the lines of two close tracks disturb each other?
- Missing until the next steps: clip lanes in the circuit.
- Questions: are the groups' names in the right place (right, over their own modules) or should they stand at the top left as the tracks' do? Is one layer per Esc right? Ctrl+drag makes a copy in Islands, while in Classic it moves a module without rewiring it: should Classic copy too?

## VS.53, SH.2 👁 The area of an EQ's strokes (2026-12-25)
- Paint a few strokes on a track and look at its EQ in the circuit or the panel window: a faint area behind the curve shows the least and the most the EQ does over the song. Is it faint enough, and does it help?
- The curves should look as before, also zoomed in; playing with many moving bands costs less.
- Nothing tried by hand or heard.

## VS.49 (b) 👁 Strokes heard while painted (2026-12-25)
- Play the song and paint over the place that plays, a cut and a boost: the sound should follow the brush while the button is down, and go on without a dip or a click when you let go. Esc while painting takes it back.
- In a big song: how long until the first sound of a stroke? It waits for one compile.
- The eraser, a drawn low- or high-pass and the other shapes are heard when the button is up. Nothing tried by hand.
## SS.1 👁 Your songs as islands round the open one
- In the circuit press Q past the whole song. The first time it asks where your songs are (also in Preferences, Library: Songs Folder). Then: the folder, Q again: the folder round it. F goes back into the song.
- Drag a song or a folder where you want it: does it stay, do the others make room without a mess? Ctrl+Z takes it back. No file is moved by any of this.
- Right click on a folder's ground, Arrange: My Places, By Name, By Date, Shuffle. Is the order easy to read? Does My Places bring back what was?
- Click on another song: the view flies there and it opens in its own tab, the old one plays on until then. Is the moment of the switch smooth?
- Live Sets are the grey ones (Show Live Sets in the same menu). Should they stay on?

## SS.3 👁 The flight to another song (2026-12-25)
- In the circuit, Q past the song, click on another one while yours plays: it plays on while the view flies there and the file is read; then the other song lies where its island was, and the island fades. Is the moment of the change calm enough?
- A large song: the view waits on its island, a line runs round it, "Loading… 3 s". Then the window stands still for about 2 s before the song is there. Q or Esc on the way: back, nothing has happened.
- A song that cannot be read turns red; the reason is in the status line and in the info text when you point at it. A click tries again.
- Tried in the running app with copies of two songs, silent. Not heard.

## SS.4 👁 The card for a song that is not saved (2026-12-25)
- Change something, go out (Q) and click on another song: a card asks before the view moves. Enter: Save and Go. Keep It Open: it stays in its tab, not saved. Don't Save: its tab goes a moment after the other song is there. Esc: you stay.
- Are the words right, and is Save the right one for Enter? Does the card stand well over the darkened circuit?
- A song without changes stays in its tab, so that the way back is short, and closes when you go on to a third one. Do you want that, or should they all stay?
- Tried in the running app with copies of two songs, silent. Not heard.

## IS.16 👁 Where the islands lie (2026-12-25)
- Open a few songs in the circuit: Master stands on the right inside the outline, nothing juts out any more. Calm enough, or too much alike?
- Drag Master by its name, its sum or its mixer to the bottom, the top, the middle. Does it feel right that only what lies there makes room? Save, open again: is it there?
- The same for a group by its sum or mixer (its name still takes the whole group). Right click, Mixer Side does it without a drag.
- In the bar: Order (Track Order, Name, Date Added, Size) and Shuffle. Is a shuffled song still easy to read? Ctrl+Z brings the last one back. With the view in a folder of songs the two are the folder's.
- There is no Left: a row reads from left to right, its mixer would point into the song.

## EQ.7 👁 One band beside the EQ's display (2026-12-25)
- Open a song with EQs in it, and make a new one: only one column of sliders on the right. Click the points on the curve: the column is that band's. The coloured bar under it goes to the others, "Bands" opens all.
- Before the first click it shows band 1. Or should it be empty until you click one?

## SS.2 👁 Your songs as they are (2026-12-25)
- In the circuit press Q past the whole song: the other songs are their own circuits now, with all islands. The first time they come one after the other, a second or so each (the 134-track one longer). Go in with Ctrl and the wheel: do they stay sharp, and does it feel like one zoom when you click and the song opens?
- The songs' names stand in the upper line of their islands and go as you come close. Right, or too much over the picture?
- Live Sets are paler, with a picture of what they would be as an import. Good, or leave them plain?
- Plugins are dark plates with their names there: no plugin is loaded for a picture.

## SS.7 👁 Into a song with the wheel (2026-12-25)
- Out of the song (Q, or Ctrl and the wheel), then Ctrl and the wheel over another one: when it is larger than the view and the wheel rests, it opens under your hand and you go on zooming, into its groups and tracks. Too early, too late?
- A Live Set still wants a click, because that imports it.

## AU1225 👁 After the audit (2026-12-25)
- `Shift+F` on the circuit window: it now meets the edges of the app with square corners. Right?
- The song map with very many songs: every one has its picture now, the far ones coarser. Change the theme: the pictures follow, one after the other.
- Open a large song from the map: "Opening…" stands about half as long.

## OPT 👁 Less memory, less drawn (2026-12-26)
- The first start scans all plugins once more and compiles each song's code once more. After that both are kept.
- The circuit window has no Classic | Islands switch any more: always Islands. The Drum Machine and the Drum Sequencer are out of the menus; songs that have them still play.
- Turn knobs in the circuit and play a large song in the visualizer: does anything stay behind, or flicker?

## TW.1, TW.2 👁 Just intonation in the tuning window (2026-12-26)
- `Shift+W`, then JI: Harmonics, Primodal, Fifths, 5-limit, Diamond, Ratios. In Primodal click an overtone to pin it, double-click to make it the denominator. Does the tree say what you expect of it?
- Change a melody's tuning to one with fewer or more notes: every note goes to the nearest pitch and the footer says how many moved. "Keep number" is the old way. The right default?
- The window is still called "MOS Wheel". "Tuning" from the next step on?
