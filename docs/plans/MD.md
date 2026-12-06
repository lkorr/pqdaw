# MD: modulation depth on cables (user 2026-12-05; design approved the same day)
"When applying an envelope or some lfo or modulation to a knob, you should be able to adjust the range and magnitude etc
of the knob relative to the size of the knob just like how it works in serum and general synths; so there's effectively
like a hidden vca applied when modulating stuff with a simple ui. You can control the values whenever you click on the
cable connecting to it or the module that touches it, which will show the highlighted modulation range, and allow you to
change that range thru normal means that is correctly normalized for the size of the knob. You should be able to set a
simple toggle as well using normal synth hotkeys for making it a bipolar modulation or unipolar … modulation should be
much easier with this all applied, not requiring a vca for every little thing and it'll be autonormalized bc some things
are whacky rn like envelope just maxes out at almost every single value when applied to a knob."

Replaces TX.patching's "a wire adds its value in the target param's own units; scaling is the patch's job" (SPEC §15
2026-11-01) for cables into KNOBS (real params). No migration (no user projects): old Add / Travel / Units wires into
params become Depth wires (or Raw, below) however is simplest; delete the dead laws.

## MD.1 Depth wires: model, lowering, normalisation, UI (document + lowering + views) 👁
- **Law** (a new WireLaw, the default for every new cable into a param): in the target's knob position (0..1, before its
  curve, as GU.1's position add), `position = clamp(knob + Σ depth_i · n_i(source), 0, 1)`; wrap / signed curves as GU.1.
  `n_i` normalises the source by its DECLARED RANGE: every output declares its natural range and polarity (envelope
  0..1 unipolar, LFO −1..1 bipolar, velocity / gate / pressure 0..1, Math / audio outputs: declare what they can, else
  ±1). Polarity per wire: **unipolar** maps the source's range to 0..1 (the modulation pushes one way from the knob, 0 →
  depth), **bipolar** to −1..1 (swings both ways around the knob). A new wire takes its source's natural polarity and
  depth 0.5 (sign: up). depth ∈ [−1, 1] (negative inverts). Per-voice sources into per-voice targets stay per voice;
  reducers as today. Depth and polarity are runtime params (a drag = param writes, no recompile; SW.3's rule: never a
  patch default).
- **Raw** (user's choice: "depth default, raw opt-in"): a per-wire toggle in the cable's menu, adding in the knob's own
  units exactly as today's Add law (keytracking Hz into a cutoff, FM). Cables into audio / signal INPUTS (an audio in, a
  meta module's FM / phase input, gates) stay raw and have no depth.
- **UI**: click a cable or the module at its source → every knob it reaches shows its modulation range as a coloured arc
  on the knob (from the knob value to value + depth in travel; bipolar: both sides), on the circuit faces, opened panels
  and the Device view. Drag the arc / its end handle to set depth (normalised to that knob's travel, the knob's own drag
  law and fine modifier); a normal knob drag still moves the base. Polarity: Alt+click on the arc toggles (also in the
  cable's context menu: Unipolar / Bipolar / Raw / Invert / Reset depth). Several cables on a knob: each its own arc
  (colour per source), the selected one on top. Hover help in the status bar (FD.13's mechanism, if merged; else a
  status line) names source, depth and polarity. Undo: one step per drag / toggle.
- **Lanes**: a depth wire into a lane module adds per lane after FD.11's lane value (per-lane depth not in scope).
- **Tests**: the law (unipolar / bipolar / negative / clamp / wrap; envelope at depth 0.25 into a 20 Hz–20 kHz cutoff
  sweeps a quarter of the knob's travel, not the whole range); declared ranges for the stock sources; Raw = today's Add
  exactly (render identical to the pre-change Add on a keytrack patch); depth / polarity edits compile nothing; gestures
  through real window events (select cable → arcs; drag arc sets depth; Alt+click toggles; menu items; undo) at three
  zooms; goldens for a knob with a unipolar, a bipolar and two stacked ranges.
- Verification: document model + lowering + views → `-Affected -Slow` (lowering changes renders), + the ship
  pq_bench_dsp link. Update ARCHITECTURE / model.h "Modulation wires" in the same commit.

## MD.4 Range rings on every automatable meta-module param (user 2026-12-05) 👁
User: "the lfo modulator curve thing also needs to work for the delay slider and frankly any param that is automatable
on a meta module, period. it doesnt work on delay slider rn and we need it to function on everything". MD.2/MD.3 left
gaps (discrete controls, Noise / Sampler / analyser faces, EQ handles, the tempo slider) and the Delay's time slider
(ruler slider rich element) has none. Every control on any meta-module face / panel that drives an automatable param
gets the shared depth ring (depth_arcs.h): drawn when a Depth cable drives it, drag = depth, Alt+click = polarity,
a cable drop target. Test: enumerate every meta module in the device library, every automatable param shown on its
face, wire an LFO into it at depth 0.5 by real dispatch, assert a ring is drawn and a ring drag changes the depth
(zoom 1 / 2). Discrete params: the ring shows the stepped range. Verification: pq_tests_views (+ playback only if the
lowering changes).
