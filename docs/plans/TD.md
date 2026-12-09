# TD · Transient Detector, Multiband Split, Tab menu "Modules" (user 2026-12-08)

User request (2026-12-08):
1. Tab menu (circuit view): hide atoms, show what is now called "meta modules" first, and call them just "Modules".
2. A multiband splitter module, up to 5 bands, with a good UI for placing the crossovers (inspired by Live 13's
   Multiband Rack).
3. A transient detector that sends a 1-sample bang. Fed into an Envelope, the bang starts an envelope on each detected
   transient. It needs lookahead. Detection is to work like LHI Audio ST4b, which the user rates above everything else.

User answers: the bang drives an Envelope through a new **Trigger mode** on the Envelope. Atoms are gone from the tabs
but **still found by search**. The splitter has **one output port per band**. ST4b was studied from its binary (the
user's choice).

Order: lane A TM.1 → MB.1 → MB.2; lane B TD.1 → TD.2 → WS.1.

## TM.1 Tab menu: "Modules" first, atoms search-only (views)
- `src/views/src/circuit/node_catalog.cpp` + header: the tab now named "Meta modules" becomes **"Modules"** and is
  the **first tab, selected when the menu opens**. In "All", modules come first. Every user-facing string that says
  "meta module" (tooltips, `" (a meta module)."`, panel text) now says "module". Code identifiers keep their names:
  renaming them is churn with nothing to show for it.
- Atoms: remove the Atoms tab, and keep atoms out of "All" and "Recent" while the query is empty. A non-empty
  query still finds atoms, ranked **after** any module, instrument or effect that also matches.
- Tests through real dispatch (open the menu with Tab in a circuit view, check the first tab, type an atom's name, and
  place it). Verification: UI behaviour row (pq_tests_views default tier).

## MB.1 Multiband Split module (document + DSP)
- `module:multiband_split`, user-visible name **"Multiband Split"**. Stereo in. **Bands 2–5** (stepped, default 3).
  **One stereo output port per band**, named Low / Low-Mid / Mid / High-Mid / High (with 2 bands: Low / High, with 3:
  Low / Mid / High, and so on). Ports appear and disappear with the band count, the way Math's variable jacks do
  (MX.6). Wires on a removed port are dropped, like Math's.
- Crossover frequencies are params (log, 20 Hz – 20 kHz, smoothed, automatable), kept strictly increasing with at
  least 1/6 octave between neighbours (clamped in the lowering, not just in the UI). Defaults: 2 bands 500 Hz; 3 bands
  200 / 2 kHz; 4 bands 125 / 450 / 3.5 kHz (ST4b's); 5 bands 100 / 400 / 1.5 k / 5 kHz.
- **Slope** 6 | 12 | 24 dB/oct, default 24. These are the filters ST4b uses, all minimum phase, with Simper TPT SVF
  sections (`g = tan(πf/fs)`, so modulation is safe):
  - 24 dB: Linkwitz-Riley 4 (two Butterworth sections, k = √2).
  - 12 dB: Linkwitz-Riley 2 (k = 2, high side inverted).
  - 6 dB: a one-pole split, high = x − low (sums exactly to x).
- **Phase-compensated tree**: the bands sum to an allpass of the input (exactly the input for 6 dB). Each band also
  runs through the allpass (LP + HP of that crossover) of every crossover that did not split it. That is ST4b's
  structure: split at the middle frequency, then split each half, with each half going through the other split's
  allpass. Use a balanced tree for N bands.
- Per band: **Gain** (dB, ±24, smoothed), **Mute**, **Solo** (solo silences the other ports; several can be soloed).
  Solo and Mute are params, not view state.
- Lane cables: stereo-bound, replicated per stereo lane by SL.3's `lane_replicate` (check that it handles a module
  with several outputs; if not, extend it generally, not as a special case).
- CPU: one native crossover-tree kernel (an atom with N outputs, or the cheapest existing atom composition, measured)
  rather than a pile of generic `svf` atoms, if the atom route costs more. L and R go in one SIMD register pair. Only
  the active band count's sections run (a literal mux on Bands, like the Compressor's switches). Add a bench row
  `multiband/{3,5} bands 24 dB` to pq_bench_dsp or pq_bench_playback.
- Tests:
  - Sum of the bands vs the input: magnitude flat to ±0.01 dB, 20 Hz–20 kHz, for every slope and 2–5 bands; 6 dB
    sums to the input to 1e-6.
  - Each band's −6 dB (LR) / −3 dB points at its crossovers.
  - Solo / mute / gain behave as described.
  - Moving a crossover at audio rate gives no NaN or blow-up.
  - RtScope on the kernel.
  - A parallel-pool scenario if the renders don't already cover the module.
- Verification row: DSP / engine (`-Affected -Slow`, plus the ship link of pq_bench_dsp).

## MB.2 Multiband Split face 👁 (views; after MB.1)
Live 13's Multiband Rack (in public beta since 2026-11): a "filter display" with draggable dots, where X moves a band's
range and Y sets its gain. Each band has Volume, Pan and Solo, and there are three crossover modes. It is capped at 3
bands and its dots do two jobs at once, and reviewers called both of those weak points. We take the gesture and the
clarity, not those limits.
- **Filter display** across the width: log frequency 20 Hz – 20 kHz, with a dB grid.
  - Each band's response curve is drawn in its band colour, its region tinted faintly.
  - A live input **spectrum** sits faintly behind the curves (the PFFFT analyser from PX.4), the way EQ Eight does it.
  - One **handle per crossover**: a thin vertical line with a grab knob on the axis. Drag X to move the frequency,
    double-click to reset, Shift for fine. The frequency shows while dragging.
  - One **dot per band**, at its centre on the curve. Drag Y for the band's gain.
- **Bands** chips 2 | 3 | 4 | 5 and **Slope** chips 6 | 12 | 24 in the header.
- **Band rows** under the display, one per band in its colour: name, a Gain knob, S and M buttons, and the
  frequency range as text ("125 Hz – 450 Hz").
- Look: pqdaw's panel language (thin lines, the existing palette). Choose band colours from the theme's accent ramp,
  low = warm to high = cool, legible in light and dark.
- Goldens: 3 bands default, 5 bands, one band soloed. Gesture tests through real dispatch (drag a crossover, drag a
  band dot, click S). Add a REVIEW.md entry. Verification row: UI behaviour (pq_tests_views).

## TD.1 Transient Detector module + Envelope Trigger mode (DSP + document)
Reference: `tools/fixtures/st4b_detector_model.py` (`Detector.run` gives the transient amount s ∈ [0, 0.995] per
sample). It was reconstructed from ST4b's binary and matches the plugin to within 0.005 dB mean gain error at 44.1, 48
and 96 kHz. Each stage, with every coefficient `coef(T) = 1 − exp(−1/(T·fs))`:
1. **Sidechain prefilter.** An SVF with `g = tan(π·1000/fs)`, `k = 18.1`, and ST4b's non-textbook
   `a1 = 1/(1 + k·g²)`; output `hp = x − v2 − k·v1`. That is a resonant boost of +23.6 dB at 1 kHz at 48 kHz
   (−9.5 dB at 20 Hz, +10.8 dB at 5 kHz).
   - **Our choice (Q?-TD.1-a): fix it to its 48 kHz shape at every sample rate.** In ST4b the peak drifts to
     +29.9 dB at 96 kHz. Compute the coefficients so the response at fs equals the 48 kHz response (pre-warp from
     48k). At 48 kHz this is bit-for-bit the model.
2. **Rectifier.** `r = (sqrt(hp² + 0.03) − sqrt(0.03)) · 1.188094`.
3. **Fast envelope env1.** Adaptive attack from the peak hold:
   - `q = clamp((r − 3.2·env1)/PK − 0.92, 0, 1)`, `a = P + (1 − P)·0.18·q²` with P = coef(10.37 ms).
   - Rise/fall blend: `w = (clamp((r − env1)/env1, −1, 1) + 1)/2`, `c = w·a + (1 − w)·R1`.
   - R1 release = 19 ms (ST4b's mid bands).
4. **Peak hold PK.** Decays by exp(−1/(27 ms·fs)) per sample except during a 28 ms hold. A new peak (≥ the decayed
   value) restarts the hold. X = 1 at a new peak (if r > 1e-6), else X *= (1 − P).
5. **Slow envelope env2.** Attack 37 ms; release `R2·(1 − 0.35·sqrt(X))` with R2 = 29 ms; the same blend.
   Y smooths env2 again with the same coefficient; `mix = 0.88·env2 + 0.12·Y`.
6. **Amount.** `t = 1.6·(env1/mix − 1.6)`, `u = t + t³·(0.16489087 + 0.00985468·t²)`,
   `s = max(0, 0.5·u/sqrt(1 + u²) + 0.495)`. Guard divisions as the model does (x/0 → 0).

ST4b runs this on each band and channel. Ours runs on the (optionally sidechained) input, per channel. The two
channels' amounts are linked by max(sL, sR) for the one bang output.

- **Module `module:transient_detector`, "Transient Detector".** Stereo audio in (Sidechain section like the Envelope
  Follower: `sidechainSection` / `sidechainPanel`).
  - **Bang** out: a Bool, 1 for exactly one sample.
  - **Amount** out: s, 0–1, a modulation source (`modsource` + jack).
  - Bang logic: a rising edge when s ≥ **Threshold** (0–1, default 0.6; check it against drums with the model and tune
    the default) while armed. It re-arms when s < Threshold − 0.1 **and** **Retrigger** ms (default 30, range
    5–500) have passed since the last bang.
  - **Sensitivity**: the default threshold is tuned by measurement. A **Focus** knob that scales the prefilter centre
    (250 Hz – 4 kHz, default 1 kHz) is allowed if it costs nothing per sample (coefficients per block, smoothed).
  - **Lookahead** 0 / 1 / 2 / 5 / 10 ms (default 2 ms, ST4b's latency is 2 samples), done exactly as the Envelope
    Follower does it: the `lead` atom on both outputs, reported latency, aligned cables (ARCHITECTURE "Aligned
    cables"). So the bang fires at, or Lookahead before, the transient's first sample in the aligned audio.
  - No audio passes through (EF precedent).
- **Detector kernel.** One native atom, per sample, state in float with double where the model needs it (find out what
  float32 costs against the model: s within 1e-3 of the float64 model on the test signals is enough; say what you
  measured). L and R in one SIMD lane pair: one sqrt pair and three reciprocals per sample, no transcendentals per
  sample (coefficients from fs and params once per block). Make the reciprocals exact divides, or fast reciprocals
  if the 1e-3 check holds. RT-safe, RtScope test.
- **Envelope Trigger mode.** The Envelope module gets **Mode Gate | Trigger** (stepped, default Gate, so nothing
  changes for notes).
  - In Trigger, a rising edge on the gate input (sum > 0, as now) starts a one-shot attack → decay → release. Sustain
    is skipped: release starts when decay reaches the sustain level, or for a zero sustain at the end of decay. Gate
    length is ignored.
  - A retrigger restarts the attack from the current level (no click).
  - It must work at global (track) rate and in voices. In a voice the Envelope is also the note's amplitude (lower.cpp
    ~3117): in Trigger mode the release-ramp rules still apply on note-off.
  - Do it in the existing envelope atom / kernel as one mode branch per block (a literal mux), with no per-sample cost
    in Gate mode.
- Tests:
  - Atom vs `st4b_detector_model.py` at 48 kHz on fixtures (generate with the model: clicks, 0.1–50 ms attack bursts,
    two hits 5 / 20 / 50 / 100 ms apart, level steps, a sustained tone, and a short synthetic drum loop). s must be
    within 1e-3.
  - At 96 kHz, the fixed-shape prefilter: the response peak is +23.6 ± 0.2 dB at 1 kHz.
  - Bang count on the drum loop = the hits. No bang on a sustained tone. A bang at most Retrigger apart.
  - Lookahead alignment in a render: Transient Detector Bang → Envelope (Trigger) → Utility gain on the same track's
    delayed audio, with the envelope's start sample at or before the hit's.
  - Envelope Trigger: shape with a 1-sample gate, retrigger with no step, and Gate mode unchanged (existing tests).
- Verification row: DSP / engine (`-Affected -Slow` + the ship link of pq_bench_dsp). Bench row
  `transient_detector/stereo`.

## TD.2 Transient Detector face 👁 (views; after TD.1)
- Scrolling trace (the `scope` element, two traces: the input level in grey, Amount in the accent colour) with the
  **Threshold** as a horizontal line you drag on the scope, plus **bang ticks**: short vertical marks at each bang.
  A Bang `jack` + Amount `modsource`.
- Knobs: Threshold, Retrigger, Focus (if TD.1 added it); `tabs` Lookahead; the Sidechain section.
- Envelope face: the Mode Gate | Trigger chips.
- Goldens: the default face and the face with ticks. Add a REVIEW.md entry. Verification row: UI behaviour
  (pq_tests_views).

## WS.1 Wavetable Shape mode: exact curves instead of speed-chosen band-limited tables (user 2026-12-08; after TD.1 / MB.1)
User: a saw used as the Wavetable's distortion curve sounds bitcrushed; use exact closed forms where a shape has one
(saw = ramp, square = x > 0, sine = minimax polynomial) instead of a LUT, for quality and CPU.
**Cause (Explore 2026-12-08).** Shape mode (`wavetable_shape`, `shapeRun` in kernels_wave_live.cpp:886) picks a
mip level from the held input speed. A full-scale input at f keeps only ≈ 0.58·sr/(πf) harmonics, so the curve is the
saw's Fourier partial sum: Gibbs ripple with that many wiggles across x, i.e. stairs. For a **curve**, a band-limited
version is the wrong thing to read. A waveshaper's aliasing is handled by ADAA plus oversampling (both are already
there), not by low-passing the curve. In Shape mode, basicCycle Saw is g(u) = 2u − 1 = x: exactly the identity.
**Oscillator mode is not the problem and stays on tables.** A raw phase ramp as an oscillator aliases badly. The
mip tables keep every harmonic below 20 kHz with ≥ 130 dB image rejection, so "more harmonics" there would only
alias. PolyBLEP is cheaper but audibly worse at high notes. The sine already has its analytic path
(frame_table.h:38-50; `fastSinPi`, a minimax polynomial, ≈ 1.4e-7).
- **Exact piecewise curves.** In Shape mode, a frame that is exactly piecewise polynomial is evaluated in closed form
  together with its closed-form antiderivative for the existing first-order ADAA: y = ΔG/Δu, and the midpoint
  value when |Δu| is tiny.
  - "Exactly piecewise polynomial" covers every BasicCycle except Noise: Saw = one linear piece; Square / Pulse25 =
    flat pieces with steps; Triangle = three linear pieces; Sine = `fastSinPi` with antiderivative −cos/(2π) via
    `fastCos` (or the same minimax family).
  - It also covers a keyframe drawn with the node tool (its `dsp::Curve` segments), if their segment shapes have
    closed-form integrals. Find out which do; curved segments without one stay on the table.
  - Detect it off-thread when the table is built: the keyframe equals `basicCycle(s)` (as `WavetableModel::shapeOf`
    does), or comes from nodes. Store a small piecewise-polynomial description (breakpoints + coefficients, ≤ some
    fixed count) beside the frame table, like the sine shortcut's {dc, a, θ}. A general mechanism, not per-shape
    branches in the kernel: the kernel evaluates "piecewise polynomial of degree ≤ 3 with K pieces", and the sine
    is its own case.
  - Morph between two exact frames by crossfade: the blend is exact too (merge the breakpoints at build time per dense
    frame, or evaluate both and lerp). Spectral morph, warp, fold and sync baked into the frames: whatever is not
    piecewise any more falls back to the table.
  - Phase offset (x + phase): apply it to u before the piecewise evaluation, with the wrap as an extra breakpoint.
- **Non-exact frames in Shape mode.** Read the **richest level** (level 0, 1023 harmonics, ADAA + oversampling
  handle the aliasing) instead of the speed-chosen one. Measure aliasing and CPU before and after on a saw-like
  drawn curve and a sine sweep input. If level 0 measurably aliases more than the current choice on smooth curves,
  say so with numbers and keep the speed rule only where it wins (Q).
  - `wavetable_live` (modulated Shape mode, no ADAA): same change. Exact curves get ADAA there too if it fits.
- **CPU.** The exact path replaces the 6-point gather + polynomial per sample with a piece search (branchless compare
  over ≤ 8 breakpoints, AVX2 over 8 samples / voices) + a cubic. Bench `wavetable_shape/{saw,triangle,square,sine,drawn}`
  before and after in pq_bench_dsp (release A/B, ship for RESULTS.md).
- Tests:
  - Saw in Shape mode == identity (clamped) to 1e-6 before ADAA, and the ADAA output equals the input delayed half
    a sample for a slow sine.
  - A full-scale 1 kHz sine through the saw curve: no harmonic above −120 dBFS (was: the ripple's partials).
  - Square: y = sign-like with ADAA, aliasing at ×2 oversampling below the current table path's.
  - Triangle and node curves vs a double-precision reference.
  - Morph between saw and square, crossfade mode, exact at the frame blend.
  - Fallback for spectral morph and warp.
  - RtScope on the kernels; a parallel scenario if new tables are published.
- Verification row: DSP kernels (`-Affected -Slow` + the ship link of pq_bench_dsp).

## BP.1 Bypass button on every module (user 2026-12-08; after MB.2, same lane)
User: "we need a bypass button on every module, probably in the top right".
What exists: `Device::active` (deactivated = left out of the graph, structural, zero CPU), `SetDeviceActive`,
`ops::setDevicesActive` / `toggleDevicesActive`, the Device Activator in the device chain's `BlockFrame` title bar, and
the circuit view's "Device Activator" action (project_patch/view.cpp ~1934, no button). In a chain, an inactive device
is skipped, so audio passes. In a **free circuit**, a reader of an inactive module gets `WireStatus::Inactive` and its
own default, which is silence and not a bypass.
- **Button.** A small power-style toggle at the **top right of every module's face** in the circuit view: stock
  modules, user groups, meta modules, plugins, visualisers, note devices. Not on atoms. It is lit while the module is
  active, uses the same `Toggle` Activator look as the device chain's, and has the tooltip "Bypass (on/off)". Click =
  `toggleDevicesActive` on that module, or on the selection if the module is part of it. One undo step. It works on
  nested modules inside an open group too.
  - A bypassed module's face draws dimmed (the theme's disabled state). Its controls stay editable, and the button
    stays at full strength.
  - The device chain's activator stays where it is, so the two look and act the same.
  - Folded or compact faces keep the button in the header's right end. Where a face has no header (compact
    single-op Math faces), use a corner overlay that appears on hover.
- **Semantics in a circuit (lowering).** A deactivated module whose main input and main output have the same signal
  shape (audio → audio, stereo / lane shape included; notes → notes for note devices) **passes its main input to its
  main output**. The readers of every other output (band jacks, Amount, Env, side outputs) get the inactive default,
  as now. A module with no main input (oscillators, Envelope, LFO, Noise) outputs its default (silence or 0).
  - It stays structural and zero CPU: the module is not lowered, and the wire reroutes. This is one general rule in
    the lowering, keyed on the signal shape, not a list of module types.
  - The Multiband Split bypassed is a pass-through on Out; its band jacks are silent.
  - PDC: a bypassed module reports no latency.
- Tests:
  - Lowering: bypassed Compressor in a circuit = input to output bit-exact; bypassed oscillator = silence; bypassed
    Multiband Split Out = input, band jacks silent; note device pass-through; nested group.
  - Real-dispatch view test: click the top-right button on a module face → inactive, dimmed, undo restores it.
  - Goldens for the button on a few faces (stock module, user group, compact Math).
- Verification row: lowering plus views → `-Affected` (the lowering is shared). No `-Slow` unless the lowering's render
  tests move. Short REVIEW.md entry.
