# SI: Stereo Imager module (user 2026-12-06: "create a stereo imaging meta module … integrated with the stereo image visualizer"; answers the same day: EQ phase switchable, cut + boost, freehand + nodes, Wide as Wider does it)

## Design
- `module:stereo_imager` ("Stereo Imager"), a stock module group like Convolution Reverb: atoms + a panel. Stereo in,
  stereo out. Signal order: **Swap → L/R EQ → Wide → Pan**; the face's analysers tap the output.
- **Swap** (button, top of the face): exchanges L and R. Param, click-free (short crossfade).
- **L/R EQ** — a drawn *pan curve*: pan position p(f) ∈ [−1, +1] over log frequency (20 Hz … 20 kHz), the same axes
  as the Stereo Image display it is drawn on, so the curve sits where a mono source lands on the image.
  - Stored in the device's DATA record as **nodes** `{freq, pan}` (the one truth; ≤ 64, sorted by freq); the curve is
    a monotone cubic through them in log f, flat beyond the end nodes, p = 0 with no nodes. Freehand painting is a
    face gesture that writes nodes (SI.2); the DSP only knows nodes.
  - **Scale** −200 … +200 % (left slider, default 100): p_eff(f) = clamp(scale · p(f), −1, 1). Negative mirrors.
  - **Cut + boost**, constant power: gL = √2·cos((p_eff+1)·π/4), gR = √2·sin((p_eff+1)·π/4) (centre = 0 dB both, full
    pan = +3 dB / floor). Floor the cut at −48 dB.
  - **Boost toggle** (face button "Boost", DATA `boost`, default on; user 2026-12-06 follow-up): off = **cut only** —
    the same gain *ratio* (same image position) normalised so the louder side is 0 dB: g_near = 1,
    g_far = min(gL, gR) / max(gL, gR) (floor −48 dB). Nothing ever gets louder; panned regions lose level. A prep
    input like Mode. Test: max(gL, gR) = 0 dB at every p, ratio equal to the constant-power ratio.
  - **Phase mode** (toggle on the face; DATA): **Linear** — symmetric FIR per channel, L and R stay phase-aligned so
    the mono sum only changes level; latency = (taps−1)/2, reported with the `latency` atom (Limiter precedent).
    **Minimum** — the same magnitudes as a minimum-phase FIR (homomorphic / cepstral), zero latency. One code path:
    both are a 2-channel FIR pair run by the existing `dsp::ConvEngine` (CV.1; separate L / R IRs, **no** energy
    normalisation here). The user said "bell filters"; a min-phase FIR of the drawn magnitude is what an ideal bell
    bank converges to, takes any curve without a band fit, and shares the engine — say so in REVIEW.
  - FIR length: 2048 taps at 44.1 / 48 kHz, scaled by rate (≈ 21 ms linear-phase latency); design by frequency
    sampling on a ≥ 4× oversampled grid + window. Low-frequency resolution is limited (~50 Hz transition): fine for a
    pan curve; state the measured error in PROGRESS.
  - Nodes, Scale and Mode are **prep** inputs: re-design off-thread (never on audio workers), hand over like the
    convolver IR (`SampleSlot::setConvolver`-style atomic swap + crossfade, epoch reclaim). One re-prep per drag
    frame at most (coalesce). Scale is a data knob (CV.2's data-field knob binding), not sample-rate automatable.
    A flat curve (all p_eff = 0) = EQ bypassed bit-exactly in Minimum mode, pure delay in Linear mode.
  - Mode change alters latency: follow whatever the Limiter does when Lookahead changes.
- **Wide** −200 … +200 % (right slider, default 0), modelled on Infected Mushroom / Polyverse *Wider* (algorithm
  unpublished: "all-pass and comb filters", "cancels itself out in mono", "stereo input OK if the sides are similar"):
  M = (L+R)/2, D = decorrelator(M): `outL = L + g·D`, `outR = R − g·D`, g = wide/100. The mono sum is the input's mono
  sum **exactly** (the ±g·D terms cancel); existing side content passes. Negative g = the same effect with L / R
  exchanged. With D a delay this is literally complementary combs (1 ± g·z⁻ᴺ); to avoid an audible echo on transients
  D = short delay (≈ 8–12 ms) through a few all-passes (dispersion). |g| ≤ 1 = "full stereo at 100 %", up to 2 as in
  Wider. g = 0 → bit-transparent. Smoothed param (automatable). Prefer one native atom (`widen`) over a patch of
  delay + svf atoms if it measures cheaper; no feedback paths with mutable shared state.
- **Pan** −100 … +100 (bottom slider, default 0): the project's existing balance / pan law atom, last in the chain.
- **Sleep**: silent input + tails (FIR length, decorrelator) → unit sleeps, as Convolution does.
- **Face** (SI.2, 👁): Swap button on top; centre = the existing Stereo Image analyser face (`stereoimage` element,
  frequency up, pan across) with the curve + nodes drawn over it and a dashed centre line; left = Scale slider;
  right = Wide slider (0 at the middle, labelled "Wide"); below the image = Pan slider (L … R); under that the Phase
  Scope (`phasescope` element — the spectral correlation meter); Phase-mode toggle (Lin / Min) by the Swap button.
  - **Draw**: drag on empty image area paints freehand; on release the stroke replaces the curve over the
    frequency span it covered and is simplified (Ramer–Douglas–Peucker in the display space, tolerance ≈ 1.5 px,
    cap 64 nodes total) into nodes. One undo step per stroke. While dragging, the DSP follows (coalesced re-prep).
  - **Nodes**: drag a node (freq + pan; Shift = fine; Ctrl = lock frequency); double-click a node deletes it;
    double-click empty = add a node on the curve; right-click → "Reset curve". Lane values / radial where the
    panel's general mechanisms give them for free — no special cases.
  - The curve is drawn at p(f) and, when Scale ≠ 100 %, a second brighter line at p_eff(f) (what is heard).

## SI.1 Engine + module (DSP; verification `-Affected -Slow` + ship `pq_bench_dsp` link once)
- `dsp` design: nodes + scale + mode → L / R FIR pair (`src/dsp/…/imager.h`), the `widen` kernel, the module group +
  DATA record + prep / handover in the link, a plain panel from existing elements (sliders, `stereoimage`,
  `phasescope`, buttons) so the module is usable and testable before SI.2; ARCHITECTURE atom / module sections.
- Tests: FIR magnitude vs the target curve (error bound stated, ≥ 200 Hz within 0.5 dB); Linear: L / R phase equal,
  latency reported = measured; Minimum: zero latency, min-phase property; flat curve bypass; constant power
  (gL² + gR² = 2) across p; Wide: mono sum null ≤ −120 dB vs input for g ∈ {−2, −1, 0.5, 1, 2} on stereo noise,
  g = 0 bit-exact, −g = L/R exchange of +g for mono input, correlation falls monotonically with |g|; Swap; Pan;
  interpreter == JIT; RtScope allocation trap; test_parallel scenario; prep swap mid-playback clickless; sleep.
- Bench (ship): the module per 128 block at 48 kHz, both modes; RESULTS.md.

## SI.2 Face: draw-on-image curve editor (views; 👁; after SI.1; verification `pq_tests_views` default tier)
- Curve overlay element on the Stereo Image face, freehand → nodes, node edits, layout per the sketch
  (`docs/plans/SI_sketch.png` if present, else the Face bullets above), presets (Init, a few useful curves: "Bass
  centre, highs wide", "Alternating bands").
- Tests through real window dispatch (ui-tests rule): paint a stroke → nodes + one undo step; node drag / delete /
  add; Scale mirrors; golden of the face. No playback suites.

## SI.4 Compact Phase Scope, slider markers, lane cables (user 2026-12-07; verification: A/B views tier, C `-Affected -Slow`)
- **A. Compact Phase Scope in the Stereo Imager** (user: "way way smaller … just show from +3 to −inf, compress that
  range a lil bit … vertically like 1/3 the space it does now"): a compact option of the `phasescope` element (not a
  change to the stand-alone Phase Scope module): one strip about a third of today's height, y axis +3 dB at the top to
  −inf at the bottom on a compressed (warped) scale, minimal labels (+3, 0, −inf), SET / FREEZE chips only if they
  still fit without covering the trace (else in the right-click menu). The panel shrinks by the freed height.
- **B. Slider markers**: small dots / ticks beside the Scale and Wide grooves at +100 %, 0 % and −100 %, and at 0 on
  Pan. A general slider style (list of marked values), as the VCA dial's ticks precedent if one exists.
- **C. Lane (plural / Matrix) cables**: on an N-lane cable the module must process every lane (each lane its own
  stereo pair through EQ → Wide → Pan with the shared settings, lane values / spread where the general mechanism
  gives them) and output N lanes; today it collapses to 1 lane. Read how the lane-capable stock modules do it
  (Q?-FD.5-b "which modules are stereo-only on a lane cable", Q?-FD.9-a/-b, FD.10 lane pages) and what stops this
  one: the `convolve` atom is "global context only" (Q?-CV.1-b) and `widen` is 1-lane-only (SI.1 note). Make the
  atoms lane-capable (N engines / states prepared off-thread, one shared FIR design) rather than special-casing the
  module; the Convolution Reverb gains the same if it falls out. Displays: follow the lane-page mechanism the other
  analyser elements use (sum, or the selected lane's page). Tests: N = 4 lane cable in → 4 lanes out, lane k equals
  the 1-lane module run on lane k alone; interpreter == JIT; a test_parallel scenario; RtScope.

## SI.6 The Phase Scope as a spectrum (user 2026-12-24; views only; verification: the views tier)
- User: an option that shows the spectrum of the sound "and the portions that are going to get deleted via the phase
  interference are marked in a different colour", red past 6 dB; the Phase view shows 100 % everywhere but at the one
  opposite-phase sine, and that other information is not needed.
- Option `view` (Spectrum, the default / Phase, the drawing before), in the settings' DISPLAY tab and in the compact strip's
  right-click menu. Analysis: the same points (dsp::CrossSpectrum), the level with the Spectrum's ballistics (25 / 350 ms).
- **What is drawn.** S = (|L|² + |R|²) / 2, M = |(L + R) / 2|², loss = 10 log10(M / S) = monoDb − 3.01 dB ≤ 0; S − M is the power of
  the side. The bright line is M, the spectrum of the sound in mono (user, on the first picture: it "should show the dip going down
  in the spectrum, basically showing what it'll look like if made mono with the red carved out of it"): blue, filled below, down to
  the floor where a frequency cancels. M … S is the bite: clear without loss, amber, red where the loss is past `warn` ("Red past a
  loss of", −6 dB: the old −3 of the monoDb scale), changing over 1 dB about it with the columns cut in at the exact crossing; a
  thin line at S over it.
- The hover gives the two levels, "stereo -47 dB" and "mono -82 dB", as the axis reads; the figure at the left is the whole sound's
  loss, "-0.8 dB in mono".
- Tilt 4.5 dB/oct about 1 kHz and ceiling 0 dB as the Spectrum's; the level loses the width of its point's band (the points sum
  bins: noise would rise 3 dB an octave above 870 Hz). The loss is not touched by either.
- The strip is 70 high, not 50 (panel 300 × 312): 6 dB are 4.4 units of its plot, 2.9 at 50.

## SI.7 Mono Low / Mono High (user 2026-12-24; DSP + document + face; verification: `-Affected -Slow`, the ship link of pq_bench_dsp)
- User: "a little node that you drag up from the bottom of the stereo image diagram, and that monos the signal below that point; or
  from the top, the inverse".
- **Sound**: the native atom `side_band(xL, xR, lo, hi)` (pq/dsp/atoms.h "Stereo", kernels_side_band.cpp): Linkwitz-Riley, 24 dB/oct,
  no latency: the side through the high-pass at `lo` and the low-pass at `hi`, the mid through the all-pass each pair sums to. LAST
  before the two displays, so what Wide, the curve and Pan make below the point is mono too. Off at 20 Hz / 20 kHz: the input's bits,
  nothing computed. Within half an octave of each other the side fades out as well; met or crossed (by modulation) the output is mono
  exactly.
- **Why LR4 + all-pass**: a filter on the side alone turns the side against the mid, and a hard-left sound leaned right by up to 15 dB
  (24 dB/oct) or 3 dB (12 dB/oct) near the cutoff; with the mid turned along the two stay in phase and it never changes sides.
- **What that costs**: while a filter is on the mid keeps its level at every frequency but not its phase (180° at the cutoff), so not
  the input's waveform. The module's Mix below 100 % lets the dry side back in and, against the turned phase, colours the sound a
  little around the cutoff.
- **On, off**: a filter fades in at its cutoff over 60 ms (s-shaped, mid and side by one factor), a cutoff that is on glides by two
  one-poles of 10 ms. 5 ms was not enough for the mid: when Mono Low jumped from off to 200 Hz, a 100 Hz tone splattered at -15 dB of
  itself, and at -1 dB with the cutoff swept up from 20 Hz (now -51 dB; models).
- **Document**: value blocks Mono Low (20 Hz) and Mono High (20 kHz), roles `MonoLow` / `MonoHigh`, one octave law 20 Hz … 20 kHz;
  automation, modulation, lanes and Reset by the general mechanisms.
- **Face**: element kind `monoedge` (views/panel/mono_edge.h), two of them over the pan curve. A flat tab at the middle of the image's
  bottom / top edge; only the tab takes the mouse. Its line, a tint over the mono part, "MONO 120 Hz" beside it. Shift fine,
  double-click off, right-click the control's menu, one undo step a drag. By hand they stop at each other.
- **The curve's picture**: with one of them on the pan curve's bright line shows what comes out (`dsp::sideBandGain` on the side of
  each frequency's source), so it runs into the centre in the tinted part; the drawn curve goes on there dimmed, with its nodes.
