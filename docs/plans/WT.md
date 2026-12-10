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
