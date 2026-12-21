# PU · Condensed module panels: mode-relevant controls, folded sidechains, live icons

User 2026-12-21 (night, away; decisions by the orchestrator): "improve the phaser flanger ui menu; sidechain stuff should
appear only when expanded. some icons and visuals for applying saturation etc. only show knobs relevant to the mode
that's active so it can be a bit more condensed etc. then think about how this application can be applied to other
larger modules in a similar way and do that."

Existing mechanisms to build on (pq/document/panel.h): an element's `when` (Visibility: shown only while a tabs / menu /
toggle element holds given values, several terms with any / all), `fold` sections (SM.9 / SM.11: folded by default via
style "open" 0, nested, conditional, `section` field), `Panel::fit` (folded bands taken out of the shown height / width),
tabs look "icons" (LF.1: `tabGlyph`). A hidden-by-`when` element leaves its place empty, so mode alternatives share the
same slot (as the LFO's Rate / Audio Rate / Sync Rate knobs at one position).

## Principles (all PU tasks)
1. **A control shows only while it does something.** A knob whose signal the active mode does not reach (the uniform
   branch the mode does not pick) is hidden for that mode. Mode alternatives sit in the same slots, so a mode's controls
   pack left with no holes.
2. **Secondary routing is folded.** Sidechain (On / Source / its filter), envelope-follower timing and similar "set once"
   controls live in a fold section, folded by default, with `fit` so the folded panel is shorter. If such a section's
   effect is on (Env Amount ≠ 0, Sidechain On) while folded, its header says so (a lit dot or the value beside the title)
   so nothing hidden changes the sound unseen.
3. **Live icons, general.** A knob may carry an icon (style field, e.g. "icon" = "saturate" | "highpass" | "lowpass" |
   "feedback" | "invert" | "width" | "notch" | "comb" | "double" | …): a small glyph drawn by the view beside / in place
   of the label, PARAMETERISED by the knob's normalised value (saturate: a soft-clip curve that bends harder as it rises;
   high-pass: a slope whose corner moves right; feedback: a loop whose stroke grows; width: two arrows spreading). One
   glyph painter table in the views (no per-module code); mode tabs use the same glyphs through tabs look "icons".
   Drawing cost: a few line segments per glyph, only when the panel repaints.
4. **No new per-module special cases in the views**: everything is panel data (when / fold / fit / icon fields) set by the
   module's builder in src/document/src/modules.cpp. If the view needs a new capability, it is general (any panel).
5. No backward compatibility: element ids may change; re-record the goldens of the panels you change (look at each diff).

## PU.1 👁 Phaser-Flanger panel (w1, first)
Per mode (from the DSP in phaserFlangerBlocks): Phaser — Notches, Center, Spread, Feedback + Invert; Flanger — Time,
Feedback + Invert; Doubler — Time (its comb has no feedback). Always: LFO Amount, Dry/Wet, Safe Bass, Warmth, the LFO's
stereo phase. Layout: mode tabs (icons + names: notch comb / swept comb / doubled wave), one row of the mode's knobs
(packed), one row of the common knobs (Warmth with the saturate icon, Safe Bass with the high-pass icon, Feedback with
the feedback icon, Invert as an Ø toggle), the LFO's embedded panel, then a fold "Envelope" (folded by default): Env
Amount, Attack, Release, Sidechain label / On / Source. Header shows when Env Amount ≠ 0 or Sidechain is on. `fit` on.
Build the general icon mechanism (principle 3) here, with the glyphs this panel and PU.2 / PU.3 need.
Tests: a views test through real dispatch (switch mode tabs → the hidden / shown set changes; open the fold → sidechain
controls appear and the panel grows); the panel's golden(s) re-recorded (each mode, folded and open); an icon golden.

## PU.2 👁 Modulation / space modules (w1, after PU.1)
Apply the principles to Chorus-Ensemble (Vibrato: no Dry/Wet; Feedback / Invert only where the mode feeds back), Auto
Pan (Panning / Tremolo), Auto Filter (its envelope / sidechain section folded; filter-type-relevant knobs), EQ Three,
Delay, Reverb, Convolution, Stereo Imager, LFO. First a short audit table in the PROGRESS entry: module → controls hidden
per mode / folded / icons added; skip a module where nothing applies (say so). Same test pattern as PU.1.

## PU.3 👁 Dynamics / drive modules (w2, after PU.1 merges)
Same for Compressor, Limiter, Envelope Follower, Saturator (its curve modes: only the knobs the curve uses), Transient
Detector, Utility, Wavetable Synth and any other stock panel with ≥ ~10 controls not in PU.2 (Sampler / Drum Sampler are
already folded: leave them). Every sidechain section folded by default with the "on" indicator. Audit table as PU.2.
