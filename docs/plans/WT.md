# WT · Wavetable shaping follow-ups

## WT.4 Shaping panel findable, Print a real button, Print = this frame only 👁 (user 2026-12-09)
User, after WT.1–WT.3 (live in the release exe): "I don't see [the extra shaping knobs] at all. Also the 'print'
button is cut off in text, and when I press it I want it to only print onto that particular frame, not the entire
wavetable: a sine at one end and a warped sine at the other — I press print on the warped sine, it doesn't change the
sine at the other end."
State: src/views/src/meta/wavetable_face.cpp — the shaping panel opens from an unlabelled chevron cell (kPrint row,
right edge); "print" is 6 px text in a narrow cell (`p.text(centreOf(kPrintCell), "print", 6.0f, …)`), cut off;
`print()` → `meta::wavetablePrint` bakes EVERY dense frame (a keyframe per frame) and resets the shaping knobs.
1. **Shaping panel findable**: replace the bare chevron with a labelled toggle (e.g. "shape ▾" / "shape ▴", or the
   chevron with a label) styled like the face's other chips, lit while open or while a panel knob is away from its
   default. It must appear and work wherever the Wavetable face is shown: the standalone module AND every embed (Basic
   Synth / instrument panels, any LOD) — check each embed path and test it through real dispatch in an embed.
2. **Print is a proper button**: a chip / button with its label fully inside at every zoom and in embeds (fit or a
   glyph + full label in the hover info); no clipped text. Golden it at z1 and in an embed.
3. **Print = the current frame only**: bake the shaping into ONE frame — the frame the Position currently reads (the
   nearest dense frame; if it lies between keyframes, insert a keyframe there) — leave every other keyframe's data
   untouched, and reset the shaping knobs (static values; a modulated knob prints its base value), one undo step.
   Result for the user's case: table sine … sine, warp at the far end → print → far end holds the warped sine as data,
   knobs at default, the near end is still a plain sine (test exactly that, data-level and rendered). Update the hover
   text ("Bakes the shaping into this frame …"). If the old whole-table print is still wanted it can be Shift+click —
   only if trivial; otherwise drop it (no compat).
- **Layout (user 2026-12-09, overrides 1–2)**: a vertical stack at the right of the knob row — print on top, os
  below, the shaping-panel toggle (arrow) below that — all three with button outlines, labels never clipped.
- Verification row: views + meta logic → `-Affected` (no DSP kernel change expected; if one changes, `-Affected -Slow`
  + ship pq_bench_dsp link).

## WT.5 Accurate shaping bake at the same speed; Print exact (user 2026-12-10; lane A, first)
Context: Q?-WT.2-a — Phase mode bakes static fold / warp / sync per mip level from a pitch-limited source (the
"live band"), so the timbre depends on pitch and Print (one full-band cycle) sounds different from level 1 up (a folded
saw: −27 … −4 dB per level). User: "improve the table; the end result should be just as fast as before, with the
ability to print accurate shapes."
- Phase-mode static shaping becomes full-band and pitch-independent: shape each frame ONCE at a resolution high enough
  for the shaping's spread (an oversampled cycle), FFT, and make every mip level by truncating that one spectrum (as
  Shape mode / a printed table already are), so live == printed at every level (assert ≤ −80 dB, rich sources included:
  a folded saw at fold 0.1 / 0.6, sync, bend, pd, drive).
- **Speed is a requirement**: drag-to-sound latency and full-bake time no worse than WT.1's numbers (PROGRESS
  "WT.1–WT.3": 8 frames per FFT over ≤ 5 helper threads, < 96-frame tables 27–33 ms per drag step, settle 0.05 s);
  audio-thread cost unchanged. Measure before / after on the same tables. One shaped read per frame instead of one per
  level may well be cheaper; otherwise real FFT, reused buffers, progressive (coarse while dragging, exact on settle)
  only if needed.
- The live (modulated) path's band limit stays unless matching it is free; switching baked ↔ live may now change high
  notes — report the measured jump.
- Print with Normalise on keeps the exact level (resolve Q?-WT.4-a: the built table equals what sounded; pick the
  cleanest way and record the answer). Close Q?-WT.2-a with the outcome.
- Verification: DSP / meta → `-Affected -Slow` + ship `pq_bench_dsp` link; bench rows before / after.

## WT.6 Shaping knobs on the face, cable-modulatable; better drive; bias alone; markers delete + reorder; tilt (after WT.5)
User 2026-12-10:
1. **Remove the "Shape" toggle and its popup panel**; the face's lower part grows so pd / drive / bias sit on the face
   as a second knob row (same look as fold / warp / sync). Print / os stay as outlined buttons.
2. **pd / drive / bias cannot be modulated by other cables**: fix so they take dropped cables and show modulation rings
   like fold / warp / sync (TX.mod-all, MD.4 rings); the audio-rate live path exists (WT.3). Real-dispatch test: drop an
   LFO cable on each, ring shows, sound changes.
3. **Drive "sucks"**: replace with a better saturator — musical, level-compensated (the knob changes colour, not just
   loudness), smooth from 0, rich but not harsh at max; justify the choice with spectra in PROGRESS. Alias-sane in bake
   and live paths.
4. **Bias does nothing alone** (it only offsets into fold / drive): make it audible alone (e.g. DC-free asymmetry, even
   harmonics, on the wave itself), still offsetting into fold / drive when they are on. Criterion: each of pd / drive /
   bias audibly changes a plain sine on its own.
5. **Keyframe markers**: double-click a marker deletes that keyframe (never the last; one undo step); drag a marker past
   its neighbours to REORDER keyframes (sine – triangle – square: drag triangle past square → sine – square – triangle)
   with a clear drop indicator; one undo step.
6. **Tilt**: vertical click-drag on the 3D waveform display tilts the view up to +45° above today's angle (today's angle
   is the minimum); view state per instance; double-click on empty display resets. Must not collide with existing
   display gestures (Draw / Nodes keep theirs); state the chosen gesture.
- Verification: DSP + views → `-Affected -Slow` + ship pq_bench_dsp link; goldens: face with the second knob row, tilted
  view, reorder indicator.

## WT.7 Wavetable browser: a selector at the top, factory tables, user saves (after WT.6)
User 2026-12-10: "instead of multiple buttons for basic shapes, there's a Basic Shapes table that interpolates sine →
triangle → square → saw, then a ton of other important wavetables (harmonic-series ones etc.); the selector should be
like Serum's and let you save wavetables into a user section of the dropdown."
- Replace the row of basic-shape buttons with a selector bar at the top of the face: current table name, ◀ ▶ to step,
  click opens a categorised dropdown (factory categories, User), Save (to User, name prompt). Init = RD.1's Reset.
- Factory set, all GENERATED by our own code (no third-party table data or names): Basic Shapes (sine → triangle →
  square → saw), harmonic series (odd only, even only, 1/n, 1/n², single-harmonic sweep, harmonic comb / formant
  sweeps), PWM sweep, sync sweep, fold sweep, detuned stack, vowels / formants, bell-like (periodic), noise-like (fixed
  seed): ~20–40 tables, short names.
- User tables: files in the user library (the folder the Tab menu's "User library" scans — reuse it), listed under
  User; overwrite asks; delete via right-click in the dropdown.
- Loading a table replaces the keyframes (one undo step) and keeps the shaping knobs.
- Verification: views + meta + library → `-Affected`; goldens: selector bar, open dropdown.
