# SL: Stereo lanes (user 2026-12-07: "each lane should be a stereo signal, not mono sent to left and right. make that an option on the matrix, a button toggle; stereo or mono split l/r" · "EQ should accept it just fine … parallel lanes of eqs … same with compressor, limiter, etc.")

Design restated to the user 2026-12-07 and accepted with the addition that every stereo module runs per lane.
Supersedes SI.5 and Q?-SI.4-a (the "pairs" question: answered — a stereo lane is the pair).

## Design
- **Representation.** A lane cable stays a plain cable of W channels. New cable-wide flag **stereo lanes**: lane k is
  the channel pair (2k, 2k+1) = its L / R; W = 2N. Mono lanes (today): lane k = channel k, W = N. The Lanes module's
  L, R, L, R … layout and Merge's evens → L / odds → R fold-down are already right for both.
- **Flag.** A group setting on the lane modules (like `lanes`), set over the whole cable in one undo step by
  `ops::setLaneStereo` modelled on `setLaneCount` (`laneCableModules`). Width cannot tell 8 mono lanes from 4 stereo
  lanes: the document's cable walk reports a conflict when the two kinds meet (visible refusal, as for a width clash).
  `LaneWidths` reports lane count + the flag; everything that says "lane k" goes through one helper
  (lane → channel list), no scattered `/ 2`.
- **Toggle.** A two-cell button "Stereo | Mono" on the Matrix panel (default Mono = today). Toggling keeps the lane
  count N and doubles / halves the channels (8 mono → 8 stereo = 16 channels, ≈ 2× CPU). Stereo lanes: N ∈ {2, 4, 8}
  (16 channels max, as now). The N chip shows lanes, not channels. The same toggle appears wherever the N chip does
  on the other lane modules if the chip element makes that free; the Matrix is the required place.
- **Matrix in stereo mode.** The same N × N mix on the L channels and on the R channels (butterflies on
  (2i+c, 2·partner(i)+c), c ∈ {0, 1}); L never mixes into R. Delays: the same time for L and R of a lane. Mask, Guard,
  Stages, Smear unchanged in meaning. The mono-lane sign tuning (BR.N / BR.T, the 4-lane pairing) exists to bring a
  Lanes-spread L / R pair back the right way round — in stereo mode use the plain orthogonal butterfly and check
  energy preservation and that a hard-left input stays on the left. Routing view (`matrixroute`) draws N lanes.
- **Per-lane features index lanes.** Mask bits / dots, lane values + tabs (FD.10 / FD.11), Spread column (FD.12,
  LV.1), Spread module, Scatter, Pack / Unpack jacks (stereo jacks in stereo mode: a stereo cable gives both
  channels), response displays: lane k's value goes to both of its channels.
- **Every stereo-bound module runs per stereo lane** — one general mechanism in the lowering, no per-module table:
  a group that is bound to stereo today (declares `stereo_in`, or is bound by its `channel` 0 / 1 picks: Compressor,
  Limiter, Envelope Follower, EQ in L/R and M/S mode, Utility, Stereo Imager, Convolution Reverb, …) and is reached
  by a **stereo-lane** cable is instantiated once per lane on that lane's pair, outputs packed back to 2N channels.
  Instances share settings (lane values where the group's controls have them) and keep separate state. On a
  **mono-lane** cable they stay refused, text: "N mono lanes into a stereo input: switch the lanes to Stereo, or
  merge them first". Element-wise modules keep running per channel (already right).
  - Slot-resource atoms (`convolve`: the engine is the SampleSlot's) need per-instance state over ONE shared
    prepared resource (shared read-only IR partitions / spectra, per-lane history), prepared off-thread; the link
    learns the instance count from the compile. Memory must not scale as N × IR length.
  - Latency: every instance reports the same; the group's latency is one instance's.
  - Analyser taps inside a replicated group (the Imager's displays): show the lane page the lane-tab mechanism
    selects, else the sum.
- Out of scope: the Reverb's inner lanes (its own N, inside it); mixers (still StereoOnly → refuse).

## SL.1 Flag, lane indexing, Matrix stereo mix (document + lowering + Matrix; verification `-Affected -Slow`)
- Flag + `setLaneStereo` + conflict check + lane → channels helper; mask / lane values / spread / scatter / Pack /
  Unpack / Lanes / Merge / Spread module lowered per lane; Matrix Mix / Delays builders for stereo; the Matrix panel
  toggle (plain; SL.2 does the per-lane views); refusal texts. ARCHITECTURE "Lane cables" section.
- Tests: Lanes(stereo, N = 4) → Matrix → Merge: hard-left noise in → right out silent (≤ −120 dB), energy preserved
  (± 0.1 dB) for Stages 1…4; L and R of a lane get identical delays; mono mode bit-identical to before (existing
  tests untouched); a lane value / mask / spread on lane k hits channels 2k and 2k+1; toggle keeps N, one undo step,
  whole cable; mono cable meeting stereo cable is refused; interpreter == JIT; a test_parallel scenario.

## SL.2 Views: lanes are lanes (views; after SL.1; 👁; `pq_tests_views` default tier)
- Lane tabs / pages, Spread column, mask dots, response displays, `matrixroute`, the N chip count stereo lanes.
  Real-dispatch tests: toggle on the Matrix panel; tab k edits both channels; dots = N. Goldens: Matrix panel (moved
  on purpose), one stereo-lane rack.

## SL.3 Stereo-bound modules per stereo lane (lowering + convolve; after SL.1; `-Affected -Slow` + ship link)
- The general replication in the lowering; shared-resource / per-instance state for `convolve`; refusal text on
  mono lanes. Closes SI.5.
- Tests: for Compressor, Limiter, EQ L/R, EQ M/S, Stereo Imager (curve on, Wide ≠ 0, both phase modes),
  Convolution Reverb: N = 4 stereo lanes in → lane k out equals the plain stereo module run on lane k's stereo
  signal alone (float tolerance); a lane value on lane k changes only lane k; interpreter == JIT; RtScope;
  test_parallel scenario; convolver memory for N = 8 ≈ one IR + 8 histories (asserted).
- Bench (ship): Stereo Imager and Compressor on 8 stereo lanes vs 8 separate modules.

## SL.4 Spread past 0 inverts (user 2026-12-08: "dragging it one way spreads the values over a region, but if i drag it the other way down to 0 and past that it should invert"; views + one op; `pq_tests_views` + `pq_tests_document`)
- Storage and lowering already allow lo > hi (= lanes in reversed order). Remove `if (lo > hi) swap` in
  `ops::setLaneSpread` (edit_lanes.cpp) and let the shared spread drag (`ValueElement::spreadBegin / spreadMove`,
  panel/elements.cpp) cross zero width instead of collapsing / clamping, for the symmetric drag and the Ctrl one-end
  drag. Comments that say lo ≤ hi; hover text shows the direction (e.g. "−20 % … +20 % (reversed)").
- Every element using the shared gesture gets it (knob, slider, number, XY, arc, tempo slider, EQ node bar).
- Tests (real dispatch): drag out, back through 0, past it → lane order reversed (ticks and the lowered per-lane
  value), one undo step; Ctrl one-end crossing.

## SL.5 Per-lane DATA for meta engines: Stereo Imager curve + Scale per lane (user 2026-12-08: "draw unique curves to each … apply a spread to the scale"; document model change — design restated to the user and accepted 2026-12-08)
- A meta engine's DATA record stays the All record. New: optional whole-record lane overrides on the instance
  (lane i → record), and per-field lane offsets + spread for numeric data fields stored in the instance's settings
  with the value-block naming (`<field>__l<i>`, `<field>__sp_lo/hi/shape/seed`), resolved per lane exactly like a
  value block (`clamp01(All + spread_i + off_i)` in the field's knob space). One general mechanism: any data knob
  (Imager Scale / Boost, Convolution prep knobs) gets lane tabs + spread; any data-editing face that reads the shown
  lane can edit a lane's record.
- Instance k of a replicated group (SL.3) gets lane k's resolved record; the link prepares per instance off-thread
  (`MetaSlot` learns its instance), identical records share one kernel through `ConvKernelCache`.
- Stereo Imager face: on lane tab k the curve editor edits lane k's record (first edit copies All's curve into it);
  All's curve drawn as a faint ghost behind it; lanes without their own curve follow All; the lane-tab "own values"
  mark, Reset lane / Copy lane to All include these overrides; `setLaneCount` / Stereo ↔ Mono drops lanes that no
  longer exist (as value-block lane values do).
- Tests: per-lane curves → lane k's rendered output equals the plain module with that curve; Scale spread Even over
  4 lanes → lanes get the expected scales; undo per gesture; JIT == interpreter; the panel through real dispatch.
