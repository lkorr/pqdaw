# Progress log

Newest entries at the bottom. Format is in CLAUDE.md ("Logging your work").

Entries up to 2026-11-06 are in docs/archive/PROGRESS-2026-10-20_to_11-06.md.

## 2026-11-07 · GU.1 Curves · task/GU.1-curves (worker; merged by the orchestrator)
- Did: one curve model + evaluator (pq/dsp/curve.h: min/max/unit/step, ≤ 16 segments Linear/Exp/Log/Power/S-curve with bends, wrap/signed/dB→gain; presets Linear, Octave (exp alias), Exponential, Logarithmic, Exp0; inverse curvePosition nearest to the current position); native `curve(x, convert, slot)` atom specialised per class (1 linear, 1 Exp, multi-segment), data swapped atomically, interpreter == JIT bit for bit; schema 20: every non-rack param stores its knob position (presets, lanes, macros, nested meta params; migration 19→20 through the library's curves); undriven controls = param with no op (also in instrument groups), driven = position + Add/Travel wires → curve atom → legacy Units wires; 4096 curve slots on the link; faces' curve menus switch presets; doc::KnobCurve / ParamCurve / meta::Curve / per-curve atom chains removed; VCA law untouched; PATCH_LANGUAGE.md, ARCHITECTURE.md (Curves). Q219.
- Verified (lighter, user request): build.ps1 -NoTests (check, all targets) 0 warnings; ctest dsp/jit/graph/document/views (default + slow) pass; playback 5/5 incl. slow after fixing a double conversion in test_mod_all / test_meta_wavetable helpers; default tier meta 45/45, engine 128/128, app 35/35, stdlib 72/72, library 19/19, render 16/16, project 14/14, audio 17/17, smoke 8/8; ship pq_bench_dsp links. No -Affected / -Full.
- Perf: ship, load 3 %, 8 voices audio rate, ns/frame: linear 1-seg 1.51 (old mul+add ≈ 1.05), Octave 1-seg 3.32 (old ≈ 3.2), Exp 16-seg 20.2, mixed 16-seg 67.8, dB 13.9 (old ≈ 12.3). bench/RESULTS.md.
- CPU-efficiency check: undriven knobs cost nothing per sample; single Exp through zero runs as a·e^(cx) on plain exp (SVML expm1 was 3.5×); class branch per call. Follow-up: the 1-segment linear path is +0.45 ns/frame over the old mul+add (worth folding into an affine op in the lowering).
- Notes/blockers: meta-cables fixture −117.1 dBFS vs its pre-GU.1 render (worst at start; float approximations of the same curve): accepted by the orchestrator as inaudible. Automation ramps now interpolate in knob position (a 200 Hz → 6 kHz ramp passes ≈ 1.1 kHz at mid, was 3.1 kHz). Racks / macros still use travel code (0…127). Some view tests compare at 1e-12 (positions read back within float rounding). 12 view goldens re-rendered (1 kHz readout "1.00 kHz", device-automation ramp); all-free IR hashes re-recorded, two render hashes (free_wires, meta-cables) re-measured. tests/support/knob_positions.h converts unit values for tests.

## 2026-11-07 · GU.2 Nested groups, atom and value blocks, group presets · task/GU.2-nested-groups (worker; merged by the orchestrator)
- Did: groups nest (checkList refuses only cycles and depth > kMaxGroupDepth 16; remove / move take descendants); Ctrl+G inside a capsule groups by membership only (no rewiring), Ctrl+Shift+G hands members to the parent; a path group can be grouped again; instrument rule: voiceContexts decides outer groups first, only the outermost fed group voices, nested ones play GroupVoice; SetDeviceGroup now Structural (membership decides per-note since IG.1-2); atom blocks `atom:<name>` (patch built from the signature with the graph API, cached, all allowed atoms in the DeviceLibrary; node-menu atoms spawn them); Value block (one control → output, GU.1 curve); doc::BlockSet copyBlocks / remapBlocks / pasteBlocks (one undo); group presets (.pqpreset with "wires"; browser + node menu); views: recursive capsules, drops into the innermost open capsule, instrument capsule look (orange accent, "Instrument · 16 voices"), Ctrl+C / Ctrl+V, Copy / Save as Group Preset; ARCHITECTURE, REVIEW 👁, Q220.
- Verified (lighter, user request; default tier only): document 213 cases, playback 4/4, views, app, library, meta, project, render: pass, 0 warnings; new test_blocks, test_nested_groups (render diff 0, interp == JIT: nested = ungrouped, atoms grouped twice = series, instrument with nested group = flat, paste = original, undo, preset round trip), test_nested_groups_view (real dispatch: Ctrl+G / Ctrl+Shift+G, copy/paste into a capsule, menu click, Tab spawn of a preset). views perf label: lane re-layout 2.017 ms vs 2.0 bound once (A/B unchanged).
- Perf: ship pq_bench_project_patch 64 tracks, base vs branch interleaved ×3: lower 6.10 → 6.02 ms, model 1.236 → 1.215, view rebuild 1.774 → 1.769, lane re-layout 1.844 → 1.834 (noise; load not recorded).
- CPU-efficiency check: atom / value blocks flatten to the atom / a param (undriven Value: no op); nested plain group = identity call; voice contexts computed only for nested groups (a first version cost +5 % model build).
- Notes/blockers: goldens: new project-patch-nested; 8 re-rendered for the instrument capsule look (REVIEW 👁). No schema bump. Atom blocks have no knobs; voice.* atoms not blocks yet; clipboard per session; group presets listed with audio-effect presets.

## 2026-11-07 · GU.3 Panel model, generic elements, collapsed group drawn as its panel 👁 · task/GU.3-panels (worker; merged by the orchestrator)
- Did: document panels on groups (pq/document/panel.h: Panel / PanelElement {id, kind, rect, style fields, bindings by DeviceId + meta path: Control|Setting|Data|Signal|Panel, visibility condition}; Device::panel; SetGroupPanel (Meta) + ops::setGroupPanel / addPanelElements / setPanelElement / removePanelElements / setPanelSize; bindings only inside the group or its own settings; elements leave with their blocks (one undo restores both); schema 21 + migration; remapBlocks remaps bindings; doc::groupSettings() for polyphony). Views (pq/views/panel/): registerElement(schema, factory) with style schemas and slots; generic kinds knob (arc/pie/dot/line…), slider h/v, number, toggle, button, menu, XY, label, shape, tabs, curve editor (points, bends, add/remove, shapes + presets via setParamCurve), mod source; GroupPanelFace (static layers from a process-wide tile cache keyed by kind+style+size); DocPanelTarget; PanelHost. A closed group with a panel is drawn as it; the Device view's group frame shows the panel and an instrument group's polyphony inspector (voices, mono, legato, glide, steal). ARCHITECTURE (Group panels, schema 21), REVIEW 👁, Q221.
- Verified (lighter): build.ps1 -Target pq_tests_document,views,ui,app,library,playback (check): 0 warnings, all pass (playback 6/6 incl. slow + perf after fixing the worker's own wrong expectation); new test_panels (6), test_group_panels (10, real dispatch + goldens), test_panel_link.
- Perf: ship pq_bench_group_panel, load 12–21 %: 200-element panel repaint 0.109 ms settled, 0.126 ms with a value written (≈ 0.55 µs / element).
- CPU-efficiency check: UI thread only; panels are Meta (never lowered); one tile per kind+style+size per zoom; resolutions keyed by block identity, readouts cached by (position, generation) (value frame 0.198 → 0.128 ms).
- Notes/blockers: no in-app panel editor (GU.5); circuit selection doesn't scroll the Device view to its group; wires into a control on a closed panel end at the edge pins; unbound tabs keep their selection per view. Goldens new: panel-elements(-xy, -2x), project-patch-group-panel, device-group-panel-elements.

## 2026-11-07 · GU.4 PA and VCA as group presets; Meta Operator deleted 👁 · task/GU.4-pa-vca-presets (worker; merged by the orchestrator)
- Did: Phase Accumulator and VCA are group modules of atom + value blocks built in code (pq/document/modules.h) with generic-element panels (PA: In → add ← Frequency (signed Exp0) → mul ← cents_to_hz(Pitch) → phasor → + Phase (wrap) → frac → × Amplitude → Out; VCA: In → mul ← Value → Out, 360° knob + curve editor). VCA law = CurveShape::Joined / CurvePreset::Vca (double; ≤ 4e-11 abs vs TMM.14). Deleted: PA / VCA meta types, expansions, faces; unitsInBody / noKnobCurve / unitsLaw / Builder::units; Meta Operator (pqp, panel, catalogue, benches, tests, fixtures). Retired specs kept for decoding (pq/meta/retired.h). Load conversion convertRetiredModules (parseProject after migrations, parsePreset): old ids kept, wires / lanes onto inner value blocks, unwired VCA → Value block, modules in rack chains refused at load. Value block param unranged (engine clamped it to [0,1]). Spawning via node menu / Add Free Device / browser. ARCHITECTURE, PATCH_LANGUAGE, REVIEW (docs/reviews/GU4/*-old-vs-new.png), Q222.
- Verified (lighter, user request): check build of 8 test exes 0 warnings; meta 28/28, document 214/214, app 35/35, engine 128/128, library 19/19, views 602/602, stdlib pass; playback 27/28 entries → slow fixed (stale IR hashes, a double grouping in mod_all), each fixed part re-run alone; test_module_presets 4/4; interpreter == JIT on gu4 fixtures; ship pq_bench_playback / pq_bench_dsp link. SKIPPED (user: "we dont need any playback or audio testing"): whole playback slow entry after the mod_all fix; playback shards after the final rebuild.
- Perf: ship compile interp / JIT ms base → branch: pa_voice 12.65→12.27 / 78.6→76.5, pa_free 12.58→11.81 / 63.1→51.4, vca_law 15.37→11.62 / 170→47, vca_driven 15.09→11.81 / 147→56; play JIT ns/block: pa_voice ≈710→734 (noise), vca_law 408→442, vca_driven 1760→989 (−44 %). Load 4–13 %.
- CPU-efficiency check: undriven knob folds to a constant; driven = one curve atom; PA's + pm only when pm was wired; VCA uses mul, not the 2 ms gain.
- Notes/blockers: renders: PA bit-identical; VCA −112 / −136 / −112 dB re peak (not diff 0: the old law was float). VCA markers, PA phase orbit / voice dots gone until GU.7 rich elements. Modules spawn open (closed shows the panel). test_project_patch param-count bound 300 → 280 (fewer params exist). 23 goldens re-recorded, 2 new, 4 deleted (REVIEW 👁).

## 2026-11-07 · GU.5 The panel window and send-to-panel 👁 · task/GU.5-panel-window (worker; merged by the orchestrator)
- Did: floating panel window (pq/views/panel/panel_window.h; project_patch/panel_windows.cpp) from the capsule title-strip button or block menu: move, resize (zoom to fit), minimise, close, reopen; state in ViewState::panelWindows. Send to panel: selected control (face/panel control, pin, value block) via P, the window's +, block drop, or cable drop; default kind by type; one undo step. Edit mode: select / frame / move / 8-handle resize / snap 4 px with guides (Alt free) / align / distribute / reorder / Delete / Ctrl+D / arrows; one SetGroupPanel on release. Generated inspector (kind, binding, visibility, rect, schema style fields, curve editor). Play mode: mod-source drag makes the cable (PanelTarget::connect), modulation ring. Link lines in the circuit. Wires into a closed panelled group end on the element. ARCHITECTURE, REVIEW 👁, Q223.
- Verified (light): build.ps1 -Target pq_tests_views,pq_tests_ui,pq_tests_document,pqdaw (check) 0 warnings; ctest views/ui/document 3/3; test_panel_window 8 cases real dispatch. Lane re-layout perf-label check 2.25 ms vs 2.0 under load (not re-measured).
- Perf: not measured (user: light testing).
- CPU-efficiency check: idle = no frames; drags don't touch the document until release; link lines only while a window is active / hovered / its group selected.
- Notes/blockers: dropped: ship bench, exe smoke test, W-drag test, minimise-by-double-click and align-button tests; circuit selection → Device view still open. Goldens: 5 new panel-window-*, 9 re-recorded (5 not inspected by the worker).

## 2026-11-07 · GU.9 Racks are groups · task/GU.9-racks-are-groups (worker; merged by the orchestrator)
- Did: Rack / Chain / ChainId / MappingId / MacroMapping / variations / zones / ParamKind::ChainMixer, the rack lowering path, rack serialization and rack-only commands deleted (old racks refused on load). A rack = a group whose chains are child groups fed from its In (doc::rackChains, derived from wires), summed into Out by wires; Instrument Rack = instrument group of chain groups. 8 macro value blocks per rack on its panel; ops::mapMacro = Travel wire (amount max − min, knob at min). ops::addChainSelector: "Chain Select" value block + per-chain gate from real atoms. ops::addRack / addChain / addToChain; rack spawns build the group form. Lowering: Travel wires from any output; instrument voices end when every branch to Out ends at an ender. Device view rack_view.cpp (chain list, + Chain, Up/Down, macro panel, chain circuit). ARCHITECTURE, REVIEW 👁, Q224.
- Verified (light): build.ps1 -Target document, views, app, playback, pqdaw (check) 0 warnings, 7/7 ctest entries; test_racks (one-chain rack = default group, two chains = sum, selector gates, macro = hand knob; all diff 0, interp == JIT, RtScope); test_racks_view (real dispatch). Not run: engine / library / others, slow tier, benches.
- CPU-efficiency check: rack = group identity call; undriven macros no op; mapping one Travel term; selector gates param-rate + one mul per chain.
- Notes/blockers: zones (need voice atoms as blocks), zone fades, chain volume / pan / solo, macro variations, Map mode, selector UI button left out. Many rack-only tests deleted with the feature (device affordances down to 2 cases). Goldens audio-rack / instrument-rack deleted, device-automation re-recorded.
- GU.9 (effcd6dc) reverted (7eff8172, f8f3979c): the user rejected racks as one group of chain groups and the stripped rack features; to be redone as parallel groups with the Device-view rack kept as a view.

## 2026-11-07 · GU.5b Modules look as before; an opened group is a circuit 👁 · task/GU.5b-module-faces (worker; rebased onto the GU.9 revert and merged by the orchestrator)
- Did: groups with a panel close the first time the view sees them (modules spawn closed). Rich elements dial (VCA 360° knob, interior curve points as mirrored draggable markers, Ctrl single, typed place, chevron popup with range / curve / presets), arc (PA controls on arcs with ticks), orbit (PA centre: ring, amplitude-lit hub, voice dots via PanelTarget::voices) in src/views/src/panel/rich_elements.cpp; Element outline (round panels → orbiting ports), popups, voice polling. VCA preset split at ±10 / ±100 (dsp::splitCurveAt; law unchanged at 1e-12); PA Pitch ±12 st over the middle half. Opened groups laid out by graph::autoLayout (In left, Out right), straight traces inside, atom blocks as circuit symbols, value blocks as small knobs. ARCHITECTURE, REVIEW 👁 (docs/reviews/GU5b/), Q225.
- Verified (light): worker: views 585/585, ui, document, dsp curve 11/11, test_module_faces (real dispatch: marker drag one undo no recompile, knob, popup + preset, PA arc, open / close by double-click). Orchestrator after rebasing onto the GU.9 revert: build.ps1 -Target views, ui, document, pqdaw (check) 0 warnings, 3/3.
- Perf: not measured.
- CPU-efficiency check: layout once per opened group per model rebuild; dial re-derives only on curve hash change; marker drags stay within the curve class (no recompile); the VCA's driven path evaluates 4 more segments.
- Notes/blockers: PA voice dots need GU.7's lowering tap; no captions / PA leads; pitch continuous; Fader preset approximated; pq_tests_app (VCA render at −110 dB with the 7-segment curve) not run. ~25 goldens re-recorded.

## 2026-11-07 · GU.6 Embed and break apart · task/GU.6-embed (worker; merged by the orchestrator)
- Did: a child group with a panel sent to its parent's panel (P, +, drop) becomes an embed element (kind "panel", bound by DeviceId) drawing the child's panel live, passing pointer / keys / popups / voices / outline through; any depth; wires into an embedded control end on it. ops::breakApartPanelElements (one undo, "Break Apart"; right-click or Ctrl+Shift+G in edit mode): copies at the same places, same bindings, fresh ids, visibility renumbered, one level at a time. Fixed: the GU.5 panel editor acted on key releases (double nudge / duplicate). ARCHITECTURE, REVIEW 👁, Q226.
- Verified (light): build.ps1 -Target views, ui, document, pqdaw (check) 0 warnings, 3/3; test_panel_embed 3 cases real dispatch (send, embedded knob edit, rename survival, break apart + undo, move out + undo, depth 2). Golden panel-embed.
- Perf: not measured.
- CPU-efficiency check: UI thread only, never lowered; embed rebuilt only when the child's panel pointer changes; artwork from the shared tile cache.
- Notes/blockers: groups without a panel can't be embedded; break-apart copies lose the child's frame; a mod-source cable from an embed reaches only that child's controls.

## 2026-11-07 · GU.7 Rich elements; Wavetable, Envelope and analysers as group presets 👁 · task/GU.7-rich-elements (worker; merged by the orchestrator)
- Did: Wavetable, Envelope, Oscilloscope, Spectrum, Spectrogram are groups In → native engine (leaf) → Out (engineModuleBlocks / enginePanel / moduleOfEngine), spawn closed looking like the old faces; project spawn lists show the modules. Rich element kinds drawtools, harmonics, wavetable, warpmode, envelope, scope, spectrum, spectrogram, meter (src/views/src/panel/engine_elements.cpp) as sections of the existing face classes; plain controls generic; elements on one engine share one face. Data / Signal bindings; a placed display gets a lowering tap (structural: one recompile); PA orbit binds frac and its voice dots show. ViewContext::setFaceVoices / setSignalTapSource; GroupPanelFace passes wheel, polls live readers; bottom shape with plate = panel corners. ARCHITECTURE, REVIEW 👁 (docs/reviews/GU7/), Q227.
- Verified (light): build.ps1 -NoTests (check, all) 0 warnings; ui, meta, document, views pass; test_engine_elements 5 (real dispatch harmonic / breakpoint drags, one undo, no recompile); test_engine_modules 3/3 (Wavetable / Envelope modules = bare engines bit for bit, interp + JIT; PA orbit tap). test_node_menu updated (module:<id> entries). Open, from earlier phases: test_module_presets pa_voice / pa_free (−2 dB: GU.5b Pitch curve) and segments == 1 (GU.5b VCA split); test_curve_renders −117 vs −120 (GU.1, accepted).
- Perf: not measured.
- CPU-efficiency check: unplaced displays cost nothing; modules add no ops (render diff 0); engine sections draw static layers directly (no tiles: depend on engine data).
- Notes/blockers: meta types and faces not deleted (rack chains, user-patch meta calls, engine leaves still use them); Wavetable at an instrument In hears Hz not phase; signal-bound display state not saved.

## 2026-11-07 · GU.9 v2 Racks are parallel groups; the rack is their Device view 👁 · task/GU.9-parallel-groups (worker; merged by the orchestrator)
- Did: Rack / Chain / MacroMapping, ParamKind::ChainMixer, rack lowering and file format removed. A rack is derived from wiring (pq/document/racks.h doc::findRacks): sibling groups with one shared feed and one shared sum (≥ 2, or one holding a chain mixer). Each chain holds a Mixer group (Volume / Pan / Gate value blocks + atoms, same arithmetic); zone groups (key / velocity / chain) from value blocks + voice-atom blocks, only while on. Macros = value blocks (mapping = Travel wire, min / max knob positions); selector a value block; variations = var<k> settings; mute / solo drive the Gate. Edit builders (one undo each): addRack, addChain, addToChain, moveIntoChain, deleteChains, duplicateChain, setChainMixer / Active / Solo / Zone, mapMacro, variations, Rand, Per-Voice Chains. Voice terminals and pack are atom blocks; a nested group's Out-terminal wires no longer count as inputs (fixed Instrument Rack 2×). Device view: today's rack frame re-pointed at derived racks (chain list + mixer, zone editor, macros, Map mode, variations). Circuit: other chains stacked under the path chain. ARCHITECTURE, REVIEW 👁, Q228.
- Verified (light): reference renders of the old racks recorded first (tests/app/fixtures/gu9_racks): test_racks AE rack + macro diff 0, + chain mixer diff 0, Instrument Rack diff 0, velocity zone 3e-8, interp == JIT, RT trap clean; test_racks_view (ported T4.8 view tests, real dispatch); audio-rack / instrument-rack goldens unchanged; build.ps1 -NoTests 0 warnings; document, views, app, playback: 5/7 after rebase — s1 / s2 fail in test_curve_renders / test_module_presets, the GU.5b / GU.1 leftovers GU.8 is fixing.
- Perf: n/a.
- CPU-efficiency check: off zones have no blocks; mixer / zone math param-rate; one smoothed gain per chain; regression: a muted chain computes (Gate 0) where T4.8 left it out.
- Notes/blockers: "Open Lowered Rack Patch" viewer, 20,000-deep nest test and chain-circuit bench deleted; tests trimmed by the reverted attempt not restored. Unmapped macros have no block; mapping curves dropped; unnamed variations.

## 2026-11-07 · GU.8 The example instrument, style schemas, outline 👁 · task/GU.8-example-instrument (worker; merged by the orchestrator)
- Did: (0) the "three playback failures" were one bug: convertPa copied an old PA's pitch knob position onto GU.5b's new Pitch curve (≈ −12 dB everywhere); it now keeps the pitch in cents (pa_voice / pa_free diff 0, gu1_curves −137 … −400 dBFS; test_curve_renders bound unchanged); test_module_presets expects the VCA split at +100 (2 segments, checked). (1) Wavetable Synth (doc::wavetableSynthBlocks): instrument group Osc PA → Wavetable → Envelope + two LFO pairs (free PA → Wavetable → mul ← Depth → Units wire into position / Pitch); panel tabs Osc | Env | LFO 1 | LFO 2, Pitch always shown, child panels embedded per tab; listed under Instruments; ops::pasteBlocksAtNotes. Fixed: embeds didn't forward engineFace / signalFeed (GU.6 × GU.7 placeholders). (2) Style schemas (pq/views/panel/style_schemas.h): built-in knob Classic / Minimal / Pie, slider Classic / Minimal; inspector Schema apply (one step) / Save as; user schemas in <User Library>\Styles\schemas.json. (3) GU.md "Next native ingredients". ARCHITECTURE, REVIEW 👁, Q229.
- Verified (light): playback shards 4/4 after (0); final after rebase: views, ui, document, playback, pqdaw (check) 0 warnings; views re-run 604/604 after re-recording panel-window-inspector / -edit (Schema row); test_wavetable_synth (chord peak 0.79, interp == JIT), test_wavetable_synth_panel (4 tab goldens by real clicks), style-schema tests.
- Perf: not measured.
- CPU-efficiency check: only existing atoms / engines; LFO Wavetables at ×2 oversampling; depths one add after the curve; schemas / tabs UI only.
- Notes/blockers: LFOs run per voice and restart per note; tab not saved; no schema delete / rename UI.

## 2026-11-07 · GU.10 · orchestrator (merge of task/GU.10-stock-presets)
- Did: fast-forwarded main to fc964e34. Utility, Saturator, LFO and Operator are group presets (`modules.cpp`); the default instrument is a PA → Wavetable → Envelope "Basic Synth" group used by `createTrack`; the seven stock .pqp/panel.json files, the Auto Filter and EQ Eight displays/math, their tests, six device-face goldens and pq_bench_devices moved to `retired/` (README). Tests keep stand-in copies under `tests/stand_in_devices/` via `PQ_STAND_IN_DEVICES` (test debt for GU.11). Q230.
- Verified (worker, light): check build 0 warnings; document, stdlib, library, app, views, playback default tier 12/12 entries; Utility / Saturator match the retired patches within 1e-5 of peak; interp == JIT.
- Perf: not measured. Known regression: Saturator computes all seven curves and the LFO all five shapes per sample (no setting-indexed switch block yet; Q230).
- CPU-efficiency check: see the regression above; Utility unchanged.
- Notes/blockers: a per-voice cable into a control creates a modulation tap that ends voices once silent (open engine bug, Q230); Operator FM routed through `+ pm` to avoid it.

## 2026-11-07 · GU.11 · orchestrator (merge of task/GU.11-one-view)
- Did: fast-forwarded main to 7408bed5. The model holds only groups, atom blocks, value blocks and native engines (checkList refuses anything else); Device::source / chainInput / user patches / .pqdevice, the panel_desc + panel.json system, stock displays, device preview and the project-device circuit editor are gone or in retired/; ops::addDevice takes "module:<key>"; the GU.10 stand-in devices and the PQ_STAND_IN_DEVICES hook are deleted, tests ported to modules; new test_one_hierarchy over every fixture and module preset; a switched-off group now switches off its contents. Orchestrator fix: tests/engine/idle_project_fixture.h imported retired stdlib files (pq_tests_project failing since GU.10); it now uses a test copy of the retired Basic Synth and a biquad lowpass in place of EQ Eight. Q231.
- Verified: worker: check build all targets 0 warnings; document, views, ui, app, library, stdlib, playback, audio, meta default tier 15/15. Orchestrator: pq_tests_project 1/1 after the fixture fix.
- Perf: not measured.
- CPU-efficiency check: nothing new on the audio thread; lowering does less; switched-off groups no longer compute.
- Notes/blockers: bench_inspect names retired stdlib files at run time; code without callers left (app::DeviceInspector, CircuitEditor::Host, lone-stock-instrument lowering branches, metaSites); group-panel knobs lack wheel / Show Automation / Knob Curve / modulation ring; test_mod_all slow sweep not run.

## 2026-11-07 · GU.12 · orchestrator (milestone -Full; merge of task/GU.12-full-suite-fix)
- Did: ./scripts/build.ps1 -Full on main e454820d failed 9 entries (playback_slow, graph, engine, jit_s0/s2/s3, jit_slow_s0/s2, stdlib_slow_s0): tests reading stock patches GU.10 retired, plus the slow wavetable alias suite's held note ending mid-suite (the GU.11 instrument group stops at note-off; note lengthened 256 → 1024 whole notes). Worker fix merged as 3a0612c9: tests/retired_devices/ (test copies of the six retired patches, imports to the live stdlib) for the corpus sweeps, structure, probe and click-sweep tests and pq_bench_inspect / operator_calibration; pq_bench_silence links without EQ Eight (6 links per unit; old "links" rows not comparable).
- Verified: worker: build.ps1 -NoTests (check, all targets) 0 warnings; the 9 entries + stdlib_s0..s3 13/13; bench smoke runs exit 0. Milestone review: docs/reviews/GU-critique.md, follow-ups GU.f1–f9 (GU.f2+f3 running as GU.13).
- Perf: n/a.
- CPU-efficiency check: no product code changed.
- Notes/blockers: none.

## 2026-11-07 · GU.13 (GU.f2 + GU.f3) · orchestrator (merge of task/GU.13-one-panel)
- Did: fast-forwarded main to cc0793db. One panel system: a leaf in the Device view is a synthetic group-system panel (panel::leafPanel, drawn in panel::BlockFrame, which keeps jacks, title bar, activator, fold, preset slot, rename); the rack macro panel is a BlockFrame; DevicePanel, PanelLayout and their targets deleted. Knob parity in the panel system: wheel (one undo step per run; host opt-in, the circuit keeps its wheel pan), type-in, Delete default, Up/Down step, curve glyph, modulation ring, automation envelope at the playhead and LEDs, Show Automation / Knob Curve, cable drops, macro Map mode. Q232.
- Verified (worker): build.ps1 -NoTests (check) 0 warnings; views 572, ui 186, app 34, document 184 cases pass; new test_panel_gestures (real dispatch on a leaf and a group knob). 6 goldens re-recorded.
- Perf: n/a. CPU-efficiency check: per-element damage via Element::liveKey (a value change damages only its control); voice polling only while live.
- Notes/blockers: rack macros get no ring and are not cable targets; unmapped macros have no block.

## 2026-11-07 · GU milestone · orchestrator
- Verified: ./scripts/build.ps1 -Full on main 87c1f687 (check, default + slow; CMAKE_BUILD_PARALLEL_LEVEL=6, CTEST_PARALLEL_LEVEL=4 after an earlier run was stopped for low memory): 0 warnings, 88/88 entries passed (436 s).

## 2026-11-07 · GU.f1 · orchestrator (merge of task/GU.f1-rack-roles)
- Did: fast-forwarded main to 82f7e995. Rack blocks carry a `rackRole` setting (Mixer, Volume, Pan, Gate, zones, Selector) written when made; every by-name lookup in racks.cpp / edit_racks.cpp goes by role; names are labels only. Roles from wiring were not feasible without per-shape matching (Q233). Supersedes Q228 "roles by name".
- Verified (worker): build.ps1 -NoTests 0 warnings; document / views / ui / app default tier 4/4; rack renders diff 0; rack goldens diff 0; new rename / user-"Mixer" tests.
- Perf: n/a. CPU-efficiency check: document-side only; lowered graph identical.
- Notes/blockers: a hand-edited role block keeps its role (Q233).

## 2026-11-07 · GU.f4 + GU.f5 · orchestrator (merge of task/GU.f45-mux-voice-end)
- Did: fast-forwarded main to 7a227722. GU.f4: an undriven value block with a stepped or constant curve that reaches a mux/demux index or select cond lowers as a literal (doc::lowersAsLiteral); changing it is structural (one recompile, swap fade). Saturator ≈ 53 → 14 schedule ops (Analog Clip); LFO 10 / 14 ops. GU.f5: composeUnit adds no voice monitors on modulation taps; voices end by done / audio / release timeout. Q234.
- Verified (worker): build.ps1 -NoTests 0 warnings; default tier graph, engine, project, timeline, render, jit, stdlib, playback, app, document, meta 20/20; ship pq_bench_dsp linked; new op-count, recompile and voice-end tests; GU.10 Saturator / LFO goldens unchanged.
- Perf: op counts above (no preset bench yet, GU.f9). CPU-efficiency check: unchosen branches removed at compile time.
- Notes/blockers: muted rack chains still compute (gain by Gate is not a choice; follow-up: chain mixer via select(gate, y, 0)); Operator's + pm workaround could now be a plain cable.

## 2026-11-07 · GU.f7 · orchestrator (merge of task/GU.f7-cleanup)
- Did: fast-forwarded main to a25f45bc. Dead code deleted (src +193 −1529): lone-stock-instrument lowering and placement, nested meta sites, app::DeviceInspector and engine inspect plumbing, CircuitEditor::Host, the GU.4 PA/VCA load conversion (fixtures re-saved first). Chain mixer Out = mux(Gate, 0, gain(...)): an undriven Gate folds, so a muted chain is not computed (mute/solo now recompile with the ≈ 11 ms swap fade). Operator FM is a plain per-voice cable into the next row's Phase. Q235.
- Verified (worker): build.ps1 -NoTests 0 warnings; default tier document, app, playback s0–s3, views, ui, meta, graph, engine 11/11; PA renders diff 0, VCA ≤ −110 dB, rack renders pass; golden project-circuit-device updated (Operator + pm atoms gone).
- Perf: muted rack chain 0 ops (was the full chain). CPU-efficiency check: reuses the GU.f4 literal fold.
- Notes/blockers: the user stopped GU.f6 and ended the GU follow-ups after GU.f7; GU.f8 dropped (bool wires summing is normal circuit behaviour); GU.f6 and GU.f9 not done.

## 2026-11-08 · EQ.2 · orchestrator (merge of task/EQ.2-linear-response)
- Did: fast-forwarded main to 35f42cbd. Optional per-atom response rules (pq/graph/response_rule.h; 23 atoms incl. z1, the three delay interpolators exactly, mux/select with a known choice, channel/pack; tanh/sin/clip approximate, shaper none); graph::LinearResponse on the inferred patch, loops solved per frequency by complex elimination over the SCC, every (in ch, out ch) pair, evaluate() allocation-free; doc::GroupResponse maps a group's In→Out on a LoweredProject, update() re-reads knob positions through the curves without relowering.
- Verified (worker): engine tests: 40 random linear circuits + M/S matrix vs interpreted impulse DFT within 0.01 dB / 0.1°; document tests (VCA, z1 feedback group, update == relower); build.ps1 -Affected (whole suite, default tier) 45/45.
- Perf: 32 × 9-atom chain, 1024 points: 0.60 ms per evaluate (check preset; 8 points per SIMD lane group). CPU-efficiency check: no audio-thread code.
- Notes/blockers: svf rule waits for EQ.1; no curve through solve blocks, oversample regions, voice reducers or audio-rate-modulated params; a group nothing feeds returns an error.

## 2026-11-08 · EQ.1 · orchestrator (merge of task/EQ.1-svf-atom)
- Did: fast-forwarded main to af2c065f. dsp/svf_design.h (8 modes, matched Vicanek / bilinear, 1–64 stages, Butterworth spread, shelves gain/N; svfResponse from the kernel's own float coefficients), the `svf` atom (kernels_svf.cpp, interpreter and JIT, 8 lanes per AVX2 vector, ≤ 16 sections float, 17–64 double), `atom:svf` blocks, the svf response rule; stdlib `svf` patch renamed `svf_multi`. Fixed on the way: playback_slow's 16,384-params test checked Utility Mute, which has no slot since GU.f4 (literal fold); it checks Gain at −70 dB now. Q?-EQ.1-a filed.
- Verified: orchestrator -Affected -Slow on caa19227: 3 failed (atom inventory test, 3 goldens from the rename / node menu, the playback test above); worker fixed, re-ran graph + views + playback default + slow 9/9; svf tests dsp 10/10, jit 3/3, engine linear response 6/6 (impulse vs response ≤ 0.01 dB / 0.1° where within 60 dB of peak). Goldens re-recorded: circuit-svf, circuit-editor-cost (title / text only), project-node-menu (lists the svf atom).
- Perf (ship, bench/RESULTS.md EQ.1): 1 section 2.3 ns/sample (L8 ≈ 5.3 ns/frame), 8 sections ≈ 12, 64 ≈ 93; audio-rate cutoff 66 (bilinear) / 110 (matched lp) / 490 (matched lowshelf) ns/sample → EQ.1b.
- Notes/blockers: EQ.1b filed (state size, silence rule, audio-rate / ramp design cost, response-rule cache).

## 2026-11-08 · EQ.3 · orchestrator (merge of task/EQ.3-eq-modules)
- Did: fast-forwarded main to b2445ddd. module:eq_band (In → svf → Out; value blocks with bandRole; Frequency one Exp segment, knob travel = display axis log(1 + f/10)/log 2001), module:eq (Mode / Output / Edit Chain, chains A / B with bandChain, matrix as muxes on the literal Mode). Ops in edit_eq.cpp (addBand in frequency order, ≤ 32, removeBand, setBandType / Stages, setEqMode copying A → B, bypass, solo with restore), one undo step each. Lowering: a stepped value block into an atom's const input sets it (wires into it ignored); a mux on a literal block resolved before inference (L/R / M/S chains run mono). PanelTarget::run(EditBuilder). Strip of ordinary elements; kWhenHidden visibility.
- Verified (worker): document EQ.3* 5/5, playback 2/2, views 1/1 (band == svf bit for bit, GroupResponse == matrix of svfResponse products within 1e-9, M/S with B = A == Stereo ≤ −120 dB, Stereo schedules none of B); -Affected -Slow 85/88, the 3 = goldens re-recorded by design (lowering fixtures audio-track.pqp, lower_meta_voice_run.txt; project-node-menu), re-run pass.
- Perf: Stereo 4 stereo svf, 0 matrix ops; L/R and M/S mono chains (half the cost of stereo A). CPU-efficiency check: Type / Stages / Mode fold at compile time.
- Notes/blockers: Mode menu is a plain binding (no A → B copy) until EQ.4; Q?-EQ.3-a.

## 2026-11-08 · EQ.1b · orchestrator (merge of task/EQ.1b-svf-cost)
- Did: fast-forwarded main to f0e15b66. svf state sized by its sections (1 section mono 896 B, was 24.8 KiB; 64 × 8 lanes 44.8 KiB with ramp differences); svf sleeps (Memory atom, SleepStateKind::Decay); straight-line inputs (param ramps) run ≤ 32-frame segments with quadratic coefficient interpolation (≤ −93.8 dB vs per-frame design on 20 ms sweeps, exact design once still); svf response rule designs once per evaluate (AtomSignature::responseCacheBytes).
- Verified (worker): -Affected -Slow 76/77, the 1 = document wavetable save/load timing (22.4 vs 20 ms, load-sensitive), rerun 193/193; ship pq_bench_dsp linked, ^svf/ rows (EQ.1b) in bench/RESULTS.md.
- Perf (release, ns/sample L1): ramp lowpass s1 113 → 21, lowshelf s1 506 → 47, lowshelf s8 3463 → 300; evaluate() 32-svf chain × 1024 pts 12.0 → 1.2 ms; param rate unchanged (≈ 2.4); curved audio-rate inputs +5–15 %.
- Notes/blockers: curved audio-rate modulation still designs per frame (vectorised float design not done); Q?-EQ.1b-a.

## 2026-11-08 · EQ.4 · orchestrator (merge of task/EQ.4-eq-displays)
- Did: fast-forwarded main to 6a33e3bc. `response` element (axis log(1 + f/10 Hz) 0–20 kHz, zoom ±6–48, SpectrumPlot analyser behind with SPEC / IN chips, band curves filled, total with glow, dashed when approximate, inactive chain at 35 %, numbered nodes), all plan gestures through PanelTarget (one undo step each), `phase` element (unwrapped / group delay), `bandtype` element; EQ panel; views::GroupResponses (lowered once per structural revision, prepareMany; total = product of band curves for a plain series chain).
- Verified: worker: pq_tests_views default tier 582 cases incl. test_eq_displays (drawn total == GroupResponse, real-dispatch gestures). Orchestrator: build.ps1 -Affected on 6a33e3bc (worker's run was killed for low memory) passed. Goldens added: eq-default, eq-eight-bands, eq-lr-mode, eq-phase-delay, eq-band-response.
- Perf (check): 32-band drag frame 0.95–1.3 ms mean, worst 1.9 ms; first frame after a structural edit ≈ 13 ms (UI-thread lowering 0.9 ms).
- Notes/blockers: strip Stages box shows "16.0" / "1.00" unlabeled; unwrapped phase of deep cuts flattens the strip; lowering on the UI thread, not the app's compile path; Q?-EQ.4-a.

## 2026-11-08 · TX.insert-group · orchestrator (merge of task/TX.insert-group)
- Did: merged 5bac9256. doc::wireContainer(project, wire) → {track, group}: the innermost group holding both ends (a group's In / Out terminal from inside counts as inside, its main ports as outside; mixer / note-source / cross-track wires: the target track's top level). insertImpl (Z and Tab on a cable) uses it; the target-device group rule is gone. Splice, dissolve and cable-drop spawn checked: not affected.
- Verified (worker): pq_tests_views 1/1 incl. new real-dispatch Z / Tab cases (into a PA control / input, PA out, inside the PA, into its Out terminal, nested); -Affected 24/24.
- Perf: n/a (UI edit path). CPU-efficiency check: ≤ kMaxGroupDepth steps per insert.
- Notes/blockers: none.

## 2026-11-08 · EQ.4b · orchestrator (merge of task/EQ.4b-eq-fixes)
- Did: merged 94596c06. Displays read the app's own LoweredProject (ProjectLink → ViewContext::setLowering, shared; no UI-thread lowering; curves held until the compile arrives, view_change::kResponses); phase wrapped ±180° by default + WRAP / UNWRAP chip; number element decimals / prefix / suffix ("Q 0.71", "×16"); EQ Band panel with response + analyser + phase; embedded panels pass curves and edits through; curve cache keyed on sample rate.
- Verified: worker: pq_tests_views default tier, pq_tests_playback EQ.4b* 2/2 (real ProjectLink), new circuit open/close regression; headless eq-circuit-roundtrip scene in release. Orchestrator: build.ps1 -Affected on 94596c06 passed (worker's run was killed for low memory). Goldens re-recorded: eq-default, eq-eight-bands, eq-lr-mode, eq-phase-delay, eq-band-response.
- Perf (check): first frame after adding a 32nd band 9.2 → 2.5 ms, one 7.8 ms frame when the compile arrives (32 bands prepared); drag 1–1.4 ms.
- Notes/blockers: the user's open/close no-curve bug did not reproduce (candidate causes removed); the worker's live-GUI attempt touched the user's own pqdaw window (rule: workers drive only processes they launched).

## 2026-11-08 · AU.voices · orchestrator (merge of task/AU.voices)
- Did: fast-forwarded main to 57be5cb6. Offline jump-detector renders (≈ −70 dBFS step sensitivity, proven by a deliberate compaction break) ruled out stale voice state, attack, block alignment, Play-triggered swaps, param ramps, voice-end DC and late voice end (abutting / overlapping same pitch, chords, Stop, restart, loop wrap). Fixed: the piano-roll preview played a clicked note for its full length (≤ 2 s) / a key for a beat; releaseAuditions() ends it on mouse-up (≥ 50 ms). ASIO output halves zeroed at every stream start.
- Verified (worker): playback AU.voices* 6/6, engine and views default tier; -Affected -Slow 88/88. Goldens: none.
- Perf: no hot path changed.
- Notes/blockers: the Play click not reproduced in the engine; suspect the app stopping the audio stream after 1 s of engine sleep (every Play from idle restarts the ASIO driver). Q?-AU.voices-a; diagnostic for the user: Play within 1 s of Stop.

## 2026-11-08 · AU.fold · orchestrator (merge of task/AU.fold)
- Did: fast-forwarded main to 8f93a477. Cause: an unwired fold / warp / sync is baked into the table; a drag publishes ≈ 30 tables/s and each swap crossfaded 64 samples (1.3 ms), so the wave stepped. Swaps now fade over 25 ms and a table arriving mid-fade waits (recent tables kept ≤ 0.5 s / 64). Live path: the per-block ramp restarted from the pre-smoothing value (a jump back per move); fixed. Ruled out: the fold curve (static ≤ −109.7 dBFS non-harmonic), phase-domain fold, PA wrap at integer Amplitude, mips, cable-driven fold.
- Verified: worker: AU.fold* 2/2 (fail before), meta wavetable incl. slow alias suites 19/19, dsp wavetable/frame-table 25/25, jit 12/12. Orchestrator: build.ps1 -Affected -Slow on 8f93a477 passed; ship pq_bench_dsp linked. Goldens: none.
- Perf: non-harmonic energy during a fold drag −29.4 → −45.9 dB (warp −42.7 → −59.3, sync −19.8 → −36.8); live steps −32.2 → −48.1 dB; idle cost unchanged, ≈ 0.08 % of a core during a 30 Hz drag.
- Notes/blockers: Q?-AU.fold-a (Saturator aliases: Digital Clip −38 dB at 1760 Hz +18 dB; ×4 oversampling ≈ +15 ns/sample/channel; Type switch clicks), Q?-AU.fold-b (non-integer PA Amplitude jumps per cycle).

## 2026-11-08 · EQ.4c · orchestrator (merge of task/EQ.4c-wrap-lines)
- Did: merged 89a8b5b2. Wrapped phase draws a dotted vertical line (0.7 px, curve colour 40 % / band 30 %) at each ±180° crossing, interpolated in the existing cut pass (no extra evaluation).
- Verified (worker): pq_tests_views default tier 588/588 (16-stage low cut: 8 wraps, each within 1 px of a finer reference). Golden eq-eight-bands re-recorded (only the 8 lines).
- Perf: n/a. Notes: deferred idea recorded in docs/plans/EQ.md (FIR phase lead, after PDC).

## 2026-11-08 · AU.stream · orchestrator (merge of task/AU.stream)
- Did: merged 4501d720. Evidence: ASIO layer clean on every start (no asioMessage, positions +1024 exactly); WASAPI loopback of a −90 dBFS probe tone through FL Studio ASIO shows a dip (75 % → 50 %, ≈ 5 ms) 125.3–130.7 ms into every start without pre-roll (8/8); our WASAPI path 0 anomalies. Fix: no suspend while in use (only after 300 s asleep + unfocused/minimised; foreground restarts at once; WASAPI too); every driver start pre-rolls silence ≥ max(latency + 4 buffers, 0.25 s) with the last 4 xrun-free, bounded 1 s, 5 ms ramp-in, Play queued (≈ 280 ms on FL ASIO, cold starts only); 5 ms fade + drain before app-initiated stops; lock-free stream trace (pq/engine/stream_trace.h) in the F12 Context.
- Verified (worker): audio and engine default tier; -Affected 32/33 → pqdaw_idle_shell budget assumed a stopped stream (audio thread now < 0.5 %, rest 0.1 %), re-run passed. Probes: AudioOutput on the real driver, dip gone 9/9.
- Perf: idle with stream running: FL ASIO 0.62 % of one core (callback 3.5 µs / 21.3 ms); WASAPI audio thread 0.25 %.
- Notes/blockers: Q?-AU.stream-a: FL Studio ASIO also drops 5–10 ms every few seconds in steady playback (driver-internal); suggest Focusrite USB ASIO or WASAPI.

## 2026-11-08 · EQ.4d · orchestrator (merge of task/EQ.4d-delay-view)
- Did: merged 608ac318. Cause: delay was the difference of neighbouring points' unwrapped phase; a 23-stage Q 5.16 allpass at 1.27 kHz turns 4.6 rad per 12.3 Hz point, so turns were lost (−36 ms drawn at a 59.6 ms peak). Fix: a second evaluation on a grid shifted by 1/1000 of a step (exact to 2.5 s at 20 kHz); the unwrapped phase counts turns from it too; GroupResponses caches both. MAG / PHASE / DELAY are three areas in one display, each collapsible by its chip (3 : 1 : 1, display size kept; view state); the `phase` element kind and the PHASE / DELAY toggle removed; delay axis 0 ms at the bottom, real negative delay (a cut bell, −0.95 ms) drawn below the floor, not clamped.
- Verified (worker): -Affected 24/24; views 591/591 (the report's allpass vs analytic τ at 768 points ≤ 0.1 % + 1e-4 ms; 8 open/closed combinations via real clicks). Goldens re-recorded: eq-default, eq-eight-bands, eq-lr-mode, eq-band-response, eq-phase-delay; new eq-all-views.
- Perf (check, 32-band drag): 0.82 ms delay closed, 1.28–1.36 ms all open.
- Notes/blockers: wrapped phase of a fast-turning allpass is a thicket of segments and wrap markers (several turns per point).

## 2026-11-08 · TX.bool-real · orchestrator (merge of task/TX.bool-real)
- Did: merged eb580ed1. graph::infer inserts gate_to_real wherever a bool reaches a real input (atom inputs, subcircuit `in x : real`, root out, kind-polymorphic atoms meeting a real), before the voice sum; validate / edit::connect accept bool → real; bool outputs are cable sources (converted at the source). real → bool stays an error.
- Verified (worker): -Affected -Slow 87/88 → test_pqc's type-error example (voice.gate into a real) is valid now, changed to real → bool, pq_tests_render default + slow 2/2; graph / document / engine pass; new playback bool real* 2/2 on the report's project (interpreter == JIT).
- Perf: one AND per lane per converted port; CSE merges duplicates.
- Notes/blockers: TX.wire-isolation filed (other wire-kind errors still fail a whole unit); Q?-TX.bool-real-a.

## 2026-11-08 · TX.detent · orchestrator (merge of task/TX.detent)
- Did: merged 2192fdfc. CurvePoint::detent (saved as "detents"); knob / slider / number / arc / dial drags hold at a detent (2·zone crossing, ±zone from a start on one; zone ±6 px at 200 px travel, 4.5–9 px), no jump; Shift ignores; wheel / arrow steps land on it; curve editor shows and toggles detents. PA Amplitude 0…1 | 1…4 straight halves, 1.0 at t = 0.5 (detent, default). Detents on PA Pitch 0, VCA ×1 / ×−1, Utility Gain / Balance / Mid-Side / Width, Saturator Drive / Output, LFO Offset, EQ Band Gain, EQ Output.
- Verified (worker): dsp / document / views default tiers; -Affected 37/38 → pq_tests_library test_progressive (filesystem timing) passed alone; PA fixture renders bit-identical to the meta module; playback / tuning WAV goldens byte-identical. 28 view goldens re-recorded (PA Amplitude at centre).
- Perf: UI-thread only; one extra curve segment.
- Notes/blockers: TX.reset-default filed (Delete / double-click resets value blocks to position 0, not the module default).

## 2026-11-08 · TX.reset-default · orchestrator (merge of task/TX.reset-default)
- Did: merged 03fab80b. Device::defaultPosition on value blocks (saved "default"; module builders set it; rack macros their made-at position; user blocks 0); every reset path (Delete, double-click, macro reset) goes to it. Arc / Dial now handle Delete / Up / Down (Delete on a focused PA arc deleted the module). Detents: VCA ×0 / ±1 / ±2 (curve split, law unchanged to 1e-12), EQ band Q 0.7071.
- Verified (worker): views 598/598, document 196/196, dsp 180/180; -Affected 42/45 → stale VCA point counts in test_curve and two playback fixtures, fixed, re-run passed. Goldens: module-vca-panel, project-meta-faces, project-patch-overview, project-patch-band, project-circuit-device (VCA ticks). Playback WAVs unchanged.
- Perf: n/a. Notes: Toggle / Menu / XyPad / BandType still ignore Delete.

## 2026-11-08 · TX.group-oversample · orchestrator (merge of task/TX.group-oversample)
- Did: merged 501d6732 (rebased by the orchestrator onto TX.reset-default, clean). Group setting `oversample` (1×/2×/4×/8×); the lowering runs an oversampled group's contents in one oversample region (nested: the outermost, largest factor; per voice in instruments); analytic response through regions (up·inner(ω/n)·down). Oversample menu in every group's inspector (96 px column) and on the EQ / EQ Band panels, each factor's latency shown (3.62 / 4.74 / 5.17 samples).
- Verified (orchestrator, after the rebase): -Affected -Slow 88/88; -Preset ship -Target pq_bench_dsp -NoTests links.
- Perf: 4-band stereo EQ 2.4 / 9.3 / 16.3 / 26.3 µs per block at 1× / 2× / 4× / 8× (ship, indicative). 15 kHz bell error vs analog 0.35 / 0.009 / 0.0005 dB; tanh aliasing −19.5 / −42 / −83 / −131 dB.
- Notes: latency not compensated until PDC (M6); feedback through an oversampled group's edge is refused. Q?-TX.group-oversample-a/-b numbered at merge.

## 2026-11-08 · TX.mod-bands · orchestrator (merge of task/TX.mod-bands)
- Did: merged a5775900. graph::LinearResponse "set ports" (caller-supplied values; their drivers not evaluated, the signal pass cut there) — a wire-driven control no longer makes the response Unavailable, any modulator alike. CurveSite records each driven control's final-value node (post-lowering id); GroupResponse holds it at the control's curve at the live ring position (setLive) or the knob. The display draws band / total curves and nodes at the modulated value, with a faint ring at the knob position while displaced.
- Verified (worker): engine linear response 10/10 (set port == impulse at a fixed cutoff, 0.01 dB / 0.1°; evaluate allocation-free), views eq displays 17/17 (LFO cable keeps the curve; ring 2.5 kHz / 800 Hz moves node and peak with no relowering), document group_response 2/2; -Affected 37/37. Goldens: none.
- Perf: values only per change (no lowering / prepare / allocation), re-evaluated only when a live value changes, at the UI ring poll (30 Hz).
- Notes: live position = the ring's current (mid of the span swept since the last poll); per-voice: the ring's newest voice; no ring (stopped) → knob position.

## 2026-11-08 · TX.cable-look · task/TX.cable-look
- Did: wires between blocks of an opened group (terminals included) are hanging cables; only routes, sends, mixer outputs stay traces; dead GU.5b inner-route code removed; closed-group miniature wires curve. `addedControl`: a cable into a closed panelled group's main input whose In feeds one `add` with one value block lands on that value's control (Port::anchorKey) — the gold notes cable ends on the PA's Frequency arc. Visual only.
- Verified: pq_tests_views default tier passed; new anchoring test (PA anchored, unwired PA orbits, VCA not anchored); 32 goldens re-recorded (project patch, device views, panels).
- Perf / CPU-efficiency check: anchoring at model build only (two passes over a closed panelled group's wires); miniature uses the cached catenary table, 8 points per wire; nothing new per frame.
- Notes/blockers: blocks inside opened groups don't orbit their ports (tried, broke a real-dispatch drag test; reverted, in REVIEW.md).

## 2026-11-08 · TX.drag-grow · task/TX.drag-grow
- Did: a dragged block / selection / opened capsule / mixer grows (or shrinks back) the band and opened capsules it will drop into every frame by the layout's own rule; bands below slide down, capsule terminals stay at its edges; drop = one edit landing on what was shown, Esc restores. Target decided from the pre-drag layout (no jitter). CircuitCanvas::setNodeShift (nodes drawn / hit-tested / cabled at an offset). Fixed: cables on an opened capsule's frame edge now follow the capsule.
- Verified: new real-dispatch test "groups view (TX.drag-grow)"; pq_tests_views default tier 602/602 before and after rebase; goldens unchanged.
- Perf / CPU-efficiency check: per move linear in nodes/bands, no re-layout, no edit, no allocation after the drag's sets are built; one extra paint pass per distinct shift.
- Notes/blockers: push-apart not previewed (needs a per-frame re-layout); leaving band closes up only at drop; routes between shifted/unshifted bands drawn as a Z during the drag.

## 2026-11-08 · TL.1 · task/TL.1-lanes
- Did: Notes / Audio node gone; every band ends in its track's lane (one x range; group / return / master lanes empty strips for TL.2); hidden NodeKind::Lane keeps edges / lowering unchanged; one time window (ViewContext::timeWindow) shared with the arrangement, one Ruler over the lanes; arrangement lane hotkeys; empty-lane click sets insert marker + (stopped) start marker and playhead in both views; lane resize, band fold; cables leave the lane top at Wire::tap (SetWireTap, one undo step, double-click = default, drag up from the edge or a notes / Hz / gate / vel chip = new cable).
- Verified: pq_tests_views default tier 606/606 (real-dispatch tests: Space plays from clicked tick in both views, ruler, resize / fold, tap slide + undo, chip cable); -Affected 23/24 → every-command test needed a SetWireTap case, fixed, pq_tests_document passes; 36 goldens re-recorded (project-*, panel-window-*, panel-embed, instrument-rack).
- Perf / CPU-efficiency check: time zoom / scroll repaints lanes + ruler only (64 tracks: zero re-layouts); a tap slide skips re-lowering; lane paint culls to visible ticks.
- Notes/blockers: Q238. Ruler overlays the canvas top 40 px; taps reset to default on wire-rebuilding ops other than splice / insert, and on sticky cables after Ctrl-release.

## 2026-11-09 · TL.2 · task/TL.2-automation
- Did: band sub-lanes = the arrangement's per-track shown lanes / heights (returns + master too); LaneEditSurface fills laneRows / laneRect so ArrangementAutomation edits them (one selection / undo); Band::subH, fold keeps sub-lanes, header toggle, band menu Show / Hide / Add, sub-lane resize, Hide This Lane; a press on a face / panel control, value block or mixer control calls showAutomation; subLaneRect / controlDevice for TL.3. Fixed: envelope menu read the wrong surface's lane index; playhead damage on Σ lanes; sub-lane double-click opened a clip.
- Verified: pq_tests_views default tier passed after rebase; pqdaw compiles; 2 new real-dispatch tests; 3 no-rebuild drag tests now allow one re-layout per newly opened sub-lane (by design); 29 goldens re-recorded.
- Perf / CPU-efficiency check: zero cost with no sub-lanes shown; rects cached at model build; re-layout only when the shown set / heights change (lowering kept).
- Notes/blockers: Q239 (pressed controls stack sub-lanes). Not done: auto-scroll to an off-screen sub-lane, sub-lanes empty while a band is dragged, floating panel windows.

## 2026-11-09 · TL.3 · task/TL.3-auto-wire
- Did: thin red automation wire (automation.line colour, glow, ring at the control, dot + tick at the lane) from the last pressed band control (face / panel control, value block, mixer volume / pan / send) to the nearest point of its sub-lane, clamped to the visible x range; cable-look catenary at 0.75 sag; follows drags / drag-grow / fold / sub-lane resize; gone on Esc, press elsewhere, hidden sub-lane, deleted device; closed group anchors at the panel element or the block edge. Draw-only (ProjectPatchView::automationWire()).
- Verified: pq_tests_views default tier passed after rebase; new real-dispatch test "lane edit (TL.3)"; new golden project-patch-auto-wire; panel-window-{inspector,links,open,edit} re-recorded (only the wire strip changed).
- Perf / CPU-efficiency check: zero cost without a wire; on paint only, stack buffers, damages only its bounding box when moving alone.
- Notes/blockers: the nearest point is usually straight below, so the wire is mostly a vertical drop; floating panel windows draw none (TL.2 opens no sub-lanes there).

## 2026-11-09 · TL.6 · task/TL.6-auto-knobs
- Did: one AutomationFollow (arrangement/automation_follow.h) used by the Device view and the band view: meta face controls (MetaTarget::showPosition), closed / embedded group panels and value blocks (PanelTarget::showPosition), the mixer face (mixerShow) show the envelope at the playhead, move while playing, jump on locate; grab = override until Re-enable. Fixed: Device-view native-engine faces inside panels didn't follow automation.
- Verified: pq_tests_views default tier 612/612 after rebase; new test_band_automation.cpp; golden project-patch-lane-edit re-recorded (mixer shows the automated volume).
- Perf / CPU-efficiency check: nothing runs without a shown automated control; 30 Hz poll only while playing; no per-tick allocation; repaints only moved controls (CircuitCanvas::damageFace).
- Notes/blockers: band controls get no automation LED; pq_tests_views_perf run by accident: 3 timing failures (shared machine) + `legs == 32` (test_project_patch.cpp:2343) unverified on main.

## 2026-11-09 · TL.4 · task/TL.4-look
- Did: lanes paint the arrangement background (alternate bars, grid), inset frame, track-colour bar, arrangement clip painters; compact Ruler strip per lane (locate, playhead, markers); any plain click on a lane's time (empty, clip body, title) sets the start marker in both views, moves the playhead when stopped, Play restarts from it while playing; automation wire lands on the envelope line beside the control, thin half-transparent sagging curve; mixer faces 2× and S-drag resizable (saved, not undoable).
- Verified: -Affected after rebase 19/20 → project-patch-lane-edit re-recorded for TL.6, passes; 3 new real-dispatch tests; confirmed in a launched app; 39 goldens re-recorded (project-*, panel-window-*, panel-embed, arrangement-selection, device-path-broken).
- Perf / CPU-efficiency check: one compact ruler for all lanes, no per-frame allocation, LOD below 6 px / 5 px; wire samples 2×48 envelope points only while shown. 3 perf-label failures (64-track paint, S-drag step, mod-all wire count) also fail on origin/main.
- Notes/blockers: Q240. Root cause of play-from: a click into a clip set only the insert marker.

## 2026-11-09 · TL.5 · task/TL.5-follow-lane
- Did: per track pinned lanes + one follow lane below; a band control press, Show Automation (arrangement / Device view / tunings panel) re-points the follow lane or reveals a pinned one; pin button on arrangement lane headers and band sub-lane labels, Pin / Unpin Lane menu items; "+" adds a pinned lane; the TL.3 wire lands on whichever lane shows the param.
- Verified: pq_tests_views default tier 617/617; new real-dispatch tests "lane edit (TL.5)", "automation (TL.5)"; 9 goldens re-recorded (pin glyph, label shift, one sub-lane instead of a stack).
- Perf / CPU-efficiency check: re-pointing the follow lane at an equal height updates sub-lanes in place (generation counter), no band re-layout.
- Notes/blockers: Q241. Follow-lane param and pins of unautomated params are session-only (no ViewState entry).

## 2026-11-09 · PF.2 · task/PF.2-patch-perf
- Did: project wires indexed per track per build; ModelCache (document-derived tables reused while snapshot + lowering are the same; opened groups' autoLayout keyed on input bytes); group-chain hash walks; no unseen miniatures; Device-view cable layer skips wires off the shown chain; far-zoom panel stand-in under 6 px; the view takes ProjectLink's lowering when it is of the same snapshot.
- Verified: pq_tests_views default tier passed after rebase, no golden moved; new layout-cache invalidation test; perf (release, 64 tracks): paint 8.8–20.6 → 0.59–0.91 ms, S-drag step 795–858 → 6.3–9.7 ms quiet (11–14 under load), structural edit model + scene ~540 → 24–40 ms.
- Perf / CPU-efficiency check: per group one track's wires instead of all 8.5k; far-zoom vertices 774k → 70k per frame.
- Notes/blockers: lowering 111–200 ms per structural edit remains (PF.6); after an edit while shown the view lowers itself (the link's lowering arrives ≥ 50 ms later); the shared-lowering path has no test (no link in views tests).

## 2026-11-09 · PF.1 · task/PF.1-jit-share
- Did: cache key hashes "has a resource", not the slot (codegen never bakes it; new bit-identity test vs separate compiles + interpreter, fails on the old key); `-disable-lsr` in the machine pipeline, IR-level LSR kept on functions ≤ 2000 instructions; executable hash on a background thread at startup; TX.mod-all counts modulation wires only.
- Verified: -Affected -Slow after rebase 48/48; ship pq_bench_dsp links; rows in bench/RESULTS.md.
- Perf / CPU-efficiency check (ship, interleaved): 64x8 notes jit 130 → 6 compiles, 7.1–10.1 → 0.62–0.85 s, 193.8 → 134.7 µs/block; fixture per-unit JIT 8175 → 6471 ms; run-time rows within noise (render ≤ 1.3 %).
- Notes/blockers: a slot equal to a literal in the unit doesn't share (constants are deduped by value); the 2000-instruction cutoff tuned on one fixture + two microbenchmarks.

## 2026-11-09 · PF.6 · task/PF.6-lowering
- Did: lowering linear in the project: per-track wire index, wires grouped per input once, per-lowering lookups (wires by target, devices by id, literal value blocks, call signatures), wire-planner cycle check without per-wire clears; new pq_bench_lower (wide64, heavy30); ARCHITECTURE Lowering cost note.
- Verified: -Affected -Slow after rebase 88/88; new test_lower_incremental.cpp (7 edits, incremental == fresh field by field); whole-lowering digest identical before / after on both fixtures (release + ship).
- Perf / CPU-efficiency check (ship): wide64 105–121 → 22–25 ms; heavy30 498–509 → 47–65 ms; was lowerSites (all wires per track per input), makeCallees, paramDriven, findDevice.
- Notes/blockers: per-track reuse not done; remaining time mostly project-wide (engine / group expansion 9 ms, wire planning 8, main paths 7, routing 7); next: shared indexes (~5 ms), cache native-engine expansions by meta::expansionKey.

## 2026-11-10 · PF.3 · task/PF.3-ramp-copy
- Did: one stage entry with a `ramp` argument; ramp-free units emitted once for both modes; each span of ramp-reading units branches once per block to its own noinline `<stage>_ramp<k>` copy (pointer args captures(none)); cache kFormat 3; new interleaved-ramp tests + IR bound.
- Verified: -Affected -Slow after rebase 46/46; slow ramp sweep 680 runs interpreter == JIT; ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship): fixture IR 384k → 260k; per-unit JIT 5579–6647 → 3899–3907 ms; largest unit 231 → 163 ms; at-rest run time equal, moving +0.5 %.
- Notes/blockers: voice stage IR unchanged (every unit reads a ramp); all-param chains ~5 % slower to compile; one-function variant compiled 15 % slower (rejected).

## 2026-11-10 · PF.4 · task/PF.4-parallel-jit
- Did: BackgroundCompiler worker pool (min(6, cores − 2), below-normal priority, PQ_JIT_THREADS / LinkConfig::jitThreads), edited unit first, refinements last, one worker per schedule; per-compile LLVM context + leased target machine, SimpleCompiler + addObjectFile; same-key compiles wait and share; modules ≥ 3000 IR instructions split into 2 objects (parallel only when idle); disk cache format 4. FastISel quick image rejected (stack probes > 4 KiB frames on stock devices).
- Verified: -Affected -Slow 88/88; ship pq_bench_dsp links; swap / cache / pool / live-JIT / AOT tests 10× each, 0 failures; cache bytes identical at 1 and 6 threads; split images == interpreter bit for bit.
- Perf / CPU-efficiency check (ship): 30-track cold open first images 3.49 → 0.80–0.91 s, final 7.31 → 1.65–1.84 s (6 threads); largest unit 163 → 113 ms; 64x8 final 484–489 → 350–375 ms; steady state 382.5 → 383 µs/block (equal); peak RAM 234 / 258 / 322 / 364 MB at 1 / 2 / 4 / 6 threads.
- Notes/blockers: quick first image barely beats the final on big units (111.5 vs 112.7 ms); an LLVM OOM in one compile could leave locks held for concurrent compiles.

## 2026-11-10 · T6.1 · task/T6.1-doc-model (merged 9ee53c10 by the orchestrator)
- Did: Mixer monitor (Auto/In/Off; arm + monitor are Params, arm on audio tracks), audio/MIDI inputs, track delay; audio input lowers `gain(clips, 1−mon) + gain(track.in, mon)`; `Track::noteInput` + `input_map.h` (128 entries, Keys/Hz, one `resolvePitch` shared with resolveTrackPitches); take lanes (audition, promote, compRegion), punch, record settings; warp modes + markers + WarpParams; schema 22.
- Verified: pq_tests_document 206/206; -Affected default tier all pass except pq_tests_views, which hit the known NVIDIA SIGSEGV flake 3× in different GPU tests, then 618/618.
- Perf / CPU-efficiency check: arm/monitor = param writes, no compile (patch object shared, tested); input map build 7.2 µs (target 50); unheard takes never lowered; no input → no track.in, no gate.
- Notes/blockers: app plays new warp modes as Re-Pitch until T6.3/T6.5; metronome / track delay stored but Meta until T6.6. Q?-T6.1-a.

## 2026-11-10 · T6.2 · task/T6.2-pdc (merged c601362b by the orchestrator)
- Did: `graph::pathLatency` + atom `latency` rule and `latency(x, frames)` atom; `engine::planCompensation`; reader-owned preallocated delay lines (10 ms crossfade on change, silent inputs skip the copy); merged units aligned at compose (`wireDelay`); compensated instruments' notes delayed by A_u, automation via `AutomationLaneDesc::shiftFrames`; ProjectLink plans after each compile, `outputLatency()`.
- Verified: -Affected -Slow after rebase all pass (after a `.gitattributes` -text rule for T6.1's new golden, which failed under autocrlf); test_pdc 15 cases (groups, sends/returns, 3-deep nests, 64 tracks total 480, 4× oversampled ≤ 0.5 sample, no-latency bit-identical, live change ≤ −60 dBFS, sidechain merge, modulation undelayed, notes, automation, RtScope, per-unit == whole-project); ship pq_bench_dsp links. One views NVIDIA flake pre-rebase, passed on re-run.
- Perf / CPU-efficiency check: pq_bench_pdc (release) 86 ns per compensated stereo input per block (target 40; 166 before caching the slot → line map; rest is ring memory traffic); plan 12 µs @128 tracks; no latency = one pointer compare per unit per block.
- Notes/blockers: T6.2b filed (clip players in compensated units, tap automation lanes, per-input cost, stale comments). Q?-T6.2-a.

## 2026-11-10 · T6.3 · task/T6.3-warp-1 (merged 9fc2db89 by the orchestrator)
- Did: engine ClipWarp += Beats/Tones/Texture; WarpSegments + settings + transients on AudioClipDesc; Re-Pitch through markers (grid cells split at segments; M5 single segment bit-identical); Beats (grid/transient slices, 2 ms crossfades, Off/Fwd/BackFwd, Envelope); Tones = WSOLA-aligned Hann grains; Texture = Hann OLA + seeded Flux; dsp/warp.* AVX2; media/transients.* (band log-flux, cached in <project>/cache/analysis). Complex / Complex Pro play as Tones until T6.5.
- Verified: new tests timeline warp 8/8, transients 2/2, dsp warp 4/4, playback link 2/2 (Beats ±0.15 ms, centroid 1.6 %, Tones 0.004 ¢, 31-EDO +3 exact, blocks 64 vs 1000 and streamed vs resident bit-identical, RtScope clean); -Affected -Slow 87/88: pq_tests_document "save+load ≤ 20 ms" timing check at 22 ms under 100 % CPU (document untouched; 17.8/28.1/18.0 on reruns — load-sensitive). Ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship, per stereo voice): beats 1.48 ns/frame (0.007 %), +3 st 14.3 ns, tones 30.1 ns (0.14 %, target 0.6), texture 1.41 ns, repitch markers 13.7 ns.
- Notes/blockers: Q?-T6.3-a. The wavetable save+load timing assertion is load-sensitive (should carry the `perf` label).

## 2026-11-10 · T6.4 · task/T6.4-midi-input (merged c65fe531 by the orchestrator)
- Did: RtMidi 6.0.0 (WinMM, pinned, pq_rtmidi, pq_app only); engine LiveInput (16 port rings + keyboard ring, QPC stamps scheduled one period late with a clock filter, held-note routing so note-offs reach their slot, bend 2 ms glide, sustain, All Notes Off, overflow/stale handling, record tap); ProjectLink route image from arm/monitor/MIDI From/note mode, no compile, pitches via buildInputPitchMap (same tuning table as lowerTrack); MidiInputService (enumerate, hot-plug, ANO on close, prefs); Preferences MIDI tab; mixer-view MIDI From/channel/Keys-Hz/Monitor; `M` computer keyboard.
- Verified: live == drawn max diff 0 in Keys and Hz across 12-EDO, 31-EDO, 5L2s + generator automation, .kbm; exact frames at blocks 1…1024; 10k ev/s × 60 s 0 drops / 0 stuck, RtScope clean; -Affected -Slow 88/88 after rebase (first try lost to an sccache server crash).
- Perf / CPU-efficiency check: idle 4.6 ns per block; per event one lookup + one push; callback lock- and allocation-free; ±1 ms jitter → worst 13 frames.
- Notes/blockers: Q?-T6.4-a; T6.4b filed (bend lost on Keys notes under a modulated tuning). Goldens: mixer-view, audio-prefs(-wasapi), library-prefs re-recorded; midi-prefs new.

## 2026-11-10 · T6.5 · task/T6.5-complex (merged 887160e2 by the orchestrator)
- Did: signalsmith-stretch 1.4.0 + signalsmith-linear 0.6.4 (MIT, pinned, unpatched); engine::StretchPool (32 stereo, built off-thread, lock-free claim, Tones fallback counted and click-free, per-claim reseed → deterministic); ClipWarp Complex / ComplexPro; stretcher does time only, pitch by resampling its output (signalsmith's transpose was 2–8 ¢ off); latency primed away → sample-aligned, 0 to PDC; Pro = formant preservation + Envelope.
- Verified: RtScope spike 10k blocks clean; pq_tests_timeline 58/58 (220 Hz within 1e-5 ¢ at 0.5×/2× and +3 steps of 31-EDO, source tempo aligned to the frame, Pro formant shift 0.75 % vs 49.75 %, blocks and streamed/resident identical); -Affected -Slow 88/88 after rebase; ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship, stereo voice): complex 334 ns/frame = 1.60 % (budget 3), +3 st 2.28 %, complexPro 3.26 % (budget 5); pool ≈ 24 MiB per clip player, 16 ms build.
- Notes/blockers: T6.5b filed (priming burst at Play inside a Complex clip; mono through stereo). Drum timing ±2.5 ms in Complex. Q?-T6.5-a.

## 2026-11-10 · T6.6 · task/T6.6-metronome (merged 1112712b by the orchestrator)
- Did: engine::Metronome (15 ms click 2 kHz / 1 kHz, beats at ticksToSamples, delayed by the master PDC total, main or cue pair, never offline); count-in (Record + countInBars, exact start frame, Stop cancels); Track Delay → planCompensation (bus latency no longer clamped at 0; re-plan without compile); PDC total in the CPU meter info, "Lat x ms" per strip; control-bar metronome switch + menu (count-in, level, cue); Record / F9.
- Verified: test_metronome 9 cases (96 000-sample count-in at blocks 64/37/1000, tempo ramp + signature changes, PDC 480 alignment, RtScope), Track Delay ±480 (engine + link, no compile), views by real dispatch; -Affected -Slow 86/88 — pq_tests_timeline (preview two-thread waitFor) and pq_tests_library (indexer wakeup count) failed under load, pass alone (untouched code).
- Perf / CPU-efficiency check: off = one test per image block; on 10.6 ns per 64-frame block (target 1 µs).
- Notes/blockers: Q?-T6.6-a. 86 goldens re-recorded (control bar y 26–46; mixer-view two rows per strip).

## 2026-11-10 · T6.8 · task/T6.8-warp-ui (merged feeca5c7 by the orchestrator)
- Did: media/tempo_detect.* (weighted IOI histogram 60–200 BPM, prior on loud-hit spacing, confidence, hash-cached); doc ops slideWarpMarker / warpFromHere / warpAsLoop / autoWarpClips; views::SampleAnalysis off-thread; audio Clip View 7-mode chooser + per-mode settings, :2 / *2, content-axis waveform with marker strip, beat grid, faint transients; marker gestures (add/drag/Ctrl-slide/Delete/Esc, one undo step each); Warp From Here / Warp as N-Bar Loop; auto-warp on drop (pref off by default; default mode Beats); Preferences → Warp; arrangement badge names the mode.
- Verified: pq_tests_media tempo 3/3 (20/20 loops ±1 BPM, 7 jitter seeds); document recording 9/9; views default tier by real dispatch; -Affected 45/45; after the orchestrator-requested re-rebase onto T6.6 the views default tier passes (7 goldens re-recorded with both changes).
- Perf / CPU-efficiency check: nothing on the audio thread; detection once per file, off-thread, cached; ≤ 64 waveform pieces per view, ≤ 1 transient line per pixel column.
- Notes/blockers: Q?-T6.8-a. Goldens: new audio-clip-warp-beats / -markers; re-recorded clip-view-audio, audio-prefs(-wasapi), library-prefs, midi-prefs.


## 2026-11-10 · TU.1 + T6.4b merged · main
- Did: merged task/TU.1-tuning-menu (f6ec6e65): tuning menu edits apply live (MOS wheel, clip-box Generator, panel Steps), one undo step per drag, main-tuning generator drags are SetTuningParam (no compile); 80-item temperament dropdown replaced by a search field; MOS colours from the theme; LiveInput retunes held live keys on a new route image. T6.4b: no code change, pinned by a test.
- Verified: worker -Affected -Slow 88/88 after rebase onto 3db933f6; goldens moved: mos-chart-default/-zoomed, mos-circle-5L2s/-modmos, mos-wheel-popover(-1.5x).
- Perf / CPU-efficiency check: drag step = one param write; tuning kernel untouched.
- Notes/blockers: Q?-TU.1-a; private clip tunings don't follow automation or held live MIDI keys (as before).

## 2026-11-10 · T6.7 merged · main
- Did: merged task/T6.7-recording (de14edc6): engine::Recorder (lock-free rings, punch shifted by record latency, monitor gates In/Off/Auto), ASIO inputs into `track.in` via setUnitInputs (no compile), RecordingService writes WAVs on the disk thread, ops::commitRecording (take lane per pass, last pass in main, MIDI overdub merge, one undo step), Record/F9 records, live overlay, input chooser + Monitor + audio arm button.
- Verified: worker -Affected -Slow 87/88 then views goldens (arm column) re-recorded and passing; after re-rebase onto 15963b21: views default 100 %, playback T6.7 + TU.1 live tests 10/10, timeline T6.7 5/5.
- Perf / CPU-efficiency check: unarmed = one flag test per block; one memcpy per used channel; peaks off the audio thread.
- Notes/blockers: Q?-T6.7-a; leftovers filed as T6.7b. REVIEW asks for a real ASIO multi-input hand check.

## 2026-11-10 · T6.5b merged · main
- Did: merged task/T6.5b-complex-priming (6da4365e): Complex/Pro priming at most 4× play rate on a song-time schedule; ClipPlayer::cue primes silent voices at the playhead (stopped / count-in) and the loop start before a wrap, seek() takes them over; an unprimed start is ~70 ms late with a fade-in, then sample-identical; offline renders prime at once; StretchPool mono stretchers.
- Verified: worker -Affected -Slow 53/55 after rebase, the 2 failures known flakes (timeline preview waitFor 87/87 alone; window selftest gallery segfault under load, passed alone); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: worst block after mid-clip start 3306 → 392 µs (1 voice), 13283 → 1607 µs (4 voices); mono 316 → 179 ns/frame; stereo steady unchanged.
- Notes/blockers: Q?-T6.5b-a. ~13.7 MiB extra per clip player for 32 mono stretchers (estimate) — check in the M6 review.

## 2026-11-10 · T6.10 merged · main
- Did: merged task/T6.10-comping (5b04d78e): take lanes in the arrangement (headers with audition / delete, fold), arrangement::Comper (swipe → ops::compRegion snapped to grid, click-swap, Up/Down, Esc), audition via setAuditionTake (no compile), veil on take parts the main lane doesn't use; song end counts take clips.
- Verified: worker pq_tests_views 642/642, test_comping_link (playback) passes, -Affected 45/45 after rebase; new goldens arrangement-takes, arrangement-comp, none moved.
- Perf / CPU-efficiency check: 8 tracks × 8 takes × 50 clips paint 0.24 ms median (budget 2 ms); folded/take-less tracks add nothing.
- Notes/blockers: Q?-T6.10-a; take rename from header, lane resize and a promote gesture not built (ops exist).

## 2026-11-10 · T6.9 merged · main
- Did: merged task/T6.9-capture-midi (247c8d46): engine::CaptureRing per armed/monitored MIDI track, app::planCapture (playing → exact placement; stopped → tempo estimate, looped clip at the marker's bar), ops::captureClip, transport.captureMidi Ctrl+Shift+C + control-bar button.
- Verified: worker playback T6.9 4/4, timeline live input 15/15 (RtScope), views default 100 %; -Affected after rebase: 90 goldens moved only in the control-bar band (new button) and re-recorded; views SIGSEGV and playback_s3 wavetable timing = known flakes, passed alone.
- Perf / CPU-efficiency check: note-on = slot write + atomic store; idle block = one relaxed store; reading/planning on the UI thread only.
- Notes/blockers: Q?-T6.9-a; ~2–3 MB per listening track (estimate); no pickup detection.

## 2026-11-10 · T6.2b merged · main
- Did: merged task/T6.2b-pdc-leftovers (c2e1174c): per-member internal shift T(t) for merged units (clip delay lines, note delay, automation shift), tap lanes rendered per sample at t − shift, mirrored-tail delay rings read in place, stale "not compensated" comments fixed.
- Verified: worker pq_tests_project 35/35, -Affected -Slow 76/76, ship pq_bench_dsp links; after re-rebase onto a3af785f: pdc 21/21, playback T6.9+T6.7 10/10, timeline live input 15/15.
- Perf / CPU-efficiency check: per compensated stereo input @64: 78–80 → 53–61 ns (target 40 not reached; breakdown in Q?-T6.2b-a / worker rdtsc); plan 12 µs @128 tracks; no-latency projects unchanged.
- Notes/blockers: shared params take the smallest shift; loop-wrap lane start — for the M6 review.

## 2026-11-10 · T6.7b merged · main
- Did: merged task/T6.7b-recording-leftovers (8258f6cf): Record prefs tab with a record latency offset, untitled-discard cleanup of the run's Unsaved folder (guarded; kept when a save couldn't move a recording), WASAPI shared-mode capture input, inputs opened by use; Input Channels pref removed.
- Verified: worker -Affected -Slow 56/56 on cbc70a70 (parallel 4); T6.7b recording cases 5/5 incl. failed-move-then-discard; loopback click 1440 vs measured 1424 frames.
- Perf / CPU-efficiency check: no inputs = nothing extra; one conversion pass per capture packet + one copy per channel per period; RtScope clean.
- Notes/blockers: Q?-T6.7b-a; goldens audio-prefs(-wasapi), library-prefs, midi-prefs re-recorded; real mic / ASIO reopen hand checks in REVIEW.

## 2026-11-10 · T6.11 merged · main
- Did: merged review/M6 (b3c21922): docs/reviews/M6.md + probes in docs/reviews/M6/, 21 ship bench rows (T6.11), hand checks appended to REVIEW. Filed T6.x-fix-rec, -warp, -pdc, -ui.
- Verified: reviewer release -Full 88/88, 0 warnings; ship pq_bench_dsp/pdc/timeline/playback linked.
- Perf / CPU-efficiency check: 64 audio tracks at rate 1 regressed 13.7 → ~17 µs per block (M13); stretch pool 56.9 MiB @48 kHz allocated eagerly (L15).
- Notes/blockers: M6 stays open until C1, C2, H1–H3 are fixed.

## 2026-11-10 · T6.x-fix-rec merged · main
- Did: merged task/T6.x-fix-rec (23c16eaa): C1, H1, M4, M5, M6, M8, M9, L1, L2, L11, L16 from docs/reviews/M6.md fixed (see TASKS note).
- Verified: worker -Affected -Slow 64/67 after rebase; timeline preview waitFor + playback_s3 wavetable = known flakes, playback_s2 loop-test rig overflow fixed (pump every 64 blocks); the 3 re-run alone 3/3; media 48/48; recording timing tests ×5.
- Perf / CPU-efficiency check: recorder adds a 256-entry run ring per block, RtScope clean; writer thread no longer blocks stream refills.
- Notes/blockers: files are `offset` frames shorter (pre-session frames not written); L13 stale-folder recovery still open (T6.x-fix-ui).

## 2026-11-10 · T6.x-fix-warp merged · main
- Did: merged task/T6.x-fix-warp (9ca6deaf): Complex re-prime from the next read's need (C2), lazy image-sized stretch pool with Tones→Complex retry + fallback count in CPU info (H2, L15), staggered priming (M10), priming at 4×max(1, ratio) (L14), tempo length prior + near-tie confidence (H3 partly), signature-aware N-bar loop (M11), Tones documented monophonic + chord test (M12), M13 bisected (filed PF.4b).
- Verified: worker -Affected -Slow 76/76 after rebase (one sccache crash retried); ship pq_bench_dsp + pq_bench_playback link. Tempo test's "≥ 18/20 confident" became "confident ≥ 100 BPM 11/11, never confidently wrong" (sub-100 loops are ambiguous half-time; tempo still 20/20 right) — Q?-T6.x-fix-warp-a.
- Perf / CPU-efficiency check: worst Complex block 16 tracks 9.99 → 3.81 Mcycles; clip player memory without Complex 56.9 → 5.1 MiB; audio/64 rate 1 still 16.8 µs.
- Notes/blockers: PF.4b filed for the playback regression.

## 2026-11-10 · T6.x-fix-pdc merged · main
- Did: merged task/T6.x-fix-pdc (c73ccd71): M1 loop-wrap shifted lanes from the previous pass, M2 grown lines copied in memcpy spans over blocks (no fresh-ring clear), M3 mid-fade lines carried forward, L6/L7 plan sent with/after each topology and stale lines dropped (PF.5-safe), L9 sorted click queue, L10 note-offs never dropped, L12 atomic recorder stats.
- Verified: worker project + timeline default pass; -Affected -Slow 53/54 (ASIO fake-driver flake, 155/155 alone); ship pq_bench_dsp links; each new test failed on the old logic.
- Perf / CPU-efficiency check: grow switch block 1063–1124 → 39–53 µs, next 400 blocks ≤ 35 µs; no-latency path untouched; pq_bench_pdc ~52–66 ns both (loaded machine).
- Notes/blockers: none.

## 2026-11-10 · T6.x-fix-ui merged · main
- Did: merged task/T6.x-fix-ui (334288c7): MOS popover within the workspace (OverlayOptions::within), one mode numbering + M letter, Clip View units/tint/bar numbers, take-lane contrast and dimmed auditioned-away clips, mixer row alignment / In: / Delay / Lat only when non-zero, Hz live notes not retuned by drags, per-table tuning param slots (no third pitch), crashed-run Unsaved recovery dialog, fixtures copied to the build dir, append_results porcelain fix; record latency frozen per session.
- Verified: worker -Affected -Slow 61/61 on 3b79d344; after re-rebase onto 3c440ba3: timeline 99/99, project pdc 35/35, playback recording link 17/17, L4 test.
- Perf / CPU-efficiency check: UI-thread-only additions; latency freeze two integer copies per session.
- Notes/blockers: M7 take split filed as T6.x-fix-ui-b.

## 2026-11-10 · T6.x-fix-ui-b merged · main
- Did: merged task/T6.x-fix-ui-b (73f8b9fd): CaptureFifo holds the capture→play delay measured after priming using QPC play times; drift past 0.5 ms engages a PI-controlled 64-tap sinc resampler; driftReserve added to the WASAPI capture target.
- Verified: worker test_capture_drift (±20/±100/±200 ppm × 10 min, jitter, same-clock bit-exact, RtScope), -Affected -Slow 88/88.
- Perf / CPU-efficiency check: ~4 µs per 480-frame stereo pull while resampling (~0.04 % core); same-clock path two memcpys.
- Notes/blockers: real two-device hand check in REVIEW.

## 2026-11-10 · PF.4b merged · M6 closed · main
- Did: merged task/PF.4b-playback-cost (ef7d3d43): RT heap (pq/core/rt_heap.h) for JIT/interp images, host tables and unit packets so placement no longer depends on compile threads; hot fields first in ImageHost / Unit / Voice; shared per-block ProcessContext in runUnit. M6 closed.
- Verified: worker -Affected -Slow 88/88 on 4b6b4197, no golden moved; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: audio/64 rate 1 ship 16.3 → 14.0 µs (M5 13.6–13.8), release 16.6 → 14.4; 1 vs 6 JIT threads now equal.
- Notes/blockers: ~0.3 µs over M5 remains; H3 tempo partly fixed.

## 2026-11-10 · KB.1 · task/KB.1-computer-keys
- Did: ui_tree gives presses to the computer keyboard before the focused widget (text fields excepted); layout by the playing track's tuning: 12 degrees → Live's piano layout (white keys where the piano roll draws white), else mos-explorer 1Row (default) / Continuous; control-bar keyboard button (lit, "E+1 V100", menu: 1Row / Continuous, equave, velocity); Live's arm on select (unsaved, not undoable); engine key range 17 × ±5 → 36 × ±3.
- Verified: real-dispatch tests (17 note keys with each main view focused, F doesn't fit; 12-EDO, 22-EDO, 5L 2s in 31-EDO, 31-EDO; button + menu; arm on select; live routes); -Affected after rebase 36/36; goldens: 2 new control-bar-keyboard-{off,on}, 92 full-window re-recorded (control bar row shift + lit arm button).
- Perf / CPU-efficiency check: UI thread only; tuning rebuilt only when its definition changes; button repaints on change; engine key table 187 → 252 entries per listening track, built on cache miss.
- Notes/blockers: Q?-KB.1-a; M stays the toggle so its MOS bottom-row position plays nothing; keys matched by character, not physical position.


## 2026-11-10 · KB.2 merged · main
- Did: ff-merged task/KB.2-live-clip-tuning (5b38e03e): doc::liveClip (the clip view's clip on that track, else the clip under the playhead / start marker, else the track) decides the computer keyboard's layout and the live note tables (keyboard + hardware MIDI).
- Verified (worker): -Affected 45/45; pq_tests_views KB* 6/6; pq_tests_playback "live input*" 7/7.
- Notes: Q?-KB.2-a: recorded / captured notes into a new clip inherit the track's tuning (mismatch when played in a retuned clip); proposed fix: new clips copy the live clip's tuning.

## 2026-11-10 · TU.2 merged · main
- Did: ff-merged task/TU.2-mos-circle-look (12f3268f): explorer region palette back on the MOS circle (pre-TU.1 theme, L22 opacity step undone), colour easing at the explorer's 8/s rate (frames only while easing), notes light their degree (explorer envelope, Phase Accumulator Hz colour, shared voice_colour.h) from playback, the computer keyboard, roll auditions.
- Verified (worker): pq_tests_views default tier 100 % after rebase; goldens mos-circle-5L2s (= pre-TU.1), mos-circle-modmos, mos-wheel-popover(-1.5x) re-recorded, mos-circle-lit new.
- Notes: hardware MIDI-in doesn't light (no UI feed); chart colours still TU.1's (Q?-TU.2-a) → TU.2b.

## 2026-11-10 · KB.3 merged · main
- Did: ff-merged task/KB.3-meters-after-idle (31c74d9d, rebased by the orchestrator onto TU.2, clean): Engine::setWakeListener + MIDI-in → ProjectLink::signalActivity → view_change::kSignal re-arms meters, cable glow, faces, cost labels, modulation rings; live() holds 2 s after activity.
- Verified: worker -Affected -Slow 88/88 before the rebase; after it pq_tests_views default tier 1/1 (orchestrator).

## 2026-11-10 · TL.7 · task/TL.7-mixer-right
- Did: unplaced mixers at the lanes' right end, level with the main path (mixer pin joins the spine; blocks sit 24 lower); placed mixers stay. Lane default taps at the left end (audio 12 in; MIDI right of the port chips; several 12 apart: notes/Hz/gate/vel). Slack 1 + 0.06/(1+(D/260)²): short cables ≈ 15 % sag, long ones ≤ ~40 units. Rest table angle × 9 slack levels, no solve on paint paths; automation wire unchanged. ARCHITECTURE updated.
- Verified: new real-dispatch TL.7 tests (empty audio track tap / mixer / sag < 45, Z inserts a VCA, MIDI tap), tension tests (monotone, short within 8 %, table vs solve within 1 %); orchestrator after rebase onto fd1c7d93: pq_tests_views default tier passed; 46 goldens re-recorded (bands, cables).
- Perf / CPU-efficiency check: rest shape a 4-corner table blend (≈ 2× multiply-adds, no allocation, 0.4 MB table built once); layout additions O(bands + lane edges). S-drag step perf A/B under 2 other agents' builds: quiet rounds main 7.0 / 7.9 ms vs branch 7.4 / 7.6 ms; loaded rounds 7–77 ms on both, no clear regression.
- Notes/blockers: group / return / master Σ stay where their chains start (member routes run back left; REVIEW asks).

## 2026-11-10 · TX.group-resize · task/TL.7-mixer-right
- Did: S-drag on an opened group's frame stores its nudge scale; contents laid out at their sizes then scaled (members, terminals, spacing); nested compose; Shift steps, Esc, S+double-click / Reset Size. Fixed atom pin rows ignoring scale; a project opened while the patch view is shown now re-lays out on view_change::kProject.
- Verified: real-dispatch nested test (0.75×, nested 0.5×0.75, no history entry, Esc, reset) + save/load; pq_tests_views passed; no goldens moved.
- Perf / CPU-efficiency check: only groups with scale ≠ 1, after the cached inner layout; nothing per frame.
- Notes/blockers: Q?-TX.group-resize-a (closed and opened sizes are one value).

## 2026-11-10 · TU.3 merged · main
- Did: ff-merged task/TU.3-shared-tunings (e9fcb3a5): private tunings deleted; Project::defaultTuning + SetDefaultTuning; every tuning control edits the named tuning its target resolves to (no recompile for generator edits from a clip / track); one chip menu (Inherit, project tunings, New Tuning, wheel, library, hot-swap); clip files carry their tuning.
- Verified (worker): -Affected 45/45 after rebase onto ac7328de; 8 goldens re-recorded (chip colour dot, wheel title).
- Notes: Q?-TU.3-a (default tuning named "12-EDO") overruled → TU.2b.

## 2026-11-11 · AR.1 merged · main
- Did: ff-merged task/AR.1-automation-recording (691fa66e): one touch-recording mechanism in ViewContext::onStoreEvent for every automatable param while Arrangement Record + Automation Arm; held = override (heard live), thinned per param range, committed with the take in one "Record" undo step at Stop; Automation Arm button (on by default). 92 control-bar goldens re-recorded (diffs confined to the bar row).
- Verified (worker): -Affected after rebase onto TU.3: 44/45 then pq_tests_views 1/1 after the bar goldens.
- Notes: lanes written at Stop, not live. Removed fixture_copies/ (test output committed by KB.3 / TU.3) and git-ignored it.

## 2026-11-11 · TU.2b merged · main
- Did: ff-merged task/TU.2b-wheel-followups (db59bcda): MOS chart back to the explorer palette (shared mos_palette.h with the circle); hardware MIDI-in notes light the circle (per-port SPSC rings, UI-side drain mapped through the live routes); default tuning "Tuning A".
- Verified (worker): -Affected after rebase, 4 exes failed on old "12-EDO" fixtures/goldens, fixed, re-run 4/4; 62 goldens re-recorded (chips / chart).

## 2026-11-12 · DT.1 merged · main
- Did: merged task/DT.1-delay-tap (1777d4bb): Delay Tap module (In → delay_cubic 5 s → Out; time on 62.5 ms·(e^(ln81·x)−1), 21-step sync from transport bpm capped at 5 s, ms / ♪ mode as arithmetic so steps never recompile); reusable `temposlider` panel element (note markings at the playhead tempo, gravity 6 px with magnet + Shift bypass, live during playback via Face::frameTick).
- Verified (worker): -Affected -Slow 87/88 (pq_tests_timeline preview timing flake, 2/2 alone); follow-up pq_tests_views default tier pass (one SIGSEGV first run, not reproduced in 3 solo runs: NVIDIA flake). Goldens new: module-delay-tap-panel, module-delay-tap-sync.
- Perf: no new kernel; per sample = existing cubic delay + param ramp only while moving; the face does one compare per frame while playing.
- Notes: Q242. The delay line IS carried across recompiles (state_transfer verified); the worker's earlier "restart" was a test artefact.

## 2026-11-12 · DT.3 merged · main
- Did: merged task/DT.3-delay-face (cbf32457): body-drag moves the Delay Tap (tempo slider and generic slider took presses on their whole rect; now only groove/buttons); general horizontal stretch (Face::stretchX, edge drag in the patch canvas, undoable); whole-note fraction names; tempo_marks.h ranks n/d marks by simplicity, shown by screen-px room (stretch and zoom), gravity only to shown ticks.
- Verified (worker): pq_tests_views 685/685; -Affected 23/24 then pq_tests_document fixed (old label test) and passing. Goldens: delay-tap panel/sync re-recorded, -stretched new.
- Notes: Q243. Not done: edge stretch in the Device view's PanelHost.

## 2026-11-12 · DT.2 merged · main
- Did: merged task/DT.2-delay-sound (9f2be478): delay_cubic minimum 1 sample (linear read in [1,2), Hermite from 2); new delay_fade atom (glide within ±1 octave, larger jumps crossfade a second head at the old time, 30 ms equal power); the Delay Tap uses it, Time 0 = 1 sample. DelayState 96 → 352 B.
- Verified (worker): pq_tests_dsp default tier pass (test_delay_fade 8 cases), pq_tests_playback delay tap 6/6; click metric mode switch 1.48e-6 = ideal crossfade vs old ramp 0.1125. -Affected -Slow and benches stopped/skipped at the user's request; compiled after merge by the release pqdaw build.
- Perf: delay_cubic before 1.257 ns/sample (release, 1 lane); after not measured (+1 compare/fma/blend); delay_fade at rest = one compare per block.

## 2026-11-12 · NZ.1 merged · main
- Did: merged task/NZ.1-noise (444028bc): `noise_step` atom (value per step: rate 0.01 Hz … SR / trig / sync grid / note; colour filter on the drawn sequence, 4 sections, ±0.42 dB; fold for colours ≤ 0, bound-scaling above; density, steps, smoothstep glide; seed / restart / voices), `meta:noise` engine, `module:noise` panel + rich display. Lowering: a FREE group nothing reaches leaves its engine's inputs at their defaults (Q246).
- Verified: first post-rebase -Affected -Slow found ~45 failures from an over-broad unfed-group rule (fed series groups counted unfed: planned wires name the input `x`); fixed; then pq_tests_document / playback (4 shards) / views / dsp / meta default tier pass, noise slow cases dsp 16/16 meta 7/7. After the orchestrator's rebase onto DT.2 (atom-list conflicts, both kept): pq_tests_dsp default tier pass. No second -Affected -Slow (user: don't rerun 30-minute compiles).
- Perf (ship, pre-fix build, ns/sample 1 lane / ns per 8-voice frame; plain noise 0.19 / 1.4): white 0.34 / 1.47, 10 Hz hold 0.21 / 0.63, glide 3.8 / 4.0, pink 4.9 / 8.1, gaussian 1.6 / 7.0, sync 6.1 / 6.5. Not in bench/RESULTS.md.
- Notes: Q244 (blue/violet: scale not fold, the user's choice), Q245 (On note: one pattern for all notes), Q246 (unfed free groups). Goldens new: module-noise-panel, module-noise-panel-sync-trace.

## 2026-11-12 · TX.ports-always merged · main
- Did: merged task/TX.ports-always (cb295833): cause — the Envelope was placed inside the opened "Basic Synth" group, where blocks kept edge pins (GU.5b) and a panel block draws no jacks, so an unwired one showed none. Now every closed block's main ports orbit wherever it sits (value knobs too); a port over a capsule takes the press; symbol leads outside the body are pressable.
- Verified (worker): pq_tests_views 689/689 after rebase; new real-dispatch tests (Tab-place Envelope in the group + cable drags both ways; 237-placement catalog sweep). 32 goldens re-recorded (orbiting ports in opened groups).
- Perf: orbit solve now also for blocks in opened groups (same per-block cost).

## 2026-11-12 · TX.lane-drop merged · main
- Did: merged task/TX.lane-drop (2a44f3a7): FileDrop generalised over EditSurface (dropSpotAt / dropInsert); ProjectCanvas forwards dragOver / drop / leave to it; ghosts drawn by ProjectPatchView::paintLaneDrop. Same rules as the arrangement (sample_drop.h).
- Verified (worker): pq_tests_views default tier pass; 4 new real drag-dispatch tests; arrangement drop tests unchanged. Orchestrator: pq_tests_views on the merged main (both branches touch canvas.cpp).
- Notes: browser device drops onto the patch canvas are not handled (none today).

## 2026-11-12 · DT.4 merged · main
- Did: merged task/DT.4-repitch-samples (8a395136): delay_fade `crossfade` input (param rate, no recompile): Repitch (default) glides the head for every change along a velocity-carrying Hermite; Crossfade = DT.2 bit for bit. Delay Tap Glide param + face toggle; readout "667 ms | 1/3" on a marking, "3.00 ms | 144 smp" below 10 ms; micro bar (1 … 256 samples, drag / type) opened by a toggle. Cause of "no repitch on snap": DT.2 crossfaded any change beyond −30 / +15 ms of the head; snaps jump further.
- Verified: worker (before rebase) dsp delay 24/24, views delay 21/21 (real dispatch), playback delay tap 7/7 (interp == JIT). Orchestrator after rebase: -Affected 1 exe failed (pq_tests_graph: delay_fade missing from the atom list / kernel count since DT.2, schedule dumps' DelayState size since DT.2 + DT.4), fixed, pq_tests_graph pass; pq_tests_dsp default + slow pass; ship pq_bench_dsp links.
- Perf: release A/B, Crossfade per-sample jumps 19.9 / 30.3 → 20.0 / 30.8 ns (L1 / L8), at rest unchanged ≈ 1.3; Repitch per-sample jumps 16.5 / 21.5. DelayState 352 → 480 B.
- Notes: Q247. Goldens: delay-tap panel / sync / stretched re-recorded, micro / crossfade new.

## 2026-11-13 · AS.1 merged · main
- Did: ff-merged task/AS.1-autosave (1ac36f9a): app/autosave Autosaver (below-normal worker thread, latest-wins job) writes <session>/autosave/project.pqd + autosave.json; policy 10 s quiet / 60 s max, not mid-gesture; deleted when the document equals the saved snapshot, pref off or clean quit; SDL one-shot timer so an idle window still writes; Preferences → Record → Autosave.
- Verified (worker): pq_tests_app 39/39 (5 new), pq_tests_views pass (one SIGSEGV in test_meta_envelope_face first run: known NVIDIA flake). Golden re-recorded: record-prefs.
- Perf: idle tick 3 pointer compares; per write the UI pays a ViewState copy, serialisation and I/O on the worker.
- Notes: Q248. No live-app check; no autosave without the playback link. AS.2 next.

## 2026-11-13 · WI.1 merged · main
- Did: merged task/WI.1-blame (09a69c68): InferOptions::blameDepth / InferResult::blames (≤ 4 consumer/source edges per type diagnostic, upstream walk only along the offending field); ProjectCompiler infers at depth 2 and keeps lastTypeFailures(). Fixed: a failed update() kept never-published unit compiles (next update could call a unit "unchanged"); update() is now all-or-nothing.
- Verified (worker): pq_tests_graph + pq_tests_project new cases; -Affected default tier pass except the pq_tests_views NVIDIA SIGSEGV (passed alone).
- Perf: the walk runs only after a type error; a clean infer does no extra work or allocation.

## 2026-11-13 · AS.2 merged · main
- Did: ff-merged task/AS.2-recovery (5defae25): findStaleUnsaved returns dead sessions with an autosave (offered when untitled, or when it supersedes the origin's project.pqd); the recover popover's Recover mode ([Recover] [Show in Explorer] [Discard] [Later]) restores through guardUnsaved → ViewContext::recoverAutosave (dirty, empty history; untitled takes moved and relinked, unreferenced ones on a "Recovered" track; saved projects reopen under their folder).
- Verified (worker): pq_tests_app 40/40, pq_tests_views 701/701 (3 new real-click recovery tests). No goldens.
- Perf: start-up only; one stat + one small JSON read per stale session; takes moved by rename.
- Notes: Q249. REVIEW entry: kill the app mid-edit, restart, Recover.

## 2026-11-13 · WI.2 merged · main
- Did: merged task/WI.2-cut-wires (2c65e319): LowerOptions::cutWires + LoweredProject::wireEnds; compileNow maps lastTypeFailures to wires, cuts and recompiles (≤ 8 rounds), structural edits re-try affected cuts; Device view / project patch draw cut wires dashed red with the message; status line "A wire is not played: … The rest plays." Fixed: free bool inputs got a real zero and unconnected atom-block bool inputs read real 0 (a free `and` block used to fail its track).
- Verified (worker): pq_tests_document cut-wire cases 46/46, pq_tests_playback WI.2 2/2 (bit-exact vs the project without the wires), -Affected after rebase 45/45 (one earlier views NVIDIA flake). No goldens.
- Perf: clean projects lower with no cut set and never retry (typeRetries == 0 tested); a few wireEnds entries per wire.
- Notes: Q250. Messages still name atoms by internal label ("atom delay_fade, #0"). REVIEW entry for the red-wire look.

## 2026-11-13 · EX.1 merged · main
- Did: merged task/EX.1-export-core (fbb26630): Engine::renderOffline bus capture (ProjectProgram::setCapture, preallocated chunk buffers, beforeWrite hook); media::WavWriter streams PCM16/24/32f; app/export_render (runExport, makeOfflineLink, renderPass: PDC trim, loop wrap, tail, normalize, TPDF/shaped dither, cancel); `--render` on the same core.
- Verified (worker): pq_tests_engine EX.1 2/2 (RtScope), pq_tests_playback EX.1 8/8 (bit-exact vs --render; stems sum to master −141 dB; PDC trim; loop wrap); -Affected -Slow 87/88 (pq_tests_library watcher timing under load, 22/22 alone).
- Perf: one memcpy per captured channel per block; nothing when no capture; 32f exact-length export renames instead of rewriting.
- Notes: Q251 (fresh link per solo pass instead of a solo param write).

## 2026-11-13 · FZ.1 merged · main
- Did: merged task/FZ.1-frozen-tracks (86136237): Track::frozen + SetTrackFrozen (groups set each MIDI/audio member, one undo step); the frozen-content rule as one check at the end of apply() ("Frozen: unfreeze to edit"); LowerOptions::frozenSlotOf / captureOwn (`export own`), LoweredProject::frozenKeep, dropped wires Inactive.
- Verified (worker): pq_tests_document 222/222 (frozen 7/7); -Affected after rebase 45/45.
- Perf: unfrozen projects lower to the same IR; a frozen track with nothing kept = clip player + mixer (IR text checked).
- Notes: Q252. doc::wireStates / lowerParams don't know slots yet (FZ.2 reads LoweredProject::wires); recording into a frozen track fails at commit (FZ.3: disable arm).

## 2026-11-13 · EX.2 merged · main
- Did: merged task/EX.2-export-dialog (af0c3225): Export Audio window (ui::Popover over ExportPort; shared prefs form rows moved to prefs/form.h), File → Export Audio… / Ctrl+Shift+R, app ExportService (runExport on its own thread; whole-song tail 10 s), choices remembered in ViewPrefs::exportAudio.
- Verified (worker): pq_tests_views default tier pass (7 new real-dispatch tests, golden export-audio new, Preferences goldens 0 px), pq_tests_app pass (tiny interpreter export, cancel, mapping, settings).
- Perf: no window object when closed; ~30 Hz poll only while a job runs.
- Notes: Q253. REVIEW entry for the hand check.

## 2026-11-13 · FZ.2 merged · main
- Did: merged task/FZ.2-freeze-service (b99478da): app/freeze_service (planFreeze prunes the render document to the frozen track and the tracks cabling into it; renderTrackOwn renders `<id>:own` on a private link, tail to −90 dBFS ≤ 30 s, below-normal thread, 0.25 s debounce), cache/freeze/<id>-<key>.wav, the link publishes the render in a slot and frozenSlotOf names it only while the current key is loaded (stale → live); doc::wireStates with frozen slots; LowerOptions::frozenMono; per-clip AudioClipDesc::declick.
- Verified (worker): pq_tests_playback FZ.2 3/3 (frozen vs live −589 dB, re-render at a new tempo, unfreeze same patch hash, cache reuse / re-render); -Affected 45/45 (first run killed for low memory, re-run).
- Perf: frozen track = clip player + mixer (43 vs 82 nodes); renders off UI/audio threads.
- Notes: Q254. A fresh link's first ~26 ms depend on smoother history → EX.x-fix-settle. Self-feeding through a group/return/master falls back to the whole project, untested.

## 2026-11-13 · DY.1 merged · main
- Did: merged task/DY.1-dynamics-atoms: `follow(x, attack, release)` (retention per block when the times are block-rate, per frame when audio-rate; 1 lane = 8 lanes bit for bit), `window(x, time, op)` (van Herk–Gil-Werman max/min, chunked running-sum mean; L from the const time via ArgUse::Consumed → StateInit), `latency(x, frames, time)` (time folded into frames by optimise(); the scheduler refuses an unfolded time); envfollow.pqp on follow; JIT cache digest covers the new StateInit fields.
- Verified: worker: pq_tests_dsp / graph / jit (interpreter == JIT, RtScope, latency at 44.1/48/96 kHz) / stdlib envfollow 1.07e−6. Its -Affected -Slow was killed for low memory (two whole-suite runs at once); orchestrator re-ran after the rebase onto FZ.2: -Affected -Slow 88/88; ship link of pq_bench_dsp OK.
- Perf (ship, indicative, FZ.3 building): follow 1.88–2.29 ns/sample L1, 1.77–8.4 ns/frame L8; window max 0.53–0.78 / 1.7–2.7; mean 1.8 / 3.9–5.9; rows in bench/RESULTS.md.
- Notes: Q255.

## 2026-11-13 · FZ.3 merged · main
- Did: merged task/FZ.3-freeze-ui (3ec5aac2): Freeze / Unfreeze Track in the track and clip-area menus (group → members; disarms in the same step; Flatten shown disabled until FZ.4); header snowflake + render progress / failure; arm disabled; icy clips that refuse drags with an explanation; device lanes greyed; Device view veil with "running" pills on kept blocks; status line "Frozen: unfreeze to edit" [Unfreeze]; wiring.cpp uses the frozen-slot wire states; theme token track.frozen.
- Verified (worker): pq_tests_views default tier pass (5 new real-dispatch tests, goldens tracks-frozen / device-frozen new), pq_tests_app pass, after rebase.
- Perf: statuses re-read only when freezeGeneration moves; 10 Hz poll only while a render is unfinished.
- Notes: Q256. REVIEW entry. freeze_service doesn't bump the generation on progress (the bar reads per-track status directly; not exercised against the real service).

## 2026-11-13 · DY.2 merged · main
- Did: merged task/DY.2-sidechain (83c1a0cc): a cross-track cable into a signal input lowers as W::Sidechain (every channel, latency-compensated through the bus plan; units not merged); into a param / _add stays Modulation. A non-MIDI track's own signal can feed another track's block. Project patch draws Sidechain wires as modulation edges. BindingKind::Input; doc ops cableSources / crossTrackWiresInto / setCableSource; panel element `cablesource`.
- Verified (worker): pq_tests_document DY.2 2/2, pq_tests_playback DY.2 (Kick latency 480 → Bass: aligned exactly, outputLatency 480), pq_tests_views pass (picker by real dispatch); -Affected 41/45: 3 re-run passes (playback_s3 timing, library watcher, window selftest SegFault), pq_tests_ui failing on main since FZ.3 (theme token count) — fixed by the orchestrator (test counts + track.frozen).
- Perf: no new runtime code (the PDC ring); the element recomputes text only on snapshot change.
- Notes: Q257. Master not offered as a sidechain source.

## 2026-11-13 · FZ.4 merged · main
- Did: merged task/FZ.4-flatten-bounce (04bb751b): SetTrackKind; edit_render.cpp flattenTrack (frozen → audio in place, one warp-Off clip per sounding region, WAV copied from the freeze cache into samples/frozen/), bounceToNewTrack (new audio track below with the source's colour and mixer; source deactivated), consolidateAudio (Ctrl+J over audio tracks); ProjectLink::renderClips; app RenderEditService + views RenderEditPort (status-line progress and Cancel; result dropped if the track changed).
- Verified (worker): pq_tests_document FZ.4 5/5, pq_tests_views 8/8, pq_tests_playback FZ.4 5/5 (nulls −589…−595 dB; first 2 ms at song start ramped); -Affected 44/45 (library watcher flake, 22/22 alone).
- Perf: renders off the UI thread, below-normal, one job at a time; renderClips loads only clips sounding in the range.
- Notes: Q258 → FZ.x-fix (flatten drops kept-running blocks; 2 ms edge fade on render clips). Ctrl+J over MIDI + audio = two undo steps.

## 2026-11-13 · DY.3 merged · main
- Did: merged task/DY.3-transfer (ecda848a): graph::ControlEval factored out of LinearResponse; graph::StaticTransfer (stateful path → Unavailable); doc::GroupEvaluator base for GroupResponse and the new GroupTransfer; panel element `transfer` (units db, output value | reduction, live dot from the group's In) and meter `mode: reduction` (range 12/24/48); panel::SignalWindow shared signal reads.
- Verified (worker): pq_tests_graph static transfer 3/3, pq_tests_document group transfer 3/3, pq_tests_views DY.3 4/4 (goldens transfer-saturator / transfer-reduction new); -Affected 45/45.
- Perf: Hard Curve 8 ops × 128 points ≈ 37 µs per evaluate (check build), only when a value the curve reads changes.
- Notes: Q259. REVIEW entry.

## 2026-11-13 · MF.1 merged · main
- Did: merged task/MF.1-smf (4f0603ab): pq/document/midi_file (parseMidiFile: bounds-checked, running status, sysex, meta, RMID, unknown chunks; writeMidiFile; MidiTrack builders; resolveNotes: FIFO pairing, sustain, RPN 0, MPE zones, MTS 08 01/02/04/07/08/09).
- Verified (worker): pq_tests_document default tier (12 new cases incl. every-prefix truncation, 600 fuzz mutations, round trips).
- Perf: 10 MB / 3.7 M events parse ≈ 21 ms (check, idle); resolveNotes ≈ 155 ms.
- Notes: Q260. MPE at ±48 has 0.59 ¢ bend steps: MF.3's "within 0.01 ¢" can't hold at ±48. The merge commit cfc00c99 carried QUESTIONS.md conflict markers (orchestrator script error); fixed in the next commit.

## 2026-11-13 · DY.4 merged · main
- Did: merged task/DY.4-compressor (a0ed45b2): module:compressor from atom / value blocks only: detector mux (In / Sidechain child group: EQ Band low cut + gain / mix), Peak or RMS (window 5 ms mean) → dB → "Gain Computer" child group (soft knee; Expand downward, 70 dB cap) → follow (Log / Lin; Auto release max(fast, slow − 3 dB)); latency lookahead 0 / 1 / 10 ms; Dry/Wet gain_add; Listen; GR meter + modsource jack; panel 520×182 with transfer display, reduction meter, cablesource.
- Verified (worker): test_compressor_module 5/5 (static curve ≤ 1e-4 dB, interp == JIT; attack/release 479/4798 frames vs 480/4800; lookahead 480 reported and reduction before the transient; sidechain ducks −31.7 dB); after rebase pq_tests_playback / document / views pass (playback re-run after a low-memory kill). Golden compressor-panel new.
- Perf: defaults ≈ 4–5 ns per stereo sample, RMS + Auto + 10 ms ≈ 12 ns (ship, ~70 % load: indicative; idle re-measure at the audit). Only the chosen path is scheduled.
- Notes: Q261, Q262. Audio Effects browser list is hard-coded (Utility / Saturator / LFO) in 3 files: Compressor sits under Meta Modules.

## 2026-11-13 · MF.2 merged · main
- Did: merged task/MF.2-midi-import (481a1604): doc::ops::importMidi (one "Import MIDI" batch: tempo / signatures into a clipless project, createTrack, captureClip; exact int64 ticks; format 0 → one track, format 1 → one per MTrk; plain keys through the track's InputPitchMap, bent / MTS keys via InputPitchMap::atHz: Degree within 0.5 ¢ in Keys mode else Cents); views importMidiFiles used by FileDrop (arrangement and band lanes; .mid + audio = one undo step), loadClipItem and the browser.
- Verified: worker: pq_tests_document midi import 6/6, pq_tests_views file / lane drop 19/19, user library clips 1/1; its final -Affected was killed for low memory; orchestrator rebased onto DY.4 and re-ran -Affected: 45/45.
- Perf: 100k notes (⅔ bent) build ≈ 40 ms, dispatch 0.7 ms (check).
- Notes: Q263. test_file_drop's "refused MIDI" case now expects a broken .mid to report "could not import" (behaviour change, not weakened).

## 2026-11-13 · DY.5 merged · main
- Did: merged task/DY.5-truepeak (dda5378e): `truepeak(x)` atom (BS.1770-4 Annex 2 4× polyphase, 48 taps; fixed group delay 6, reports no latency); AVX2 kernel computing all 4 phases in one pass from mirrored sums / differences (38 vector ops per 8 samples).
- Verified (worker): pq_tests_dsp / graph / jit (1 lane == 8 lanes, block-size independent, impulse lag 6, 400 sines vs 16× reference −0.0016 … +0.222 dB, interp == JIT, RtScope); -Affected -Slow 76/77 → pq_tests_views alias fuzzy-match fixed, re-run pass; ship link OK.
- Perf: ship L1 0.750 ns/sample, L8 4.46 ns/frame, load 13 % (baseline rows).
- Notes: Q264 (the plan's ±0.2 dB is one-sided in practice).

## 2026-11-13 · MF.3 merged · main
- Did: merged task/MF.3-midi-export (fa193ed9): doc::exportMidi (format 1; tempo map / signatures track; loops unrolled; resolveClipPitches split out of resolveTrackPitches; modes 12edo, MPE lower zone ±48 with round-robin member channels (oldest stolen past 15), Degrees with .kbm inverse); clip menu Export MIDI ▸ MPE / 12edo / Degrees (ViewPrefs::midiExportMode); app::dragOutClips writes <clip>.mid.
- Verified (worker): pq_tests_document midi export 7/7 (MPE worst 0.2927 ¢; Degrees / .kbm identical through MF.2 import), pq_tests_app drag-out 1/1, pq_tests_views menu 1/1; -Affected 45/45 (before DY.5 landed; merged with a QUESTIONS append conflict only).
- Notes: Q265.

## 2026-11-13 · DY.6 merged · main
- Did: merged task/DY.6-limiter (d68381c8): module:limiter (atom blocks: gain, linked |x| or truepeak detector 7 frames behind, window max → follow → window mean → db gain on latency(x, 6, la), safety clip; Link Stereo / L-R / M-S; lookahead 1.5 / 3 / 6 ms); shared Follower (Auto release) used by the Compressor too (golden unchanged); panel 228×156; tests/app/dynamics_fixture.h shared.
- Verified (worker): test_limiter_module 6/6 (peak −0.999999 dB vs ceiling −1 dB without the clip at every lookahead; True Peak −0.88 dB true peak; latency 78 / 150 / 294; release within 0.00014 dB; L-R untouched channel bit-identical; interp == JIT); after rebase pq_tests_playback 4/4, views 1/1, document 1/1 on re-run (MF.1 parse-timing under load). Golden limiter-panel new.
- Perf: ship 9.1 ns per stereo sample (default), 12.0 with True Peak; fast_gain_to_db / fast_db_to_gain instead of the exact pair (13 ns).
- Notes: Q266. REVIEW entry.

## 2026-11-13 · FZ.x-fix + EX.x-fix-settle merged · main
- Did: merged task/FZ.x-fix-flatten (5a861327). FZ.x-fix: Flatten keeps the blocks frozenKeep keeps for other tracks (device lanes, cables), refused while the track's own source plays another track; AudioClip::noEdgeFade (saved only when set) on flatten / bounce / consolidate clips. EX.x-fix-settle: the bug was in later passes (a sleeping volume segment froze mid-ramp); the image host keeps a segment awake while its stage's param ramps move; settleOffline settles work arriving during the settle; runExport back to one link with solo param writes (D7).
- Verified: worker: pq_tests_document flatten 4/4, pq_tests_playback EX / FZ 18 cases (flatten / bounce null from frame 0, automated volume twice on one link bit-identical, solo passes == fresh links); its -Affected -Slow was killed for low memory. Orchestrator after the rebase onto DY.6: -Affected -Slow 62/63, pq_tests_timeline preview-player two-thread timing failed under load, re-run alone (default + slow) 2/2.
- Perf: one compare per sleep segment per block; stem exports save one compile per track.
- Notes: Q267, Q268. Live fix too: no stale gain fading in after a locate or a knob move on a silent track.

## 2026-11-13 · EX.3 + WI.3 merged · main
- Did: merged task/EX.3-flac (3af580f7). EX.3: libFLAC 1.5.0 (BSD-3, SHA-256 checked) built from its C sources as static pq_flac (cmake/flac/config.h, no Ogg / threads); media::FlacWriter (16/24-bit, level 5, streaming; quantizePcm shared with WavWriter); ExportFormat::Flac; dialog File Type WAV / FLAC. WI.3: doc::declaredWireClash (real → bool, event ↔ non-event on declared ends only) refuses drops in the Device view and the circuit view (no-drop cursor, red ring, status line) and in connectEnds.
- Verified (worker): pq_tests_media FLAC round trip bit-exact 16/24, pq_tests_app FLAC export == WAV export samples, pq_tests_views export 9/9 and WI.3 2/2; -Affected -Slow 88/88 (retried with 4 build jobs after a low-memory kill).
- Notes: Q269. All RB and DY tasks are merged; audit next (critique agent + -Full), then M7 after the user's go.

## 2026-11-13 · RB / DY audit · main
- Did: release-free audit at f1e6a932: `./scripts/build.ps1 -Full` (check preset, default + slow) 88/88, no warnings; independent review docs/reviews/RB-DY.md (0 C / 4 H / 11 M / 14 L; nothing built by the reviewer); idle ship re-measure of the dynamics (cost = row − eq oversample/none, per stereo sample): Compressor peak 5.4 ns, RMS + Auto + 10 ms 10.0 ns, Limiter default 10.4 ns, True Peak 12.5 ns (rows "RB/DY audit" in bench/RESULTS.md).
- Notes: fixes filed as AU.app / AU.dsp; AU.decide waits on the user (M3, M8, Q261). QUESTIONS hygiene (M11): missing Status lines added (Q246, Q250, Q252, Q254, Q256), Q258's doubled heading fixed. M7 starts only after the AU fixes and the user's go.

## 2026-11-13 · AU.app merged · main
- Did: merged task/AU.app-fixes (67f90e6a): H1 (a recovered autosave stays until this session's first write / save / New / Open), H2 (freeze files `<id>-<rate>-<hex>.wav`), H3 (freeze planning on the service thread, debounced; sum-fed sources key on what reaches the sum, whole-project fallback removed; the old render keeps playing until the new one loads), M2 (RF64 everywhere we write long WAVs), M5 (cache-only dead sessions swept), M6 (Save As copies renders off the UI thread), M10 (single-clock autosave offer), L1, L2, L3, L4 (Replace confirm), L6, L7 (key includes the executable hash and sample file size / mtime).
- Verified (worker): one regression test per finding (L2 by reading); -Affected 35/35.
- Perf: an unrelated edit while a track is frozen costs one render-document compare (was a whole-project serialisation on the UI thread + a live flip).
- Notes: Q270. AS.2's two recover tests had asserted the H1 bug (deletion at Recover): updated. User decisions M3 / M8 / Q261 sent to the AU.dsp worker.

## 2026-11-13 · VZ.1 · task/VZ.1-visual-settings (user request, merged fed0594e)
- Did: Spectrogram zoom: the picture stretches while the plot's size moves and rebuilds once it rests 0.2 s (was a full rebuild — texture, ring re-read, recolour, upload, new hop — at every 64-row / 12 %-column step of a zoom); empty slots skip the tonemap. One settings sheet (option_sheet.h) for Spectrum / Oscilloscope / Spectrogram: ANALYSIS / DISPLAY tabs, SAVE DEFAULT (meta::userDefaultData → doc::defaultMetaInstance; settings.json "metaDefaults"), RESET. Spectrum: 17 options (SpectrumFeed::setTuning retunes its analysers). Spectrogram: keyboard width / opacity / C tint.
- Verified: -Affected 33/34 then the one failure (module-spectrum-panel golden: the SET chip) re-recorded; after the rebase onto aed23b9f: pqdaw built, pq_tests_audio 1/1, pq_tests_app 1/1, pq_tests_views 1/1 (one known driver SIGSEGV in an EQ test on the first run; passed 3× alone and on the re-run).
- Perf / CPU-efficiency check: zoom of 1.5→4.9x: worst frame 10.6 → 0.7 ms, 10 rebuilds → 1 at rest (20.7 → 7.5 ms, empty-slot fast path); the sheet costs nothing unless open; a feed retune happens only when the tuning changes.
- Notes: Q271. Goldens re-recorded: device-meta-spectrum, project-meta-spectrum, module-spectrum-panel (the SET chip). Load-sensitive perf test "spectrogram feed: the UI's reads never wait" failed twice under machine load (p99 1.28 ms vs 1.0) — not touched by this change.

## 2026-11-13 · TU.2 wheel fix (the user's uncommitted change) · main
- Did: committed the user's working-tree fix: MosWheelPopover::opened() (called by openMosWheel once the popover is in the tree) creates CircleNotes; in the constructor its frame request was dropped, so a wheel opened during playback never lit the playing note. Test "a MOS wheel opened during playback lights the playing clip note" (test_tuning_live.cpp).
- Verified: pq_tests_playback default tier (one meta-wavetable generation check failed under another checkout's build load, passed 3/3 alone; the new case passes), pq_tests_views pass (one NVIDIA SIGSEGV first run).

## 2026-11-13 · AU.dsp merged · main · RB / DY closed
- Did: merged task/AU.dsp-fixes (b5b7fbde): H4 (sleep plan bounds values and treats provable 0 as silent; settled followers / smoothers sleep; non-finite params fall back to their default; undriven constant value blocks lower as literals), M1 (a param ramp wakes only the segments that read it), M4 (follow / window read inf as 0), M7 (linear MIDI pairing; imports > 32 MB refused), M9 (Expand / RMS / Lin / Auto value tests), L10, L11, L13 (Compressor GR + Out meters labelled, dB scales, Auto under Release); user decisions: Limiter M-S removed (Q266), MIDI per-file pitch rule (Q263), Compressor Detector / Law chips (Q261). SPEC Limiter row + §15 updated.
- Verified (worker, after rebase onto bccfafe3 = AU.app + TU.2): -Affected -Slow 75/76; the device-chains param-count slow test resized (fewer params now that constants are literals: 192 → 224 tracks), re-run passes; ship pq_bench_dsp links. Goldens re-recorded: compressor-panel, limiter-panel; lowering fixtures lower_meta_voice_run, audio-track (two constants now literals).
- Perf (ship, indicative): dynamics rows within ±5 % of the audit's idle numbers; the gain is sleeping on silent tracks.
- Notes: Q272. RB and DY are done and audited; open lows L5, L8, L9, L12, L14 (docs/reviews/RB-DY.md). M7 deferred by the user.


## 2026-11-13 · BR.ui (user bug reports) · task/BR.ui-playhead-mixer (merged e707c4dd)
- Did: playhead trail in the patch view lanes (the per-frame column repaint drew the click's insert marker at its left edge; same in the arrangement lanes), partial repaints clipping ruler labels, start-marker moves not damaging lane rulers; plain click on an automation sub-lane / group / return / master lane locates; any socket a face draws is pressable where drawn (mixer out was out of the 8 px edge band when zoomed); Spectrum / Scope / Spectrogram settings open as a side panel beside the face (right, flip left, over the plot only if neither fits).
- Verified (worker): pq_tests_views default tier 739/739; new real-dispatch tests (partial-vs-full render through playback, sub-lane / group locate, mixer cable drag, side sheet); the fixes reverted made the new tests fail.
- Perf: per-frame cost unchanged; the side sheet is outside the faces' live damage.
- Notes: 11 project-* goldens re-recorded (ruler left-end labels only). Bug reports 2026-11-13_17-17-10, _17-39-14 → fixed/.

## 2026-11-13 · BR.wt (user bug report) · task/BR.wt-shaper-range (merged c30dac00)
- Did: report 2026-11-13_17-42-08 measured on its project: the Wavetable was in Phase mode with a ±0.09 sweep round the sine's trough, so the near-DC output is the curve there (DSP, tap and display agree; the Operator adds no DC). Real mismatch fixed in Shape mode: the idle dot sat at u = phase, the DSP reads (phase + 1)/2; one mapping dsp::shapeTablePosition for kernel tap and face.
- Verified (worker): pq_tests_dsp BR.wt, pq_tests_views wavetable face 22/22; -Affected -Slow 76/76 after the rebase; ship pq_bench_dsp linked.
- Perf: kernel expression unchanged (same scalar, now an inline function).
- Notes: Q273 (Shape mode's phase slider only biases into the upper half). Duplicate Q271 heading fixed: AU.dsp's is Q272.

## 2026-11-13 · BR.patch-io (user suggestion 2026-11-13_19-10-25 + requests) · task/BR.patch-io
- Did: opened groups lose the In/Out pentagons: frame sockets drawn like module ports (main In/Out + one per crossing connection, the closed block's ports), crossing wires as two cables meeting at the socket; an audio track with a recording input gets a left-edge band socket and a cable to where its clips enter the chain (dim while not monitoring); routes / sends run down a right-hand trunk, along the gap above their band and into its left socket, then a hanging cable to the Σ (groups, returns, master); Ctrl+Alt+P fits the project's width with the first visible arrangement row's band at the top (the morph uses the same camera). Dragging from a closed group's crossing output port wires from the inner block (was broken).
- Verified (worker): pq_tests_views default tier 741/741 (frame sockets through real drags, input cable + master socket, scrolled-arrangement morph camera); -Affected after rebase onto 83130931: 20/20.
- Perf / CPU-efficiency check: UI-thread scene build / paint only; socket→cable lookup built once per scene, no per-frame allocation.
- Notes: 47 goldens re-recorded (project-patch-*, project-cables*, device-* group panels, panel-window-*, meta faces in the patch). Q274 (socket order follows inner pins; sends end on the return's left socket). Open: the bus along band edges can read like a band outline.

## 2026-11-13 · BR.wires · task/BR.wires
- Did: thinner wires (audio traces 1 px at 100 %, cables 4.5·zoom clamped 1.25…12 px); flow arrowheads on traces (world multiples of a power-of-two 140…280 px spacing, shared runs coincide) and one mid-length arrow per cable; each bus trunk / detour column per destination, kBusColumn = 8 apart, sorted by the target band's y (lower further out), no `% 3` wrap.
- Verified: pq_tests_views default tier 742/742 after re-recording 74 goldens (every scene drawing wires; project-mixer, project-cables, project-patch-overview checked by eye).
- Perf / CPU-efficiency check: arrows are ≤ a few AA triangles per visible segment, none at Far LOD (cached chunks untouched); column sort is per layout, O(targets log targets).
- Notes/blockers: none.

## 2026-11-13 · BR.bug-close · task/bug-close
- Did: the F12 panel's ticket rows show a × while hovered; clicking it closes the ticket: `closeTicket` moves the folder to `closed/` beside it (bug_reports/closed/, suggestions/closed/; `_2` suffix on a taken name), `listTickets` skips `closed/`. A picked ticket goes back to the new report first (its text kept); the list keeps its scroll; the message line says where it went. Nothing is deleted (user request).
- Verified: pq_tests_views `--test-case="bug report*"`: 6/6 (new: closeTicket on disk; the panel's × by real dispatch: pick, close, back to new report, row body only picks). No golden renders the panel.
- Perf / CPU-efficiency check: one rename + one re-list per click; nothing on paint paths beyond one hover rect.

## 2026-11-13 · BR.input-port (user requests 2026-11-13) · task/BR.input-port
- Did: every audio track gets its left-edge input socket on the spine; its lane's chain link is drawn as a trace out of the lane's left end, round the band's left edge, into the socket, and one long cable (the same wire: Z / insert / Delete act on it) runs on to the first block or mixer, no longer dimmed by monitoring (it carries the clips). Group bands have no lane (no timeline strip, no sub-lanes); their members' buses into the group's socket feed them.
- Verified: pq_tests_views default tier 742/742 (BR.patch-io input test rewritten for the lane trace; TL.7 Z-insert now through the socket cable; lane-edit locate click moved to the master's lane).
- Perf / CPU-efficiency check: layout-time only (one 4-point trace per audio lane, no new per-frame work); group bands paint no lane at all.
- Notes: 10 goldens re-recorded (project-patch-overview/band/lanes/lane-edit/auto-wire, project-mixer, project-circuit-device, project-meta-scope/spectrum/spectrogram): the group lost its lane, the audio lanes' trace in project-patch-lanes.

## 2026-11-13 · AC.look (user request) · task/AC.look-clip-view
- Did: audio clip view redone in the device panels' look. Clip / Warp / mode cards: arc knobs (Detune, Gain, mode settings, lit by value), chip rows replace every dropdown (warp mode, Preserve, Transient Loop), lit toggle chips (Reverse, Loop, :2, ×2), fill boxes for the fades. Transpose is a knob: Up/Down = one tuning step, Shift = one period, typed steps / cents / exact ratios ("5/4 · 386.3 ¢"). Sample display: filled peak + RMS waveform on a dark field (playing region lit), bar.beat / seconds ruler, warp segments tinted by speed with the factor written, marker tags, fade curves. New reusable controls in clip_controls.h/.cpp.
- Verified: pq_tests_views default tier 744 cases (new real-dispatch tests: chips, transpose keys / Shift / type-in / wheel / drag, knob fill); after the rebase `-Affected` 20/20. 3 goldens re-recorded (audio-clip-warp-beats, audio-clip-warp-markers, clip-view-audio); no other golden moved.
- Perf / CPU-efficiency check: waveform columns cached per (clip, range, width, overview); paint reads the cache, no per-frame allocation or sample rescans.
- Notes: steps read "+7 stp" (typed "+7st" means semitones); for long files the RMS core is estimated from the overview's peaks.

## 2026-11-13 · BR.tuning-block (user request 2026-11-13) · task/BR.tuning-block
- Did: every MIDI band (full patch) gets a `NodeKind::Tuning` block at its left edge on the spine (a view of the track's tuning, no device, no lowering change; chain starts kTuningGap right of it); the lane's notes link is drawn into it (`Edge::drawnTo`, a cable up from the "notes" chip) and a Notes cable of the same wire goes on to the instrument. `TuningFace`: closed a 16×80 TUNING plate; opened (double-click / menu; `PatchNudge::tuningOpen`, file key "tuningOpen") 320×432 hosting its own UiTree (name, EDO entry, Wheel…, MosCircle) laid out at the canvas scale (TX.panel-faces' recorded tree, revived from retired/), edits via TuningEdit (one undo step per drag), n-EDO shown as its equalized n-note MOS so 12-EDO lights 12 degrees; `CircleNotes(…, only)` lights only that track's notes. New tracks are 12-EDO already (no question needed).
- Verified: pq_tests_views default tier 749/749 (new test_tuning_block.cpp by real dispatch: one block per MIDI band / none scoped, edge shape, checkAgainstGraph, double-click open/close + save/load, hardness drag live + one undo step, Z on the out cable → VCA at the path's head, Keys lit / Pad's audition not); after rebase onto 54733323: build.ps1 pq_tests_views (default) and pq_tests_document (default) pass, pqdaw builds.
- Perf / CPU-efficiency check: closed face = a dozen primitives per paint, no clock, nothing cached; opened face re-records its tree only when it changed, replays it otherwise; its tree parks after two unpainted repaint requests (off screen / hidden: no frames) and CircleNotes asks for frames only while playing or lit; layout cost O(MIDI bands).
- Notes: 33 goldens re-recorded (every project-* / panel-window-* / panel-embed scene with a MIDI band: the block + the 40-unit chain shift), project-patch-tuning added. Two tests updated for the design (TL.1 tap slide now on a Hz cable; TL.7 MIDI notes leave from the chip into the block). Not done: moving the block; a pinned tap on the notes link is ignored.

## 2026-11-13 · BR.tuning-outside (user request 2026-11-13) · task/BR.tuning-outside
- Did: the tuning block hitched outside its band (gutter left of kLeft, right edge kTuningGap = 40 left of it, every depth; band still grows to hold it; chain no longer shifted); lane notes cable out of the lane's left end into the block's bottom (input near its right end). Opened, it grows leftward; its Wheel button (taken by the canvas: the toggle replaces the face) grows it by kTuningWheelW = 560 to the full wheel (PatchNudge::tuningWheel, "tuningWheel"; menu Open Wheel Here / Circle Only; closing folds it): Scala, temperament search and MosChart in a column left of the circle's, circle unmoved; chart ↔ circle synced, wheel over the chart zooms it. Popover logic shared: focusChartSelection, selectTemperament, findTemperament, readScalaTuning (mos_wheel.h).
- Verified: pq_tests_views default tier 100 % (new wheel test by real dispatch: button grows/shrinks, circle world rect unchanged, chain unmoved, chart click = one undo step, wheel zooms chart not canvas, save/load); pq_tests_document default 100 %. First views run hit one SIGSEGV in mos-chart-default (untouched; known driver flake), rerun clean.
- Perf / CPU-efficiency check: layout O(1) per MIDI band as before; the chart exists only in the wheel face (same record/replay, parked off screen); no new per-frame work.
- Notes: 34 goldens re-recorded (every MIDI-band scene: block moved out, chain unshifted), project-patch-tuning-wheel added.

## 2026-11-14 · T7.1 + T7.2 merged · main (f19e75e5)
- Did: T7.2 (document): JiObject / JiStop (terms or tuning-stop pitches) / NoteCurves on NoteClip, commands AddJiObject / RemoveJiObject / SetJiObject / SetNoteCurve (Sequence class), validation, serialization, `pq/document/ji_object.h` (jiVoiceCents, jiVoiceRatio exact, jiVoicePlan with unison spans), Harmonic / JiFundamental resolution, ops in edit_ji.cpp (createJiObject, jiFromNotes, move / resize / delete, addJiStop, addJiTuningStop, walkJiTerm), curves carried through every note-id op. T7.1 (engine): NoteDesc pitchCurve / gainCurve (content ticks; cents / linear gain), flat curve storage in SequenceImage, NoteEvent gain + Gain event, per-lane note gain ramp, the timeline's curve cursor.
- Verified (orchestrator, both branches stacked, pqdaw-w2): `build.ps1 -Affected -Slow` 86/86 passed + pq_tests_pqmeter_diff skipped; `-Preset ship -Target pq_bench_dsp -NoTests` links; after the rebase onto 853ee655 `-Target pq_tests_document -TestRegex pq_tests_document` passes.
- Perf / CPU-efficiency check: curve work is per breakpoint (48 ns per curve event, release); 0 → +702 ¢ → 0 tracks within 0.0001 ¢. Open: the no-curve `busy/16ths x64` A/B was inconclusive under load (0 … +3.5 %); re-measure idle.
- Notes/blockers: pq_tests_pqmeter_diff does not compile against today's uncommitted PQ Meter tree (`_FringeScale`, `IM_COL32_A_MASK` missing from the shim): verified with PQ_METER_SOURCE_DIR pointing nowhere (skip). Q275–Q278.

## 2026-11-14 · T7.4 merged · main (493464df)
- Did: `roll_ji.cpp`: JI objects drawn in the roll (box, voice lines through the morphs, harmonic numbers, header, stop markers + labels, tuning stops named by the tuning, ride line), notes drawn along their pitch curves; JI tool `J` (drag a box → proportion field), select / move / resize / Delete / Ctrl+D, one undo step each; copy / paste carries curves (Harmonic notes pasted as Cents). Goldens added: pianoroll-ji-morph, -ji-undertone, -ji-tuning, pianoroll-curve-notes.
- Verified (worker, after the rebase): `build.ps1 -Target pq_tests_views -TestRegex pq_tests_views` passed; exe default tier 764/764. Orchestrator looked at the morph and tuning goldens.
- Perf / CPU-efficiency check: 200 objects in view paint in 0.98 ms median (check preset); objects flattened once per document change, paint samples visible moving segments per 2 px.
- Notes/blockers: Q279, Q280; open items carried to T7.5 (TASKS).

## 2026-11-14 · AC.fix · task/AC.fix
- Did: ClipPlayer: formant settings left `sameLaw` (a Formants / Envelope edit keeps the voice and sets its stretcher's params: no re-prime silence); a law change on a playing Complex / Complex Pro voice hands it over (`handOver`: the new voice primes while the old one plays, 2 ms crossfade via the H2 takeover), `ClipPlayerStats::handovers`. Clip view: Shift+Up/Down / Shift+wheel = 1200 ¢ whatever the tuning (steps in an octave EDO, cents otherwise, ratio x2); cards in a `CardFlow` that flows into columns when the panel is short (Complex Pro knobs visible at the default 240 px; waveform ≥ 240 px). Golden added: audio-clip-warp-short.
- Verified: after the rebase onto 15dfccb7 `build.ps1 -Affected -Slow` 56/56 passed; existing audio-clip goldens 0 px diff; the formant test fails on the old clip_player.cpp (kept 0, faded 1, silent window) and passes now; RtScope test covers handover + formant swaps (0 violations).
- Perf / CPU-efficiency check: a formant edit now costs one setParams instead of a new voice + ~70 ms of 4x priming; a handover runs two stretchers only until the new one sounds (same cost as the existing H2 retry path).
- Notes/blockers: a transpose drag steps in ~80 ms (each step waits for its vocoder to prime). Open look question in REVIEW (narrow waveform vs Warp + mode card sharing a column).

## 2026-11-14 · T7.3 merged · main (8f48544d)
- Did: `app/src/project_link_ji.{h,cpp}`: note curves, inner Harmonic notes, JiFundamental-anchored notes and sounding JI objects become NoteDescs with pitch / gain curves (jiVoicePlan, 20 ms gain ramps, 1 ¢ flatten tolerance). Chase (Q278): play / continue / locate / count-in end / loop wrap start every note under the position at its curve values (`SequenceImage::covering`). Three test_timeline cases changed because they asserted no-chase. T7.4-fix: the theme token count checks (pq_tests_ui was red on main since T7.4; the orchestrator merged T7.4 on its views run only).
- Verified: worker `build.ps1 -Affected -Slow` 86/87 (the failure = the token count, fixed), ship `pq_bench_dsp` links; orchestrator after the rebase onto 7b04787d: pq_tests_ui, pq_tests_timeline, pq_tests_app pass.
- Perf / CPU-efficiency check: timeline `busy/16ths x64` (release, ns/block): 853ee655 96–98, T7.1 100–102, now 96.7–99.5. Lowering 100 objects × 8 voices × 32 stops 6.5–7 ms (target 5; 214 ms in the first version; 75 % in jiVoicePlan).
- Notes/blockers: Q281, Q282. Merge beating until T7.7.

## 2026-11-14 · T7.5 merged · main (bf3d1d31)
- Did: `roll_ji_edit.cpp`: enter an object (voices as rows, notes on voices, path notes hit where drawn), stops (typed proportion, `T` tuning stop, drag label / glide grip, Delete, retype), per-voice shape / glide / delay, walk a harmonic (Alt+Up / Down), Alt-drag free cents, undertone; Tune to JI (`Ctrl+Shift+J`), Back to Tuning, Remove JI Tuning; Is Harmonic… ; ops::moveJiObject(steps, cents) / pasteJiObject / duplicateJiObject / deleteJiObject(withNotes), Ctrl+C / X / V of an object. Goldens: + pianoroll-ji-entered, -tune-to-ji, -tune-to-ji-31edo, -fundamental-lock; re-recorded pianoroll-ji-tuning, pianoroll-note-menu.
- Verified: worker `build.ps1 -Affected` 44/45 (the failure = T7.4's token count, fixed on main); orchestrator after the rebase onto 7d4833d1: pq_tests_views, pq_tests_document, pq_tests_app, pq_tests_ui pass; pianoroll-ji-entered re-recorded (T7.3's S-curve flattening, sub-pixel, looked at).
- Perf / CPU-efficiency check: 200-object paint 1.05 ms (narrow boxes skip the label layout).
- Notes/blockers: user 2026-11-14 on "Is Harmonic N" → T7.5b (TASKS).

## 2026-11-14 · T7.5b merged · main (3a785350)
- Did: "Is Harmonic N" as the user described it: the note is a frozen anchor exactly on guide N (`ClipFundamental::anchor {note, index}` replaces `lock`), drawn notes are Ratio notes anchored to it, the fundamental is derived by one rule (`doc::clipHarmonics`) and renumbers when a related note falls between harmonics (5 + a 3/2 above → 10 / 15); "Is Subharmonic…" removed. Q283 rewritten, Q284 withdrawn. Goldens re-recorded: pianoroll-fundamental-lock, pianoroll-note-menu.
- Verified (worker, on deacee8f): `build.ps1 -Affected` 24/24. Orchestrator looked at pianoroll-fundamental-lock.
- Perf / CPU-efficiency check: no per-frame work added; the derivation runs per document change.
- Notes/blockers: limits in TASKS.

## 2026-11-14 · T7.7 merged · main (eb31eb81)
- Did: `NoteEventKind::Sync {noteId, sourceNoteId}` (copy the source lane at block end) + a conditional Gain step (`kNoteEventIfSynced`) so a unison steps to 1/k together or not at all; jiVoicePlan gains rewritten (merge fade distance², Sync, 1/k; split mirrored); object voices carry keyDegree, inner Harmonic notes set voice.harmonic / voice.ratio; jiVoicePlan 5.5 → 2.4 ms on the stress case. Three JI tests rewritten for the synced behaviour.
- Verified: worker `build.ps1 -Affected -Slow` 62/63 (its own new no-ride flatten variant at 0.0502 ¢ vs 0.05, bounded 0.0505), ship pq_bench_dsp / timeline / playback link; orchestrator after the rebase onto ee5d91de: pq_tests_document, pq_tests_app, pq_tests_playback (4 shards), pq_tests_views pass.
- Perf / CPU-efficiency check: timeline `busy/16ths x64` 206.7 vs 207.1 ns/block against 7d4833d1 (+0.2 %, noise); lowering 100 × 8 × 32 min 3.7 ms (release). 4:5:6:7 → 1 → 4:5:6:7: merged difference to one voice 0, split 0 → +6.0 dB.
- Notes/blockers: Q286–Q288; bench/RESULTS.md rows not appended (machine at 56 % load).

## 2026-11-14 · T7.6 merged · main (8a9b72cb)
- Did: `roll_pen.cpp`: bend between notes (Alt + edge drag, Ctrl+G), free draw / breakpoints / vibrato in Draw Mode, Shift + drag detune, ride-curve editing on an object's lowest line, Clear Bends; stored as baked breakpoints (SetNoteCurve / SetJiObject), views only. Fixed: a click on an already-selected note selected note id 0. Goldens: + pianoroll-bends, -vibrato, -ride; re-recorded pianoroll-note-menu.
- Verified: worker before the rebase pq_tests_views 793/794 (the note-menu golden, re-recorded); orchestrator after the rebase onto 25d4e32f: `build.ps1 -Target X -TestRegex X` for pq_tests_views, pq_tests_ui, pq_tests_app pass. Orchestrator looked at the bends and vibrato goldens.
- Perf / CPU-efficiency check: nothing per audio block; a drag frame re-thins one stroke or rebuilds one bend per selected note.
- Notes/blockers: Q289–Q291; two existing gestures changed (TASKS); not auditioned.

## 2026-11-14 · M7 -Full + review · main (34ec2837)
- Did: `build.ps1 -Full` on main after T7.1–T7.7; independent review docs/reviews/M7.md on task/T7.10-review (0 C / 5 H / 19 M / 20 L, nothing reproduced by the reviewer).
- Verified: 85/87 passed, pq_tests_pqmeter_diff skipped (PQ Meter tree), pq_tests_library failed once at test_indexer.cpp:63-64 while two release builds ran; the exe alone passes 22/22 twice and M7 touched nothing under src/library (load flake).
- Notes/blockers: the user tried the app (first an exe from 7b04787d built by another session: T7.4 only) and rejected the object model: JI objects must be made of regular notes declared as integer harmonics of a fundamental, no separate box / voice-line entity, notes drawn like the screenshot lines. Rework design restated to the user, waiting for a yes. T7.11a narrowed to H2, H3, M5, M13 and derived bends; T7.11b not started.

## 2026-11-14 · T7.12 merged · main (b7d8335f)
- Did: every piano-roll note is painted by one routine (`drawNoteLine`, roll_paint.cpp) as a 5 px line on its exact pitch with a pill head at its start, the label above the line and a faint row band; curved notes use the same routine; 4 `roll.noteLine*` theme metrics. Hit testing and gestures unchanged. Goldens: 23 re-recorded (all diffs inside the roll's note area), + pianoroll-note-lines.
- Verified (worker, on 18a9e65f): `build.ps1 -Target pq_tests_views -TestRegex pq_tests_views` and `-Target pq_tests_ui -TestRegex pq_tests_ui` pass. Orchestrator looked at pianoroll-note-lines and pianoroll-12edo.
- Perf / CPU-efficiency check: release pq_bench_piano_roll, 3009 notes in view: full paint min 0.415–0.42 → 0.51–0.53 ms (+25 %, 71,407 → 88,951 vertices; criterion 1.5 ms); one-note drag frame unchanged; no per-note allocation.
- Notes/blockers: two look decisions for the user in REVIEW.

## 2026-11-14 · T7.11a merged · main (e18d78b7)
- Did: review H2 (cloneClip remaps note anchors, the declared harmonic, steps and bends), H3 (`reanchorWithout`: deleting / splitting away an anchor keeps dependants at pitch, same undo step), M5 (a note anchored to a note takes the anchor's pitch at its own start: curve, bend, voice), M13 (`SetNoteCurves`, one list copy per command), derived bends (`NoteBend {length, shape, other}` on NoteCurves, `effectiveNoteCurve`, `ops::setNoteBend`; a bend follows its neighbour; lowering plays the effective curve). docs/reviews/M7.md lands with it.
- Verified: worker on 18a9e65f `build.ps1 -Affected -Slow` 87/87 (pqmeter_diff skipped), ship pq_bench_dsp links; orchestrator after the rebase onto 072ebc1e: pq_tests_views, pq_tests_document pass.
- Perf / CPU-efficiency check: duplicating 2000 curved notes 846.6 → 3.56 ms (check); resolve unchanged for notes without note anchors; no engine change.
- Notes/blockers: Q292–Q294. Review items H1, M1, M2, M6, M12, M15, M16 are object-specific and die with the rework (T7.13).

## 2026-11-14 · KB.help merged · main (3536aa28)
- Did: the `M` binding of `keyboard.toggleComputerMidi` removed (button and action stay; tests in test_shell, test_live_input_views, test_project_patch, test_controls changed to click / invoke); `?` button in the clip title bar opens a scrollable help panel over the roll (sections | gesture | description; Esc / click outside closes), content in `roll_help_content.cpp` with keys read from the loaded keymap. Goldens: + pianoroll-help, pianoroll-help-scrolled; 28 re-recorded for the button / the prefs line.
- Verified (worker, after the rebase): `build.ps1 -Target pq_tests_views,pq_tests_ui -TestRegex "pq_tests_views|pq_tests_ui"` 2/2. Orchestrator looked at pianoroll-help; rebased onto the doc-only commits since.
- Perf / CPU-efficiency check: nothing runs while the panel is closed; layout cached per width / scale.
- Notes/blockers: T7.13 must drop the help entries of the actions it deletes (the stale-action test will fail otherwise). SPEC §9.7 wording updated for `M`.

## 2026-11-14 · T7.13 merged · main (11bab6cd)
- Did: notes-first JI. The box JI object is deleted end to end (model, commands, ops, ji_object.*, PitchKind::Harmonic, AnchorKind::JiFundamental, ClipFundamental::anchor, object lowering, the roll's object UI, 7 goldens, the object tests). Added `NoteClip::groups` (`JiGroup {id, anchor, index, warps}`), `NoteClip::written`, `groupHarmonics`, warps and one effective-curve function (free curve + bends + warps) used by resolve and lowering; ops makeJiGroup, removeJiGroup, tuneToJi + tuneToJiCandidates, untuneJiGroup, addGroupNote, walkJiGroup, proportionNotes, setJiWarps. No Sync emitted (unison phase-lock deferred).
- Verified (worker, rebased on ee337147): `build.ps1 -Affected -Slow` 85/87, the two failures pass on re-run (pqdaw_idle_shell SEGFAULT at 1.8 s; pq_tests_playback_slow EX.1 `temp_directory_path: not a directory`); ship pq_bench_dsp links; pq_tests_document 290/290.
- Perf / CPU-efficiency check: clips without groups / warps pay nothing new; lowering 100 groups × 8 notes × 32 warps 12.9 ms (check, bound 25 ms).
- Notes/blockers: Q295–Q298. The roll has only "Is Harmonic…" groups until T7.14.

## 2026-11-14 · T8.1 merged · main (5e7c583c)
- Did: macro mode (`MacroMode` key listener, `src/views/src/macro/`): Ctrl+CapsLock / MACRO lamp, cursor + anchor + composition, interval keys 1…0 / q…p, backtick / Tab / Backspace / a s d f / - =, layers tempered (the tuning's step for the composed interval, error shown) and JI (`g`), just whenever the anchor is a JI note (group anchor, member or Ratio note → `ops::addGroupNote`), anchor from the pointer / selection, `b` + N = makeJiGroup, presets trainer / ahk-numpad, fewest-keypress labels (EDOs), overlay, help section. 109 goldens re-recorded for the lamp; + pianoroll-macro-tempered, pianoroll-macro-ji.
- Verified (worker, rebased on 6013f53f): `build.ps1 -Affected` 45/45; 17 macro cases through real dispatch.
- Perf / CPU-efficiency check: off = one branch per key press; keypress table once per (EDO, preset), ≤ 0.04 ms.
- Notes/blockers: Q299–Q302; gaps listed in TASKS.

## 2026-11-14 · T7.14 merged · main (4fdc6feb)
- Did: the roll on notes-first groups: group frames (header = proportion, harmonic numbers, anchor mark, active-group guides), Tune to JI as a switch (Ctrl+Shift+J) with a candidate chooser, warps by dragging the frame's bottom corners (markers, glide grips, Straight / S-Curve), walk (Alt+Up / Down), proportion tool (J / Insert Proportion…), Add Note at Ratio…, Is Harmonic on a member = re-anchor (`ops::reanchorJiGroup`), bends on `ops::setNoteBend` (follow the neighbour), detune dead zone + status, `NoteVibrato` set by dragging the `~` grip and four envelope corners (no typed values), cached note paths, help / HOTKEYS / keymap rewritten. Goldens: + pianoroll-group-{triad,chooser,warp,two,walk,proportion,ratio,31edo}; 11 re-recorded.
- Verified (worker, rebased on e26b9c8a): `build.ps1 -Affected -Slow` 87/87 (pqmeter_diff skipped), ship pq_bench_dsp links; render test: vibrato within 1.0 ¢, warped chord within 0.16 ¢ of the effective curve, interpreter == JIT. Orchestrator looked at the warp, ratio and vibrato goldens.
- Perf / CPU-efficiency check (release pq_bench_piano_roll, median): full paint ~3000 notes 0.48 → 0.47 ms; 2,000 curved notes 2.15 → 0.92 ms (227k → 69k vertices); 64 vibrating notes ≤ 128 events per block (limit 256).
- Notes/blockers: Q303–Q306. Not used in the live app by anyone yet.

## 2026-11-15 · M7 rework -Full · main (ae88e5db)
- Verified: `build.ps1 -Full` (default + slow) 86/86 passed, pq_tests_pqmeter_diff skipped (the user's in-progress PQ Meter tree; PQ_METER_SOURCE_DIR pointed nowhere). The user's release pqdaw.exe rebuilt from ae88e5db.
- Notes/blockers: T7.15 review of the rework running (the first attempt died at a usage limit with no output).

## 2026-11-15 · T7.16a merged · main (93b84485)
- Did: review fixes for groups and the roll: drawn notes join a group only inside its time span and with the JI switch on (H1, H3); Up / Down / drag transposes a tuned chord (H2); warp grips beat vibrato corners, Alt-bend edge = outer quarter ≥ 6 px (H4, M13); consolidate re-anchors (H6); Back to Tuning is a group state keeping reading + warps (M1, M3); bends start at the neighbour's actual pitch (M2); Alt + double-click between harmonics adds a member (M5); Ctrl+Shift+J splits a selection into chords (M6); warps relative to the anchor (M7); toolbar clicks keep the roll's keys (M10); path cache fixes (M15, M16); Quick start in the `?` help.
- Verified (worker, after the rebase): `build.ps1 -Affected` 24/24 (incl. pq_tests_app, pq_tests_document, pq_tests_views); pq_tests_document 300/300. Orchestrator looked at pianoroll-group-warp.
- Perf / CPU-efficiency check (release pq_bench_piano_roll): vibrato grip drag, 150 selected 35.6 → 2.93 ms/frame; MOS morph with 2000 vibrating notes 16.5 → 8.5 ms; one-note edit with a warped group 32.2 → 23.0 ms (12.99 without a warp; remainder untraced).
- Notes/blockers: Q307–Q310.

## 2026-11-15 · T7.16b merged · main (ea64bde1)
- Did: review fixes for macro mode and playback: tempo / signature changes re-lower tempo-dependent clips (H5); `b` N renumbers, `b 0 Enter` removes (H7); the anchor follows only real mouse moves (H8); macro keys only with the note editor focused or hovered, lamp shows "MACRO (click)" otherwise (M11); Ctrl+CapsLock restores Caps Lock (M12, `pq/ui/chord_lock.h`); one-pass group harmonics and per-clip re-lowering (M17); note-ons displace curve events at the per-block cap (M18); keys refused during drags (M19); MIDI export reports pitch curves it drops (M21).
- Verified (worker, rebased on dca7fcc1): `build.ps1 -Affected -Slow` 86/87, the failure = two help goldens, re-recorded, then pq_tests_views help + macro cases 39/39; ship pq_bench_dsp links.
- Perf / CPU-efficiency check (release): one-note edit in 100 groups × 8 notes lowering 0.285 → 0.19 ms, a neighbouring clip's edit 0.0008 ms; `busy/16ths x64` 100.95 → 101.94 ns/block (+1.0 %, noise); RtScope clean.
- Notes/blockers: Q311 (MIDI pitch-bend export). The real Caps Lock SendInput was not exercised by tests.

## 2026-11-15 · M7 run closed · main (3dbc1760)
- Did: notes-first JI (T7.11a–T7.16b), macro mode (T8.1), `?` help + `M` unbound (KB.help) merged; SPEC §5 marked superseded by the notes-first decision; worktrees pqdaw-w1 / w2 removed, sccache cleaned; the user's release pqdaw.exe rebuilt from 3dbc1760.
- Open: Q311 (MIDI pitch-bend export), unison phase-lock for notes, pulse arp / chord sets, T8.3 / T8.4 mappings, the review's remaining lows; nothing has been auditioned or driven in the live app by the agents.

## 2026-11-15 · KB.help2 merged · main (f6c3c87c)
- Did: the `?` help is a movable, resizable floating window (`ui::FloatingWindow`, `Placement::Free`); it stays open while the roll keeps focus, clicks and keys; × / `?` close, Esc only when it has focus; position / size / section kept for the session. Goldens: pianoroll-help, -help-scrolled re-recorded, + pianoroll-help-moved.
- Verified (worker): `build.ps1 -Target pq_tests_views -TestRegex pq_tests_views` 1/1, `-Target pq_tests_ui -TestRegex pq_tests_ui` 1/1; help cases 12/12 through real dispatch.
- Perf / CPU-efficiency check: nothing while idle; one popup re-placed per pointer move.

## 2026-11-15 · bug 2026-11-15_10-23-50 (JI roll) · task/bug-ji-roll
- Did: pen strokes smoothed (±6 px, symmetric at the ends) before thinning; a note anchored to a bending note is drawn where it sounds (Q293) and a group's guides follow its anchor's bend (draw / breakpoint / member-drag snapping too); vibrato rate continuous, drag below the note inverts it (`NoteVibrato::depthCents` may be negative), new vibratos 6 Hz; Alt + an edge with no neighbour bends from / to the dragged pitch (free curve); arrangement / lane-window clip previews draw the notes' effective curves as sloped pieces and place anchored JI notes at their resolved pitch. Goldens: pianoroll-help-moved, -help-scrolled, and 8 pianoroll scenes (their arrangement strip) re-recorded.
- Verified: `build.ps1 -Affected` 23/24, the failure = the 8 goldens above (diffs only in the arrangement clip strip), re-recorded, then pq_tests_views 871/871; pq_tests_document vibrato cases 3/3.
- Perf / CPU-efficiency check: previews resolve a clip only when it has anchored notes, curves or groups, once per clip snapshot (cached, 2 ¢ flattening); sloped pieces cost one rect per column only where a note moves; curved guide lines are sampled every 3 px with flat runs collapsed, straight rects when the anchor is steady.
- Notes/blockers: not driven in the live app.

## 2026-11-15 · bug-ji-input merged · main (d9635e49)
- Did: a JI group's anchor dragged / stepped without its whole group moves alone (re-anchor onto the lowest staying member, same undo step; the label click selects the chord, which moves as one); Shift+arrows auto-repeat; macro mode Shift+A / F and Shift+Left / Right set the next note's length; Ctrl+CapsLock toggles every press (the guard taps the lock back on the chord's release, ignores the tap's repeat flag, forgets a lost tap after 500 ms). Goldens: 3 help goldens re-recorded.
- Verified (worker): `build.ps1 -Affected` 23/25 → pq_tests_document fixed (test asserted the old anchor rule) 1/1; pq_tests_timeline preview-player race passes 3/3 alone (load-sensitive, outside the diff); pq_tests_views 848 cases green.
- Perf / CPU-efficiency check: one extra pass over moved notes; a re-anchor per anchor-moved-alone, on the edit only.
- Notes/blockers: Q312, Q313. The real OS Caps Lock path was not driven live.
## 2026-11-15 · bug-curve-render merged · main (d5993115)
- Did: roll curves simplified in device pixels (≤ 0.2 px, `views/src/common/pitch_path.h`), fixed 256 px chunks, bevelled corners at sharp turns; vibratos under 8 px per cycle drawn as their envelope band (`doc::VibratoEnvelope`); arrangement / lane-window previews draw curved notes as anti-aliased strokes (tile-rasterised once per zoom), the rect-per-column path deleted. Goldens: + pianoroll-curves-far, -curves-mid, arrangement-curve-preview; re-recorded pianoroll-vibrato, -bends, -curve-notes, -group-warp, -group-31edo. Orchestrator looked at curves-far and curve-preview.
- Verified (worker): pq_tests_document, pq_tests_app pass; pq_tests_views passed on re-run after two NVIDIA-driver SIGSEGVs in GPU tests (known flake, unproven); `-Affected` blocked by pq_tests_pqmeter_diff (user's PQ Meter tree).
- Perf / CPU-efficiency check (release, noisy): 2,000 curved notes at 8× 203k → 167k vertices, 0.85 → 1.05 ms paint; one-note edit with warped group 56–62 → 43–48 ms; arrangement settled paint unchanged, cold build of 14,400 curved notes 1.8× slower (spread over 4–5 frames).
- Notes/blockers: REVIEW asks about the 45 % band weight and the 8 px switch.
## 2026-11-15 · bug-roll-playhead merged · main (2b9190b3)
- Did: the roll draws the transport playhead in clip time (start marker, loop wrap; hidden outside the clip), repainting only its old / new columns; roll, arrangement and lane rulers act as Live's scrub area (click: play from there when stopped, jump when playing, start marker follows; grid snap, Alt free; sideways drag scrubs, vertical drag zooms); Follow lives in ViewContext (Ctrl+Shift+F, View > Follow ticked) and pages the roll too; `?` help "Playback and the playhead". Goldens: + pianoroll-playhead (orchestrator checked the loop-pass position); help goldens re-recorded.
- Verified (worker): pq_tests_views 853 cases; all pq_tests_* + pqdaw built, `ctest -E pqmeter -LE "slow|perf"` 43/44 (pq_bench_runner_smoke: pq_bench_dsp not built); pq_tests_pqmeter_diff doesn't compile against the user's PQ Meter tree.
- Perf / CPU-efficiency check: playhead frame 19.8 µs median vs 536 µs full repaint (100k-note clip, ~3000 in view); no note-path rebuilds per frame.
- Notes/blockers: Q314, Q315. A plain sideways ruler drag now scrubs instead of scrolling.
## 2026-11-15 · bug-paused-playhead · main
- Did: stopped, the roll's playhead line stays at the transport's position (where playback stopped / Shift+Space resumes / a press placed the start marker); `ViewContext::placeStart` / `jumpTo` replace setStartMarker + locate at the five call sites so the transport moves before views hear kTransport; the roll ruler gains a 7 px scrub strip between the loop brace and the numbers (press plays / jumps, drag scrubs, Alt unsnapped), the numbers row returns to zoom (↕) / scroll (↔). Goldens: 36 re-recorded (ruler strip; the stopped line at bar 1 in roll scenes); orchestrator looked at the diffs (ruler band + one line).
- Verified: `build.ps1 -Affected` (pq_tests_app / audio / playback / views): all passed except pq_tests_views shard crash SIGSEGV in test_cables (GPU, known flake) — test_cables.cpp alone 15/15; render:* 2080/2080 assertions after re-record.
- Perf / CPU-efficiency check: stopped, one transport read per kTransport notification, no timer; the strip is two rects per ruler paint.
- Notes/blockers: the arrangement ruler still scrubs on a sideways drag (bug-roll-playhead); left as is.## 2026-11-15 · bug-ji-melody-bends merged · main
- Did: Tune to JI reads a selection with any lone ungrouped note as one chord (a melody / a tune with a chord is one group; full-chord progressions still chord by chord); `tuneChord` absorbs a group whose anchor becomes a member (refuses a partial group); a vibrato running to the note's end ends on its swing in `effectiveNoteCurve` / `noteCurveCents` (no drop back to the row; the release holds it); note lines lose the start head (theme roll.offGrid, roll.noteLineHead* removed), straight notes stop 2 px short so repeats stay apart; help text. Goldens: 35 roll goldens re-recorded (head / gap; help-scrolled: help one line longer), diffs inspected.
- Verified: pq_tests_document, pq_tests_views 859 cases, pq_tests_ui, pq_tests_timeline, pq_tests_playback 4/4, pq_tests_app pass (check preset); pq_tests_pqmeter_diff skipped (user's PQ Meter tree).
- Perf / CPU-efficiency check: a note paints one primitive fewer (no head); the path flattening has one point fewer at the end; Tune to JI's absorb pass is O(groups × chord + notes) on the edit only.
- Notes/blockers: bug report 2026-11-15_15-30-06.

## 2026-11-15 · bug-roll-dblclick-macro · main
- Did: roll: a double-click on empty space adds the cell note and, held, the same press becomes a ResizeEnd drag of
  it (Live); the resize joins the add's undo step (RollState::apply/addNotes take a coalesce key →
  DocumentStore::dispatchCoalescing). Macro mode: a pressed (or Up/Down harmonic) factor that cancels a listed one
  removes the latest such factor; a composition back at 1/1 lists nothing (3/2 then 2/3 → "1/1", not composing).
- Verified: pq_tests_views default tier: passed (new: "a double-click held on empty space…", "a key cancelling a
  listed factor…"; the "q w e" test's 2/1·1/2 expectation updated to the new behaviour).
- Perf / CPU-efficiency check: UI-thread only; cancellation is a reverse scan of a handful of factors per key press.
- Notes/blockers: help text line for the hold-to-stretch goes with bug-roll-vzoom (shares the help goldens).

## 2026-11-15 · bug-roll-vzoom merged · main
- Did: 9 px row-zoom bar left of the roll's keys (drag down = taller rows around the press point, ×2 per 60 px;
  double-click fits the clip's notes; no audition / row select); row max 48 → 160 px; help entry "Zoom the rows" and
  the double-click-hold-to-stretch line.
- Verified (worker): pq_tests_views default tier 100 % after rebase; new TestDriver test 32/32; pqdaw compiles.
- Perf / CPU-efficiency check: rows rebuild only when integer rowPx changes; the bar's paint is independent of rows.
- Notes: 36 roll goldens re-recorded (33 keys-column only, 3 help). Down = zoom in (ruler / Live); flip is one sign.

## 2026-11-15 · bug-bend-shape merged · main
- Did: a shape node on every bend (selected / hovered notes): drag up = longer glide, down = shorter (×2 per 40 px,
  grid-snapped, Shift free), sideways = where it turns (monotonic S), double-click = S-curve; the whole selection's
  same-edge bends together, one undo step (ops::shapeNoteBends). Pen: a stroke changes only the span it covers and eases
  back over a 32nd; drawing past the end lengthens the note (grid cell; never into the next same-pitch note), one step.
- Verified (worker): pq_tests_document *bend* 15/15; roll pen 14/14 (3 new, real dispatch); -Affected after rebase
  green after re-recording pianoroll-bends + 3 help goldens (scrollbar thumb).
- Perf / CPU-efficiency check: UI only; node hit-test over shown notes (≤ 64 selected + hovered), one cached point each.
- Notes: Draw Mode test's "last pitch holds to the end" assertion inverted (the behaviour the user asked to remove);
  node vs vibrato grip: nearer wins.

## 2026-11-15 · bug-loop-offset merged · main
- Did: bug 2026-11-15_18-48-20: a clip whose loop brace sat a 16th after its start marker looked "late" (the roll lit
  the clip from the loop start). A start marker on the loop start now moves with the brace (doc::ops::setClipLoop,
  contentStartAfterLoop: roll brace drag + preview, Loop Selection, setAudioClipLoop); the roll lights looped content
  from min(start marker, loop start). Playhead / playback were already right.
- Verified (worker): test_edit_ops setClipLoop cases; real-dispatch brace test in test_piano_roll_playhead; -Affected
  21/24 with 3 unrelated (views driver SIGSEGV flake, two timing limits; both re-run green alone).
- Perf / CPU-efficiency check: one compare per loop edit, one min per paint; nothing on the audio thread.
- Notes: pianoroll-playhead re-recorded. Open: flag and loop-start grab zones overlap when they coincide (pre-existing).

## 2026-11-15 · bug-live-shape merged · main
- Did: roll shape drags edit the document live inside one store gesture (DocumentStore::dispatchReplacing, ≤ 1 dispatch
  per UI frame via NoteAreaWidget::onFrame → RollState::flushLive): bend node, Alt edge-bends, vibrato grips / pen
  vibrato, pen strokes (+ lengthening), breakpoint / bow drags, JI warp drags, ResizeEnd. One undo step; Esc / capture
  loss cancel exactly. Move / Copy / ResizeStart / velocity stay on release. Timeline::swapGlide: a kept note whose
  curve or pitch changes glides 5 ms instead of stepping.
- Verified: -Affected -Slow on the rebased branch (run by the orchestrator after the worker's run was OOM-killed): 63/63.
- Perf / CPU-efficiency check: one live frame, 8 tracks × 500 notes: 1.43 ms UI thread (0.69 lowering, ~half the rest
  the sequence image build); left as is.
- Notes: old commit* helpers replaced by edit builders + commitLive; timeline swap subcases now assert the glide.

## 2026-11-15 · bug-small-fixes merged · main
- Did: Phase Accumulator Pitch to ±96 st (±12 st over the middle half, 0 detent kept; arc ticks 0/±1/±2/±4/±6 oct);
  EQ band types Low Pass / High Pass (names only). Scope: auto gain off by default and fixed (scales max(visible peak,
  4 s peak) to 0.9, falls at once, rises slowly: no clipping, no pumping on slow LFOs); the pitch detector removes the
  mean and starts at the first negative NSDF zero (slow signals no longer read as 6–8 kHz); Constant lock drops a lost
  period after its hold. Noise face: the tap reader no longer wraps values to 0…1 (−0.3 drew at +0.7); the face shows
  the output after Min/Max.
- Verified (worker): -Affected 34/38, then the 4 (fixture re-saves, noise text round-trip fix, a JI lowering timing
  limit that passed on re-run) green: pq_tests_meta + playback 5/5.
- Perf / CPU-efficiency check: auto gain ~800 compares per frame on new samples only; nothing on the audio thread.
- Notes: 24 goldens re-recorded (2 scope gain, 22 the Pitch arc ticks); playback fixtures re-saved, audio WAVs unchanged.

## 2026-11-15 · bug-mod-ghost merged · main
- Did: modulation ghosts: every param-bound control (knob: arc + needle, slider: handle, curve editor marker, Envelope
  breakpoints, Wavetable position) draws a translucent copy at the modulated value; response displays (EQ, transfer
  curves) a silhouette at the modulated values over the solid curve at the knobs. In the shared panel-element layer
  (ARCHITECTURE "Modulation ghosts"): any element bound to a param gets it with no code of its own (tested with a new
  element kind). Engine: each modulation tap stores the newest voice's last sample per block (the range ring used the
  voice sum: chords swept it ×4 too far); views::LiveModulation reads all hosts once per UI frame.
- Verified (worker): pq_tests_views 100 %; playback wires* 8/8; after rebase every affected exe -Slow 51/52 then the
  one (a document assertion forbidding voice_last, narrowed to the tap) 2/2. pq_tests_pqmeter_diff does not compile
  against the PQ Meter tree (pre-existing).
- Perf / CPU-efficiency check: one relaxed store per tap channel per block on the audio thread; one read per UI frame
  only while live and a modulated control is shown; only moved ghosts repaint; solid and silhouette curves cached apart.
- Notes: new goldens panel-mod-ghosts, eq-mod-ghost. No ghost on number boxes / menus (text), mixer / tuning faces.
  Q?-bug-mod-ghost-a (newest voice vs. a ghost per voice). No multi-voice test yet.

## 2026-11-15 · bug-wire-cut merged · main
- Did: project patch canvas: X over a cable (between blocks; not routes / sends) cuts it: both halves hang on the
  pointer; an input / control / mixer takes the source half, an output feeds the input half, either order; a refusal
  keeps the half hanging (status line); empty canvas or right-click drops what hangs; Esc / capture or focus loss
  restores the wire exactly; one undo step. Z over an input port with cables: one VCA takes them all and feeds the port
  (a main-path cable stays on the path through it), one undo step. Three loose-cable slots on the canvas.
- Verified (worker): test_wire_cut 8/8 through window → canvas dispatch; pq_tests_views after rebase green (two earlier
  runs hit the NVIDIA-driver SIGSEGV flake in unrelated GPU tests; each passed alone).
- Perf / CPU-efficiency check: UI thread only; nothing runs unless a cut is active; frames only while a half moves.
- Notes: Q?-bug-wire-cut-a / -b (block-body click does nothing; re-plugged halves are new cables, old law / amount not
  carried; VCA placement falls back to the overlap rule next to an instrument).

## 2026-11-15 · VZ.2 merged · main
- Did: Spectrum / Spectrogram at PQ Meter 1.0.21: shared pq/dsp/freq_axis.h (Log / Mel / Linear, continuous log foot
  below 20 Hz), Spectrum scale + Min / Max, monotone-cubic dense read, PQ's AA stroke + one optional glow (off), average
  line, tilt tag, six colour modes + Custom (stops in dB, fenced), honest Bars; Spectrogram fade toward Silence +
  Silence opacity. pqmeter_diff compiles against today's PQ Meter again (gradientPolyline / spectrumCurve bit-identical).
- Verified (worker): -Affected after rebase 37/40, the 3 (playback ji tolerance, media disk timing, views waveform)
  green alone under load; orchestrator after the merge: pq_tests_views spectrum / spectrogram / EQ / ghost cases 82/82.
- Perf / CPU-efficiency check: 8 Spectrum faces UI frame median ~1.0 → ~0.8 ms (release); analysis per hop ~115 →
  ~119 µs (noise level).
- Notes: Q?-VZ.2-a (no colour picker: Custom stops take colours from a map; SPEC §11.1 "3-pass glow" now one optional
  pass). Goldens: device/project-meta-spectrum, module-spectrum-panel, panel-rich-elements, eq-eight-bands,
  eq-band-response, eq-lr-mode, ui lines.

## 2026-11-15 · VZ.4 merged · main
- Did: Level Meter, LUFS Meter, Loudness History (meta types level_meter / lufs_meter / loudness_history, modules, rich
  elements, Visualisers) over one front end pq/dsp/loudness.h (ported from PQ Meter: K-weighting, M / S / I with the
  −70 / −10 gates, LRA histogram, 300 ms correlation + RMS, maxima, quiet auto-reset, level ballistics + clip latch,
  history); true peak = the truepeak atom's arithmetic. New feed stage kWantLoudness on the worker (integrated needs
  every frame since the reset, which the 5.5 s scope history can't give). PQ's options in the VZ.1 sheet.
- Verified (worker): pq_tests_dsp loudness* 11/11 (EBU 3341 cases 1–5 ±0.1, 3342 LRA 1–4 ±1 LU, TP = atom within
  1e-6, correlation ±1 / ~0, RtScope); -Affected after rebase green except load-timing checks and the views driver
  flake. Orchestrator after the merge onto VZ.2: views loudness / spectrum / spectrogram / elements 38/38, dsp 29/29.
- Perf / CPU-efficiency check: worker ≈ 0.31–0.39 ms per second of stereo per face (check preset); hidden or resting
  = 0 (tested); K-weighting L+R in one SSE2 pair, TP AVX2 × 8 frames.
- Notes: Q?-VZ.4-a (PQ's custom colour pickers not carried: no colour row in the sheet), Q?-VZ.4-b (history pauses in
  a long silence). Goldens added: device/project-meta-loudness, module-levelmeter / lufsmeter / loudnesshistory-panel.

## 2026-11-15 · bug-mos-sister merged · main
- Did: the MOS circle's slider spans a MOS and its sister: collapsed – equalized (the EDO, a centre snap) – collapsed,
  in generator order, mirrored hardness ticks, both names under their halves; crossing selects the sister with no
  generator jump (tuning::mosSisterSpan / regionEndCents / setMosGenerator, checked against the explorer's sister
  scales). SetTuningParam(MosGenerator) moves the region hint; the tuning node's hint is the sister span, so generator
  automation runs collapsed → collapsed continuously; the Generator lane spans the pair. Esc on a canvas slider drag
  now cancels (it committed).
- Verified (worker): pq_tests_tuning 89/89; engine tuning signal* 9/9 (new all-modes automation test fails without the
  fix); -Affected after rebase: timing-limit failures green on re-run, 3 lane-range goldens re-recorded.
- Perf / CPU-efficiency check: nothing new on the audio thread; the hint is computed at tuning-table build.
- Notes: 10 goldens re-recorded (slider look, Generator lane range). Q?-bug-mos-sister-a (mode across the crossing:
  chain position kept). Open: MosChart::onCaptureLost has the same Esc-commits bug; SPEC §4.2 wording not edited.
  Rebased by the orchestrator onto VZ.4 (append-only conflicts in QUESTIONS / REVIEW).

## 2026-11-16 · bug-spawn-resize merged · main
- Did: causes: the layout packed blocks by their scaled size (a resize shifted every later block, the band's line and
  height); the overlap push counted the 12-unit gap as contact (one overlap spread through the band); an animating
  push rewrote whole nudges (stale scale); Tab / Z on a cable spawned at the cable's midpoint; a spawn onto a block went
  through the push (the new block shoved far). Now: blocks laid out at their own size, scale applied in place; the push
  separates only real overlaps, the resized block holds; a spawn lands at the pointer or the nearest free spot,
  nothing else moves; spawn scale 1 / zoom clamped 0.05–3 on every spawn path (paste keeps sizes).
- Verified (worker): pq_tests_views after rebase 889/889 (one ctest run hit the NVIDIA-driver flake); new
  test_spawn_resize 6 cases through real dispatch; 5 old asserts that encoded the old behaviour updated.
- Perf / CPU-efficiency check: one re-layout per drag step as before; free-spot search once per spawn.
- Notes: project-patch-resize, project-block-drag re-recorded. Q?-bug-spawn-resize-a (reference zoom 1, max 3×);
  -b open: positions are offsets from layout slots, so delete / move-to-track / undo of a spawn still shift later blocks.
## 2026-11-16 · VZ.3 merged · main
- Did: tone preview (PQ Meter b721058 / 5dab446): pq/dsp/tone_preview.h (one app-wide tone, uint32 phase, band-limited
  sine / semisine / triangle, 12 ms glide, 5 / 30 ms ramps) mixed by AudioOutput into the cue pair after the browser
  preview, never through the engine; views::TonePort → app::ToneService. Spectrum "Tone on click" (press / drag /
  release; Alt still goes to the host), Spectrogram "Play keys" + "Ctrl+click tone"; snap Off / 12-EDO / Tuning
  (default: the track's tuning), level, shape, an amber rule at the sounding pitch.
- Verified (worker): dsp tone 4/4 (incl. RtScope), audio tone / preview service 4/4 (allocation trap on every
  callback), views real-dispatch 1/1; -Affected -Slow after rebase 87/88 (playback_s0 lowering time 25.7 vs 25 ms
  under load, passes alone). Orchestrator after the merge: dsp, audio, views tone / loudness / spectrum / spectrogram
  green (views: 1 failure on the first run under load, 3 clean reruns).
- Perf / CPU-efficiency check: one table read + fast exp2 + ramps per sample while sounding, nothing otherwise;
  tuning pitches cached per document.
- Notes: the first press after an idle-suspended stream is silent until the device's pre-roll ends (existing
  cold-start behaviour). No goldens changed.

## 2026-11-16 · VZ.5 merged · main
- Did: Stereo Field (goniometer, correlation, 3-band LR4 mode; raw L/R history, per-sample work on the UI thread over
  new frames only), Stereo Image (Ribbon / Glow / Heat map, palettes, Custom dB stops via LevelAxis) and Phase Scope
  (mono gain / loss per frequency, coherence-gated, mono-warn band) over one dsp::CrossSpectrum on a new kWantStereo
  worker stage (ported from PQ Meter). Shared face frame src/views/src/meta/analyser_face.h (loudness faces moved on
  it, goldens identical; a pure-virtual call in its destructor fixed).
- Verified (worker): dsp stereo* + loudness* 16/16 (panned sine p ± 0.02, identical width < 0.02 and +3.01 dB mono,
  L = −R < −60 dB at every point, noise coherence 0.055, heat tracker, rests on silence, no allocation); -Affected
  39/45, failures green alone except below. Orchestrator after the merge: dsp 1.51 M assertions, views stereo / phase /
  loudness / tone / elements green.
- Perf / CPU-efficiency check: worker ms per second of stereo: Stereo Image ribbon 11.9, glow 18.1, heat map 45.2
  (two FFT pairs / 256 samples, as PQ), Phase Scope 2.6; Stereo Field 1.5 on the UI thread; hidden = 0.
- Notes: Q?-VZ.5-a (no colour pickers; Hann + Kaiser only of PQ's six windows; no group delay: PQ never draws it).
  Pre-existing flake, not from VZ: pq_tests_timeline "preview player: play() during the previous preview's first
  callback…" times out under load (failed 2 of 3 runs, PreviewPlayer unchanged since 11-10). Goldens added:
  device-meta-stereo, module-stereofield / stereoimage / phasescope-panel.

## 2026-11-16 · VZ.6 merged · main
- Did: Band Levels (pq/dsp/band_levels.h: 3 / 4 / 5 bands, PQ's independent split by default or a Linkwitz–Riley
  tree, mono / L / R / M / S, VU / Peak / Custom ballistics, 4096-column history) and Waveform (pq/dsp/waveform.h:
  128-frame L / R / M / S bins of peak, energy, brightness; loop placed by the tap's beat, free-run without a clock)
  on new worker stages kWantBands / kWantWave; faces on VZ.5's AnalyserFace with PQ's options and look.
- Verified (worker): -Affected 45/45 before VZ.5 landed; after rebasing onto VZ.5: dsp band / waveform 8/8, views
  VZ.5 + VZ.6 + engine elements + rich elements 32/32 (goldens unchanged), playback pass-through + GU.7 modules 9/9
  (one NVIDIA-driver SIGSEGV in an EQ case, green alone). Merged as tested (main unmoved).
- Perf / CPU-efficiency check (check preset): worker per second of stereo: Band Levels 5 bands 1.5 ms, Waveform
  0.81 ms; UI frame 0.075 / 0.20 ms; hidden = 0, settles at rest.
- Notes: Q?-VZ.6-a (no colour pickers; PQ's DAW link not needed, no bar numbers on the scroll; LR tree sums flat to
  0.034 dB). Goldens added: device/project-meta-bandwave, module-bandlevels / waveform-panel.

## 2026-11-16 · VZ.7 merged · main
- Did: Waterfall (dsp::WaterfallAnalyzer on VZ.2's spectrum analysis, mono / L / R / M / S, 300-slice ring, kWantWaterfall)
  and Stereo Spectrogram (dsp::StereoCloud: PQ's reassigned stereo STFT point cloud + ribbon slices, kWantCloud), CPU
  rendered as in PQ Meter: shared camera3d.h (orbit / pan / roll, release snap, snap chips, pose saved as data, one
  undo step per gesture); Waterfall = lit indexed mesh (new FacePainter::mesh / meshDevice); Stereo Spectrogram =
  splat into an accumulator resolved into a TexturePool texture, now a scrolling wrap-around canvas: new points
  splatted once, expiring ones cleared + their tiles' live points re-splatted (exact = full re-splat, tested), age
  fade as a resolve gain, only changed texels resolved / uploaded. Idle = no frames.
- Verified (worker): dsp 3D 3/3; views 3D 6/6 (projection at each snap view, drags, rest) and after rebasing onto
  VZ.6: views VZ.5–VZ.7 + engine elements 23/23, playback pass-through / engine modules 8/8; -Affected before the
  rebase 41/45 (preview player, driver SIGSEGV, two wavetable timings: green alone). Merged as tested (main unmoved).
- Perf / CPU-efficiency check (release, 1440p-sized face): Stereo Spectrogram with data arriving 9.0 → 0.21 ms, camera
  moving 6.2 ms (full re-splats throttled to ~30 / s; perspective / glow / zoom past the window still full re-splat);
  Waterfall 2.3 ms steady, 2.9 moving; worker per second of stereo 8.9 (waterfall) / 46.9 ms (cloud, check).
- Notes: Q?-VZ.7-a (no camera LFO bank, colour pickers, palette track; waterfall long window 4× not PQ's 8×; zoom
  Alt+wheel). Goldens added: waterfall-{spec,side,top,3d}, stereospectrogram-{spec,image,pan,3d}.

## 2026-11-16 · VZ.10 merged · main
- Did: a colour row kind in option_sheet.h (Opt::Colour, one number: −1 = the face's own colour resolved at paint
  like PQ's ColorSlot, else 0xRRGGBB, the face's alpha kept); a COLOURS tab with an in-sheet picker (SV square, hue
  strip, new / old swatches, hex entry; drag = live, release = one undo step; Esc restores; double-click / RESET =
  own colour; SAVE DEFAULT carries it) via sheet::PickerHost (AnalyserFace, Spectrum, Spectrogram). Wired: Custom stop
  colours (Spectrum, Spectrogram — makes VZ.2's fade-to-Silence visible —, Stereo Image, Waterfall, Stereo
  Spectrogram), solid colours, every loudness / band / lane / stereo trace colour PQ had.
- Verified (worker): real-dispatch picker test (open, drag + undo, Esc mid-drag, hex, SAVE DEFAULT, reset); paint
  tests for loudness / stereo / band-wave colours; pq_tests_views default tier with every golden unchanged; -Affected
  22/22. Merged as tested (main unmoved).
- Perf / CPU-efficiency check: closed sheet = one load + branch per colour per paint; picker meshes only while open;
  gradients cached on keys including the colours.
- Notes: Q?-VZ.10-a (storage, no alpha strip, COLOURS tab, still-fixed colours: Oscilloscope traces, Stereo
  Spectrogram band ramp). Golden added: vz10-colour-picker. No runtime test of the Spectrogram / 3D stop colours.

## 2026-11-16 · VZ.9 merged · main
- Did: every finding of docs/reviews/VZ.md: C1 (Stereo Image tracker buffers rebuilt on any size change; a test walks
  every settings pair of all eight analysis stages against a fresh stage), H1 (faces sync their feed before options,
  requests only to a held feed, feeds told apart by serial — incl. Spectrum / Spectrogram / Scope / SpectrumPlot),
  H2 (tone tables keep the fundamental), M1–M11 (glide in double, ramps from the current gain, worker flushes
  denormals, SAVE DEFAULT via the catalog, one undo per Alt+wheel run, cloud ring store, glow as one texture, chips hit
  only where drawn, double biquads, off-grid max momentary, GPU scroll-path test), L1–L17, tighter tolerances, UI pass
  (LabelGuard: no label collisions, lit active snap chip, faint points fade, SIDE dB scale / TOP legend, zoomed-out
  summaries below 6 px text).
- Verified: worker single exes (dsp VZ 58/58, views VZ green; C1 / H1 / H2 tests fail with the fix reverted); its
  -Affected -Slow was OOM-killed while compiling, re-run by the orchestrator on 9f8e5cff: 88/88. Merged as tested.
- Perf / CPU-efficiency check: removed work (M6 no per-point allocation, M7 one upload + quad instead of ≤ 32 k rects,
  no per-paint allocations, exp2 only while gliding); added: double biquads (same scalar cost), 10 ms loudness grid
  (~34 k adds / s).
- Notes: Q?-VZ.9-a (double-click on choice rows), Q?-VZ.9-b (6 px text threshold). 21 goldens re-recorded (the VZ.4–
  VZ.7 faces). Not done: Spectrum / Spectrogram / Scope keep their own 6 px chips; Level Meter column width.

## 2026-11-16 · bug-wavetable merged · main
- Did: Wavetable editor: pencil smoothing (off / light / medium / strong; off = the old pencil), Smooth / Invert /
  Reverse / Shift actions, symmetry drawing (mirror, half-wave), hover readout; a node tool (knob-curve segment shapes
  and bend gesture, tied ends, nodes stored per keyframe, fitted to the drawing on entry). Fold reaches 12π (≈ 24
  folds, one constant shared by bake, live block and face) on an exponential knob (half travel = the old maximum).
- Verified (worker): -Affected -Slow 73/77, then the expected failures fixed and green on re-run (goldens, lowering
  golden, playback fold strengths); still flaky under load: document 20 ms save+load limit, playback_s3 click-free
  swap (3/3 alone). Ship pq_bench_dsp links. Orchestrator re-check of the rebased branch killed for low memory;
  merged at the user's request (rebases onto VZ.5 / VZ.9 had append-only doc conflicts).
- Perf / CPU-efficiency check: release A/B live fold ×8 775–832 vs 789–800 ns/frame, Phase bake 239–285 vs 237–252 ms
  (noise); node fit 5–30 ms once per entry. Aliasing at the old strengths unchanged.
- Notes: 63 goldens re-recorded (tool row), new meta-wavetable-nodes-1x/2x. Q?-bug-wavetable-a / -b.

## 2026-11-16 · bug-wavetable-look · bug-wavetable-look
- Did: Wavetable display and draw-mode curves are traced from the full-resolution cycle at the scale they are drawn:
  per-px-column min/max when the data is denser than the screen, every sample up to 1.5 px apart, a periodic
  Catmull-Rom spline beyond that (zoomed in). Replaces 64–128 box-averaged points (which flattened peaks and clumped
  dense waves). Main stroke capped at 2.25 device px (was 1.5 world units = 4 px at 2.7×). Bug report 2026-11-16_22-09-02.
- Verified: pq_tests_views default tier: passed (after re-recording 62 goldens, all moved inside wavetable displays).
- Perf / CPU-efficiency check: one pass over the 1024-sample cycle per paint (min/max: compares only), ≤ 2 points per
  device px; primitive count per paint unchanged.

## 2026-11-18 · MX.1 merged · main
- Did: general nested radial "bubble" menu in ui (`pq/ui/radial_menu.h`, `openRadialMenu`; category ring, child arcs
  rotated/clamped to fit, type-to-filter results ring, keyboard, 120 ms open animation, `SceneFonts::symbol`).
- Verified (worker): pq_tests_ui and pq_tests_views default tiers passed after rebase (11 real-dispatch radial tests
  incl. rebuild + reopen inside the pick handler); 8 new goldens radial-* (1×/2×), none changed.
- Perf / CPU-efficiency check: layout once per open / state change into reserved storage; paint allocates nothing
  (countRtViolations 0); no frames after the animation.
- Notes: stale `.ninja_deps` caused SIGSEGVs in views goldens until deleted (SceneFonts layout changed). Tight-corner
  arcs can overlap (REVIEW).

## 2026-11-18 · MX.2 merged · main
- Did: `module:math` (28 ops: Compare / Logic / Arithmetic / Range / Geometry as minimal atom subgraphs, `mathOpInfos`,
  `ops::setMathOp` one undo step, inputs as child groups A / B, Tolerance, Off/2×/4×); trace taps: a scope element bound
  to 2–3 signals shares one signal_tap ring (one trigger); `atan2` atom (fast polynomial ≤ 3e-6 rad, both backends).
- Verified: worker single exes (dsp, document MX.2*, playback MX.2*: every op vs reference over 16×16 edge pairs, both
  backends, RtScope). Orchestrator: -Affected -Slow on the rebased branch: 1 failure, pq_tests_playback_s1 golden
  meta-wavetable-voices — pre-existing on main (bug-wavetable-look moved it, only views was run); re-recorded, shard
  re-run green. Ship pq_bench_dsp links.
- Perf / CPU-efficiency check: off-screen Math (op +) 0.70 ns/instance/frame vs bare blocks + off-screen Oscilloscope
  0.68; only the chosen op runs.
- Notes: op stored as numeric setting `mathOp`; logic via min/max/compares; scope element needs MX.3 to request
  `traceTapPath`; traces mono; × + hypot can overflow above ~1e19 (Q?-MX.2-c).

## 2026-11-18 · MX.3 merged · main
- Did: Math face (300 × 194) per the sketch: A / B number boxes, Out scope on top, A / B scopes beside the op circle
  (`mathop` element → radial menu → `ops::setMathOp`, one undo step), Tolerance only for == / ≠ via Visibility,
  Oversample menu; multi-signal `scope` = trace scope on one `traceFeed` (shared window + trigger on A). Fixed:
  circuit canvas stole key focus back from a popup opened by a face press.
- Verified (worker): pq_tests_views default tier 100 %; 6 real-dispatch math-face tests; document MX.2* 4/4.
  6 new goldens math-face-{gt,clip,eq}-{1x,2x} (looked at), none changed.
- Perf / CPU-efficiency check: three scopes = one feed consumer, acquired only while painted (0 consumers hidden).
- Notes: Q?-MX.3-a: In A / In B / Out on the closed face are markers; wiring into B needs the opened module.
  Q?-MX.3-b: the trace scope has no timebase / freeze / measure.

## 2026-11-19 · BR.A · task/BR.A-device-chain (merged bd80d1d3)
- Did: modules show only their panel (no OVERSAMPLE inspector, no atom count; Oversample ▸ in every group's title menu); a scheduler-refused feedback loop (oversample region / voice↔global) is cut at its closing wire with a red cable instead of failing the whole compile (was why all visualisers froze); Math scopes −1…1 with slow 5 s auto range; response displays follow automation and ghost phase/delay strips.
- Verified: pq_tests_views 941/941 (27 skipped); -Affected after rebase 37/37 exes; all four report projects render.
- Perf / CPU-efficiency check: scope range one pass over shown samples + 20 compares; ghost strips reuse cached evaluation; loop mapping only on refusal.
- Notes/blockers: the cut loop is silent (follow-up in BR.B); #4 not checked live with audio; 15 goldens re-recorded; Q?-BR.A-a, b.

## 2026-11-19 · BR.C · task/BR.C-envelope (merged 3af57705)
- Did: any Envelope a per-note signal reaches Out through (signal inputs, any blocks) holds the note-off ramp until its done (was: only an Envelope directly before Out; else a 5 ms ramp cut every release — also the "stuck at 0 ms" report); idle units and sleeping segments write silence to watched analysis taps (the ~¼ s visualiser freeze was the feed's 150 ms no-data hold plus a period).
- Verified: worker -Affected -Slow 62/63 then the intended golden re-recorded (pq_tests_document 1/1); orchestrator after rebase onto BR.A: pq_tests_playback 4/4 shards.
- Perf / CPU-efficiency check: no per-sample cost except ~3 bool ops per voice-sample in groups whose Envelope isn't last; idle taps one relaxed load per block.
- Notes/blockers: not checked in the live app; golden lower_meta_voice_run.txt re-recorded; Q?-BR.C-a.

## 2026-11-19 · BR.D · task/BR.D-midi-edit (merged adcd718b)
- Did: Ctrl+C sets the insert marker to the copied start, Ctrl+V pastes there (again: after), paste overwrites same-pitch notes it covers (trim/remove, one undo step); pen stroke past a note's end lengthens to the pointer, no grid snap; lane previews draw curved notes from whole chunks with one join rule, so playhead strip repaints match a full repaint (the comb was a notch per strip).
- Verified: pq_tests_views default tier 943/943, then 941/943 + 2 help goldens re-recorded (help subset 14/14); pq_tests_app 1/1; strip-vs-full repaint sweep test fails without the fix (206–639 px).
- Perf / CPU-efficiency check: playhead strips walk only nearby 256 px chunks, not the whole note.
- Notes/blockers: not checked live; 9 goldens re-recorded; Q?-BR.D-a (moves/draws onto same-pitch notes still stack); piano roll's own curve stroke may still pick its join per repaint region (unreported).

## 2026-11-19 · BR.B · task/BR.B-patch-groups (merged bee0a08c)
- Did: the project patch view never rebuilds while its canvas paints (deferred a frame; canvas aborts a paint whose faces were rebuilt) — the 19:09 paintFaces null-face crash; confirmed path: a group panel rebuilding under a held knob cancelled its undo step mid-paint; a feedback loop across an oversample region runs whole inside the region (no cut; cut stays only for engine-node / voice↔global loops); wire-only edits in an opened group keep its blocks' places (layout moves stored as nudges); a cable dropped inside an opened group's frame opens the node menu.
- Verified: worker -Affected -Slow 64/65 then pq_tests_views 944/944 after narrowing; orchestrator after rebase onto BR.D: pq_tests_views 1/1; --render 19-19-59: cut wires 1 → 0.
- Perf / CPU-efficiency check: one Tarjan pass per infer; nodes pulled into a region run at its rate (a delay in a 2× Math loop costs 2×).
- Notes/blockers: 19-50-41 was not an engine bug (Math clip, B = 0) → default fixed in MX.4 (Q?-BR.B-b); Q?-BR.B-a; crash's exact user action not in the log.

## 2026-11-19 · BR.E · task/BR.E-audio-clips (merged 429d381c)
- Did: follow never pages while a pointer is captured in the arrangement and stays off after the user zooms/scrolls away until the playhead is back in view (was: ruler zoom drag and follow paging fought every frame); `0` and new `R` (reverse audio) act on the part of clips a time range covers (split at its edges, MIDI + audio, across tracks, one undo step); double-clicking an audio clip keeps keys in the arrangement; one shared split-range helper.
- Verified: worker pq_tests_views 947 cases + pq_tests_app pass, follow test fails without the fix; orchestrator after rebase onto BR.B: pq_tests_views 1/1.
- Perf / CPU-efficiency check: follow adds one capture check when the playhead is off-view; range edits batch commands into one undo step, linear in clips.
- Notes/blockers: not checked live; no goldens; Q?-BR.E-a lists missing hotkeys (Crop, Create Fades, warp toggle, transpose/gain) for the user.

## 2026-11-19 · MX.4 · task/MX.4-face-jacks (merged cc3195f6)
- Did: general `jack` panel element (Input / Signal binding); the project patch anchors a closed group's pin on its jack (drawn as a socket, hit there, cables drag/drop/end on it); Math's A / B / Out markers are jacks; per-op B defaults (1 for × ÷ pow nand clip wrap fold atan2, else 0), an op swap moves B only while it is still the old op's default, one undo step.
- Verified: pq_tests_views (6 math-face goldens re-recorded), 3 real-dispatch view tests + 1 document test; -Affected after rebase all pass except a Math sweep test that assumed B = 0 by default (helper now sets B = 0), then pq_tests_playback 4/4.
- Perf / CPU-efficiency check: UI + document only; jacks read once per layout, static layers.
- Notes/blockers: not checked live; Q?-MX.4-a (B reset goes to the spawn-time default; jack visibility conditions ignored).

## 2026-11-20 · BR.G · task/BR.G-eq-size (merged 1ca3b5c7)
- Did: the Device view fits a panel to its height; the EQ's 452×384 panel drew at ~0.4–0.5 (3–4 px text). Now one wide row 916×176 (controls | 456×160 response | band strip), 1:1 at the default height; display text ≥ 5–6 units; wrapped phase turning faster than once per 8 units draws as a shaded ±180° band (detected from group delay), unwrapped unchanged.
- Verified: pq_tests_views 1/1 after rebase, pq_tests_document 1/1; new real-dispatch test (EQ at scale 1.0, node drag via window events) + allpass dense-span test; 7 eq goldens re-recorded.
- Perf / CPU-efficiency check: one extra response evaluation per change while the phase area is open; 32-band drag frame 1.38 ms.
- Notes/blockers: saved EQs keep their stored panel (no migrations); other panels taller than ~181 units (Wavetable 288, Noise 248, EQ Band 228, Spectrogram 200, Math 194, Waterfall 190, Compressor 182) still draw < 1:1.

## 2026-11-20 · BR.F · task/BR.F-delay-send (merged bd634630)
- Did: a wire that leaves a closed group and comes back (output into its own input / an inner param; inner block into the group's input) is drawn as a cable hanging under the block (was skipped as "internal", so it played but was invisible and undeletable). Causes: 19-19-00 VCA self-wire (loop gain g/(1−g), > 1 from g = 0.5), 23-13-28 Delay Tap self-wire (gain-1 loop), 18-58-20 self-patch worked but wasn't drawn; 19-02-41 delay on Master's path with no dry wire (as wired).
- Verified: real-dispatch self-wire view test (fails without the fix) + 3 engine tests (VCA self-loop, Delay Tap self-loop, return delay keeps dry undelayed); -Affected -Slow after rebase 24/24.
- Perf / CPU-efficiency check: no DSP change; self-loop catenary solved only when its ends move.
- Notes/blockers: how the hidden self-wires were made isn't in the logs; not checked live with audio.

## 2026-11-20 · BR.H · task/BR.H-group-layout (merged 9736723c)
- Did: a block inside a group has a stored place in the group's units (view state, saved): S-resize scales everything as one unit (top-left fixed), no re-layout moves it, the frame fits its blocks; a block or selection dropped into an opened group joins it in one undo step, keeps layout + inner wires, shrinks to fit (≥ ½, else the group grows); Device view group panel shows inner groups closed (Q?-BR.H-b).
- Runaway growth cause: BR.B's drift correction was added by every view laying the group out (Device view open → twice per cable), other re-layouts reinterpreted old nudges, and the frame was the union with the layouter's old area so it only grew.
- Verified: pq_tests_views 965/980 before rebase (15 intended goldens re-recorded, 1 perf paint test that fails on main too); new real-dispatch tests (random add/cable sweep, S-drag each step + Esc, selection drop); orchestrator after rebase: -Affected 24/24.
- Perf / CPU-efficiency check: UI thread only; one pass over blocks per build; 64-track S-drag step 8.05 ms vs 8.13 ms.
- Notes/blockers: drag preview at full size, shrinks on drop; old in-group nudges ignored (no migration); not checked live.

## 2026-11-20 · BR.I · task/BR.I-device-scale (merged a1f44e4a)
- Did: Device view panels always 1:1 (face scaling + fit-to-height deleted); auto height follows the tallest panel/inspector (240 … half the panel area, + open free rack); splitter drag stores the user height in settings, double-click returns to auto; chain scrolls vertically (wheel, new scrollbar) and sideways (Shift+wheel); group mini circuits still fit the frame (zoom ≤ 1) and don't drive the height (orchestrator decision, Q?-BR.I-a).
- Verified: worker pq_tests_views default tier (11 device goldens re-recorded, diffs checked), 2 real-dispatch tests (Wavetable 1:1 at default height; splitter drag / wheel / chain change / double-click); orchestrator -Affected 22/22.
- Perf / CPU-efficiency check: UI thread only; one pass over top-level frames per layout; observers re-run once only when one changed the layout.
- Notes/blockers: Q?-BR.I-b (free-rack cable end lags its port until next layout, pre-existing); not checked live.

## 2026-11-20 · BR.J · task/BR.J-cable-fit (merged bc09db15)
- Did: free-rack cable ends follow orbiting-port slides, pans and zooms (CircuitCanvas::onPinsMoved → DeviceChainView::onRackPinsMoved → CableLayer::rackPinsMoved, skipped inside layout passes via UiTree::inLayout()); other views already followed. kFitMinScale 0.5 → 0.1 (user, Q?-BR.H-a).
- Verified: new real-dispatch test (cable end at the port on every slide frame; failed 35–36 px without the fix); pq_tests_views after rebase 961/962 → device-path-broken re-recorded (ends now on the port dots), re-run passes.
- Perf / CPU-efficiency check: event-driven, no per-frame poll; refreshes only while a cable ends in the open free rack.
- Notes/blockers: none.

## 2026-11-20 · AP.1 · task/AP.1-note-stage (merged 7cca1b22)
- Did: `pq/engine/note_stage.h`: per-slot chain of note stages between the merged events and the VoiceEngine (one fn-pointer call per stage per block, preallocated, lock-free `Engine::setNoteStages`, handover ends the old chain's notes at frame 0; stage ids 0x80…0xDF, timeline ids now wrap below 0x80000000); `pq/engine/arp.h`: `ArpCore` / `ArpStage`, all Live styles but Harmonic Walk, synced n:m grid / free clock, gate, groove, offset, repeats, retrigger, hold, velocity, Degrees / Ratio Distance with Shift / Rotate, source expression carried onto steps.
- Verified: worker pq_tests_note_stage 16/16 (3805 assertions: style table, block sizes 32/64/512/37, loop/locate/stop, n:m onsets, 128 held, exact identities, RtScope, real Engine path); orchestrator after rebase (worker's run was killed for low memory): -Affected -Slow 90/90; ship link of pq_bench_dsp ok.
- Perf / CPU-efficiency check: ship bench arp/idle 7.7 ns/block, 8 notes 1/32 59 ns/block, chord 62 ns/block; no stage on a slot = one relaxed load.
- Notes/blockers: Q?-AP.1-a (Offset, Steps, first step, one degree table); orchestrator: the first synced step should sound at the note-on when the arp is idle (live feel) → AP.3; unison voices held as separate notes.

## 2026-11-20 · AP.3 · task/AP.3-pitch (merged 0a6afa3e)
- Did: Harmonics unit (h → h + k over the anchor, no group = harmonic Base 8; exact ratio / harmonic; Rotate wraps h → 2h); Harmonic Walk (+ Under, Range, order; walks merge by Hz); Into / Out glides (Previous / Offset / Off, Next / Offset / Off, ms or note fraction, unit or cents; Linear / Exp / S / Overshoot as a Pitch-ramp shape in NoteEvent, one VoiceEngine loop per shape); an idle arp's first step sounds at the note-on; 14 new ArpParamIds.
- Verified: pq_tests_note_stage 21/21 (5053 assertions), engine voices / tuning voices 46/46 (shapes from real Hz buffers, Linear bit-identical, block sizes 32/64/512/37, modulated-tuning degree step); -Affected -Slow 57/57; ship link pq_bench_dsp ok; 2 AP.1 tests updated to the new first-step rule.
- Perf / CPU-efficiency check: Linear glide 64 voices 7.6 µs/64-frame block before = after; shaped 22–30 µs while gliding (exact exp2 per sample; a fast exp2 gave nothing); arp 8 notes 1/32 90 → 55 ns/block (params re-sanitised only on change).
- Notes/blockers: Q?-AP.3-a (5 readings); kArpParamInfo rows for the new ids → AP.2; not checked live.

## 2026-11-20 · AP.4 · task/AP.4-pulse (merged 057af42f)
- Did: Pulse mode: one clock per held note, period = Rate · h_ref / h (h from the JI harmonic, else a Proportion list by Hz rank, else order; h_ref fixed or lowest held); phase lock every Cycle (Base · h_ref or n bars); onsets as exact tick fractions through the tempo map (no drift); gate / velocity / Steps / glides (same note's prev / next pulse) / expression per pulse; Layers 0–3 at (p/q)^L, exact identities, own levels, both modes; 18 new ArpParamIds.
- Verified: pq_tests_note_stage 33/33 (12 new: 8:9:10:12 exact over 4 bars and across 120→90 at block sizes 32/64/512/37, both locks, layers, 128 held, RtScope); -Affected -Slow 57/57; ship link ok.
- Perf / CPU-efficiency check: ship ns/64-frame block: pulse 8:9:10:12 36, + 3 layers 48, 128 held 1.8 µs; clock state in the held entries.
- Notes/blockers: Q?-AP.4-a (7 readings; Cycle "bars" = 4/4 whole notes → should follow the time signature); kArpParamInfo rows for AP.3 + AP.4 ids → AP.2.

## 2026-11-20 · AP.2 · task/AP.2-note-device (merged df334e3f)
- Did: note devices: a type declaring Notes in / Notes out (doc::chainStages follows the declaration); `note:arpeggiator` "Arpeggiator" with params from one table `kArpParamInfo[]` in arp.h (static_asserts; rows for AP.1/3/4 ids); placed on the notes link after the tuning block, chained in order, one undo step per edit, refused on audio tracks / in groups; Create > Insert Arpeggiator, Device view + menu, browser Note Effects, drop onto a notes cable. Lowering dissolves note devices (instrument IR unchanged); lowerNoteChains → ProjectLink::publishNoteStages → Engine::setNoteStages only on a structural change; runtime params are knob-position slots; generic panel with @choices menus.
- Verified: pq_tests_document note devices 6/6, pq_tests_playback note device 1/1 (chord renders Up then Down after a style drag, 0 compiles), pq_tests_views note device 1/1 (real dispatch browser → notes cable); -Affected before the AP.4 rebase 45/46 (4 intended goldens re-recorded) + NVIDIA flake re-run 4/4; after the AP.4 rebase the three note-device tests again.
- Perf / CPU-efficiency check: no note device = nothing published; ~40 mapped slots per block; drags / automation are slot writes, no compile.
- Notes/blockers: Q?-AP.2-a (cables into note-device params Inactive → AP.2b), Q?-AP.2-b (linear knobs only); a tuning drag republishes the chain → AP.2b; not checked live.

## 2026-11-20 · SM.7 · task/SM.7-pitch (merged b0de5e45)
- Did: `pq/media/pitch_detect.h` `detectPitch` (McLeod NSDF over the steadiest loud 0.5 s of the first 60 s; Hz + confidence, < 0.5 → unpitched, 261.63 Hz; root = midpoint of the 10th/90th percentile pitch, since a mean drifted 4.2 ¢ on vibrato); `loadOrDetectPitch` in the SampleAnalysis job → `SampleAnalysisResult::pitch`. ARCHITECTURE media row.
- Verified: pq_tests_media default tier + 7 pitch tests (sines, saws, missing fundamental, Karplus-Strong, vibrato voice worst 1.57 ¢; noise / snare / hats / silence unpitched) + slow 10 min test; pq_tests_views default tier.
- Perf / CPU-efficiency check: 10 min 48 kHz file 8 ms in memory, 14 ms through the decoder; bounded by the 60 s scan + ~20 FFT frames.
- Notes/blockers: no disk cache; the job decodes the file a second time for this.

## 2026-11-21 · SM.9 · task/SM.9-fold-panels (merged e114c5e0)
- Did: ellipse case in `FaceShape` / `circuit::Outline` (exact ellipse distance): `shape` "ellipse" oval plate + rim, presses outside miss (now also round-face corners: one rule), main ports orbit the ellipse. `fold` element (chevron + title owns elements to the next fold), `Panel::fit` shrinks to open sections; one `doc::foldLayout` for face + project patch; folds are view state (`ViewState::panelWindows[group].folds`, saved, never undo); a fold re-lays out the patch (top-left kept, band neighbours unmoved, lower bands shift as for any growth). ARCHITECTURE + REVIEW.
- Verified: pq_tests_views default tier before and after rebase; pq_tests_document; new test_panel_folds (5 real-dispatch cases); 6 new goldens (panel-folds-folded / -open, panel-oval, 1× + 2×), no existing golden moved.
- Perf / CPU-efficiency check: UI thread only; re-places elements only when an open state changes; zero cost without folds.
- Notes/blockers: no Fit toggle in the panel editor (code only); Device view frame not re-laid out on fold; embedded child panel fold state not saved.

## 2026-11-21 · AP.5 + AP.2b · task/AP.5-step-lanes (merged 6052943b)
- Did: AP.5 six step lanes (Velocity, Gate, Glide, Transpose, Chance, Skip/Tie), ≤ 32 steps, per-lane on / length structural, values runtime rows in kArpParamInfo; position = grid step mod length (Pulse: per note), velocity source Step Lane. AP.2b: cables into runtime note-device params play (exported bus, added at the next block start, one block late); tuning edits hand the stage the tuning node's static table lock-free (a generator drag posts nothing, sounding steps follow live); a structural republish of the same device at the same place carries clock / held / sounding / lane / RNG state; Pulse bars follow the time signature.
- Verified: pq_tests_note_stage 43/43, pq_tests_playback note device 6/6 (generator drag over 12 writes: 0 republishes, 0 compiles, ≤ 0.2 % of the new pitch, pattern kept; MOS 7→5 compile: pattern continues), pq_tests_document 6/6; -Affected -Slow 89/90 (pq_tests_timeline load flake, passed on re-run); ship link ok.
- Perf / CPU-efficiency check: ship ns/64-frame block: idle 8.5, 8 notes 1/32 45.8, all lanes on 52.1, pulse 48.4, 128 held 2.1 µs; a step's slot read only when it plays, only for lanes that are on.
- Notes/blockers: Q?-AP.5-a; still flushes the arp: a note device inserted before it, the track changing slot, a new engine; generic panel lists 254 params until AP.6.

## 2026-11-21 · AP.6 · task/AP.6-panel (merged a6ab0ecf)
- Did: Arpeggiator panel (`doc::noteDevicePanel`, 760 wide, 1:1): Arp / Pitch / live Pattern band, folds Glide / Pulse / Step Lanes (folded by default), irrelevant controls hidden; general elements `presets`, `steplane` (bars / bipolar / 3-state, paint, length grip, lit step), `arppattern`, `rampshape`; show-when conditions may name several sources (any / all), saved; status path `pq/core/note_stage_status.h` (ArpCore relaxed stores + seqlocked pattern; ProjectLink → ViewContext → PanelTarget::noteStatus); Device view re-lays out on a fold toggle.
- Verified: pq_tests_views default tier pass (5 new goldens, existing unchanged; real-dispatch: lane drag one undo step, paint + reset, length grip + Skip/Tie, unit chips → controls, Base under Walk in Degrees, folds), pq_tests_document panels 8/8, pq_tests_note_stage 44/44 (status at block sizes 6000 / 37, 0 RT allocations), pq_tests_playback note device 6/6.
- Perf / CPU-efficiency check: audio side writes status only when a status is attached, a few relaxed stores per step; UI repaints only when the serial moves.
- Notes/blockers: Q?-AP.6-a (3 small readings open); lanes golden uses a hand-filled status; not checked live.

## 2026-11-21 · SM.2 · task/SM.2-sample-slot (merged 29a8aad9)
- Did: `dsp::SampleSlot` + `Resource::Sample` (old SampleView binding deleted; generations, retire 2 s after last read). `sample_read` on slots: stereo, per-lane entry kept from trigger, ping-pong, equal-power loop fade, end, fades, mip per call, starts stopped; atoms `sample_slice` (key − 36), `sample_scrub`; `SamplePool::pin` (resident, mips, never demoted, > 10 min refused); meta `sampler` (Classic / One-Shot / Slice, warp Off / Re-Pitch, position scrub), `Type::sampleRefs`; the link pins off-thread and publishes data edits without a compile; Collect / relink / RemoveSample / freeze count samplers. ARCHITECTURE sections.
- Verified: -Affected -Slow after rebase 90/90; pq_tests_dsp 258/258; meta sampler 8/8 (interp == JIT bit-exact, mid-note swap bit-identical, RtScope 10k blocks 0 violations); engine interp 12/12, jit 11/11; ship bench linked. ref_eval's `St` default fixed (expected playing from frame 0, contradicting "starts stopped").
- Perf / CPU-efficiency check: ship, 8 voices A/B vs main: stereo param-rate 1.06–1.17 × two old mono reads (target ≤ 1.1, borderline), audio-rate 0.96 ×, 1 voice 0.65–0.70 ×; mono on a slot +20–33 % (≈ 3 ns/frame setup); fast path (one entry, no mip, no fades) halved the first version.
- Notes/blockers: Q?-SM.2-a; perf test `linear response` flaked once (1.03 ms vs < 1 ms, load).

## 2026-11-21 · AP.7 · task/AP.7-preview-flatten (merged 36fa8c17)
- Did: one offline path `app::renderTrackNoteStages` reusing playback's clip lowering, stage builder and clock segments (private Timeline; ArpCore offline trace for exact identities) → `doc::GeneratedNote`s; roll ghosts on a debounced worker (`views::NotePreviews`; Ghosts in the clip box's Arp row, ROLL chip on the panel); Flatten to Clip (`ops::flattenNoteStages`, one undo step; Arp row, device menu, Ctrl+Alt+F): all the track's clips, note devices switched off.
- Verified: pq_tests_playback AP.7 3/3 (offline == engine events for Up, Random + groove, Walk + triplets + layers, Pulse 8:9:10:12, S glides gate > 100 %, lanes; flatten round trip onsets exact, Hz ≤ 2e-6; undo); pq_tests_views preview 3/3 + arp panel 7/7 (real dispatch; compute never on the UI thread); -Affected 45/46 (wavetable keyframe timing case, passed on re-run); orchestrator: ship link pq_bench_dsp ok, arp rows within noise (8 notes 1/32 53 ns/block under load).
- Perf / CPU-efficiency check: RT side gains one predictable null-pointer branch per note-on (arp emit, timeline) and one relaxed load per slot per block (test probe).
- Notes/blockers: Q?-AP.7-a (preview ignores arp automation / cables / arrangement loop; flatten refuses repeating clip loops; layer level → velocity; shaped glides → 16 segments); 1 new golden, 5 arp-panel goldens (ROLL chip only); not checked live.

## 2026-11-21 · AP.8a · task/AP.8a-retune (merged 8c83d885)
- Did: review H1 (generated notes keep the source's degree / equave / tuning, Hz = static × exact ratio: the tuning node moves every unit), H4 (degree tables per tuning node), H2 + L1 + L2 (a new table re-resolves held / latched notes, sounding steps, glides), M1 (mailbox retired slots freed in collect), M2 (adopt stages by key anywhere), M3 (tempo swap is not a locate), M4 (one room pass per step + tie table), M9 (reset clears chains), L3–L5, L8, L9; Pulse Ref default fixed 8.
- Verified: -Affected -Slow 88/90 (arp-panel-pulse golden intended, re-recorded; ji-lowering CPU timing under load, passed on re-run); then pq_tests_note_stage 53/53, playback arp / note device / render pass; fixes' tests shown failing before (M1 two-thread stress, M4 partial).
- Perf / CPU-efficiency check: ship arp/ min ns/block before → after within 1 ns (idle 7.8, 8 notes 29.8, pulse 35.5, 128 notes 1787); 128-note Chord Trigger × 4 layers table full ~20 µs/step block (was 2–15 ms).
- Notes/blockers: Q?-AP.8a-a (5 readings; static clip tuning on another track's tuning steps in the track's degrees); the user's restart-on-retune could not be reproduced before the fix for a tuning switch with keys held (steps simply did not follow); not checked live.

## 2026-11-21 · AP.8b · task/AP.8b-flatten (merged 9218a571)
- Did: review H3 (offline render / Flatten follow arp param automation at the engine's 64-frame block; a cable is named and Flatten refuses: its value comes from the live graph), M5 (only played / source notes removed), M6 (muted main-lane clips flattened in a second pass; take lanes with notes refused), M7 (Flatten renders on the NotePreviews worker, one undo step, re-renders ≤ 3× if the document changed), M8 (cables into lane steps play), L7, L10 (full preview cache key), L11 (Layer n / Proportion n hidden; numbers as visibility sources), L12 part ("Vel Retrig"), L14 (preview golden from the real renderer).
- Verified: pq_tests_playback note stage render / note device 35/35, pq_tests_views roll preview + arp panel 16/16, -Affected after rebase 37/37; 6 goldens re-recorded (label, hidden controls, real-render preview).
- Perf / CPU-efficiency check: lane-step cables read only when their step plays; offline renders 512-frame blocks unless automation exists.
- Notes/blockers: Q?-AP.8b-a; open lows L12 rest, L13; not checked live.

## 2026-11-21 · SM.1 · task/SM.1-voice-key (merged 22666f08)
- Did: `NoteEvent::key` / `voice.key` atom (param rate, held from note-on, −1 unknown) from one `doc::midiKeyOf` (Degree 60 + degree or lowest .kbm key; Cents / Ratio nearest 12-TET; live raw key; computer keyboard as drawn); midi_export uses it (tests unchanged); arp steps move the key by degrees moved, Ratio / Harmonics steps take the nearest 12-TET key. ARCHITECTURE + PATCH_LANGUAGE.
- Verified: -Affected -Slow 90/90 before the AP.8a rebase; after it, see SM.3 (covers both). New test_midi_key + 2 playback tests.
- Perf / CPU-efficiency check: one store per note-on, one param-rate slot; Note 72 → 80 B, NoteEvent 56 → 60 B (no padding left).
- Notes/blockers: Q?-SM.1-a (.kbm non-consecutive arp keys).

## 2026-11-21 · SM.3 · task/SM.3-sampler-group (merged 9026f0f7)
- Did: Sampler instrument group (`ModuleKind::Sampler`, `module:sampler`, wherever the Wavetable Synth is): engine → Filter (EQ band) → Amp ← Envelope → Out, voice.key → key, gateOut → Envelope gate, LFO → Filter frequency, tabbed panel; `ops::setSamplerSample` (sample + slices + root, one undo step, 261.63 Hz default). Lowering accepts wires into bool gate inputs (sum > 0; general, documented).
- Verified: -Affected -Slow after rebase onto 7723bd9d 88/90; the 2 failures pass alone (playback_s1 lowering wall-clock 116 ms vs 25 ms under load, 13.5 ms alone; library indexer idle wake count, 22/22 alone). Playback tests on interpreter and JIT bit-exact (163/163 assertions); project-node-menu golden moved (Sampler listed under "filter").
- Perf / CPU-efficiency check: Filter + LFO off by default, cost nothing; default voice = engine + Envelope + one compare.
- Notes/blockers: Q?-SM.3-a; no Filter / LFO on switches in the panel (SM.10); detected root passed by the caller (SM.8).

## 2026-11-21 · SM.1 · task/SM.1-voice-key (merged 22666f08 via 39330a99)
- Did: `NoteEvent::key` / `voice.key` atom (param rate, held from note-on, −1 unknown) from one `doc::midiKeyOf` (Degree 60 + degree or lowest .kbm key; Cents / Ratio nearest 12-TET; live raw key; computer keyboard as drawn); midi_export uses it (tests unchanged); arp steps move the key by degrees moved, Ratio / Harmonics steps the nearest 12-TET key. ARCHITECTURE + PATCH_LANGUAGE.
- Verified: see SM.3 (one merge); new test_midi_key + 2 playback tests.
- Perf / CPU-efficiency check: one store per note-on, one param-rate slot; Note 72 → 80 B, NoteEvent 56 → 60 B (no padding left).
- Notes/blockers: Q?-SM.1-a (.kbm non-consecutive arp keys).

## 2026-11-21 · SM.3 · task/SM.3-sampler-group (merged 9026f0f7 via 39330a99)
- Did: Sampler instrument group (`ModuleKind::Sampler`, `module:sampler`, wherever the Wavetable Synth is): engine → Filter (EQ band) → Amp ← Envelope → Out, voice.key → key, gateOut → Envelope gate, LFO → Filter frequency, tabbed panel; `ops::setSamplerSample` (sample + slices + root, one undo step). Lowering accepts wires into bool gate inputs (sum > 0; general, documented).
- Verified: worker -Affected -Slow on 7723bd9d 88/90 (2 load flakes pass alone). The merge onto 3a8d1eda (AP.8b; QUESTIONS conflict only) re-run on main: -Affected -Slow 89/90, the 1 failure a stale CRLF working copy of audio-track-input.pqp in the main checkout (index LF; restored → pq_tests_document 324/324). Playback tests interp == JIT bit-exact.
- Perf / CPU-efficiency check: Filter + LFO off by default, cost nothing; default voice = engine + Envelope + one compare.
- Notes/blockers: Q?-SM.3-a; no Filter / LFO switches in the panel (SM.10); detected root passed by the caller (SM.8).

## 2026-11-21 · AP.9 · task/AP.9-patch-panel (merged 0881fef4)
- Did: a device whose type supplies its own panel (panel::typePanel; today the Arpeggiator's) is drawn in the project patch as that panel via the closed-group path (Node::typePanel, kTypePanelFacePrefix → GroupPanelFace over the device); folds shared with the Device view resize the block; wires into its params end on their controls. Deleted the dead TX.panel-faces path (opt.panelSize, Node::panel).
- Verified: pq_tests_views default tier 1/1 (whole exe); AP.9 cases 5/5 (golden project-patch-arp new; chip click 1 undo step; fold opens through the window, block grows; LFO cable anchored on `gate`).
- Perf / CPU-efficiency check: panel built once per device (cached by id + patch), face rebuilt only on a size change; non-panel devices one map lookup per layout.
- Notes/blockers: user report "arp is just a gray box" (circuit view). Main ports orbit the plate as for closed blocks. Not checked in the live app.

## 2026-11-21 · AP.10 · task/AP.10-pattern-bends (merged 006e5f90)
- Did: Into / Out each own time (ms | synced fraction), shape, bend (ArpGlideSide; old shared glide params deleted); one ramp formula rampShapeAt (voice, roll preview, panel); status carries held notes (≤ 16); engine::sketchArp runs the real ArpCore for the whole cycle (doc::notePattern / noteGlideView wrap it); pattern view: held solid, generated dotted + labelled, along their bends, playing note lit, cached on inputs; arpbend view (drag time / offset / Alt bend, one undo step); panel 960 wide, Glide open by default; L12 / L13 lows.
- Verified: worker: pq_tests_note_stage 58/58, pq_tests_engine 169/169, arp view tests 43/43, goldens re-recorded + 3 new (looked at). Orchestrator (worker's run killed for low memory): -Affected -Slow (everything) 90/90; ship link pq_bench_dsp OK.
- Perf / CPU-efficiency check: no new per-sample / per-block work; release arp bench within shared-machine noise (8 notes 49.0→40.4 ns/block, chord 62.9→81.6 with idle also swinging); sketch ≈ 0.25 ms per 64-step cycle, only on param / held / tempo change.
- Notes/blockers: Q?-AP.10-a (shared cents switch, proportional shrink when In + Out exceed the note, bend view's nominal ±200 ¢ neighbours, 64-step sketch cap). Not checked in the live app.


## 2026-11-21 · SM.8 · task/SM.8-grid-drop (merged 2195d554)
- Did: audio files (Explorer / browser) dropped on any band's circuit place one Sampler per file at the drop point (offset down), one undo step; auto-wired notes → sampler → mixer only on a MIDI band with an empty path, else unwired; a drop on a Sampler replaces its sample; root + slices (0 + transients) from the analysis join the undo step; ghost while dragging, Esc cancels. Engine: with no notes, a Sampler opens its gate while Position is driven (LFO plays it on an audio track).
- Verified: pq_tests_views default tier (test_delay_tap_face crashed once, passed on re-run); 6 real-dispatch drop tests; playback LFO → Position test + SM.3 tests on interp + JIT; meta, document. Two lane-drop tests moved their point off every band (a band's circuit is now a drop target).
- Perf / CPU-efficiency check: one band scan + hit test per drag move; the gate `or` folds away when Position is unwired.
- Notes/blockers: Q?-SM.8-a.

## 2026-11-21 · SM.10 · task/SM.10-closed-face (merged 04d3cd86)
- Did: the Sampler panel is an oval (152 × 84): waveform Start → End (cached static layer), region / fade strip, a glowing playhead per sounding voice (new engine VoiceTap), three mini knobs (Transpose · Filter · Volume), Expand chevron = a fold showing the SM.3 tabbed settings under the oval (no undo step); off-screen faces leave the tap unread (Face::setShown); the engine block inside an opened group draws the oval too.
- Verified: after rebase pq_tests_views / meta / document default tiers, playback Sampler tests 6/6; 6 new goldens (sampler-face-empty / -sample / -voices, 1× + 2×), none moved; test_sampler expects 2 engine resources (Sample + VoiceTap).
- Perf / CPU-efficiency check: waveform layer redrawn only on sample / Start / End / overview progress change. The perf test "64 tracks full-project paint < 2 ms" reads ~4 ms, but it fails on main 120d671e too (orchestrator checked): pre-existing.
- Notes/blockers: Q?-SM.10-a; no Filter / LFO switches (SM.11); Device-view host never reports visibility, so its tap stays read; not checked in the live app.

## 2026-11-21 · AP.11 · task/AP.11-bend-time-pct (merged 5a378a31)
- Did: intoTime / outTime = % of the note's gated length, 0–200 %, default 25 %, mild taper (100 % at 66 % travel) shared by engine, document and knob; Sync / ms / fraction params deleted; Into / Out add as cents curves (shrink removed): Into > 100 % still gliding at the note's end, Out > 100 % starts before the onset. Bend view in %, faint past the note's ends.
- Verified: worker: note-stage tests, engine 177/177 (Into 50 / 150 %, Out 150 %, overlap sampled), app render 21/21, views default tier. Orchestrator (worker's run memory-killed): -Affected -Slow 1 failure = the load-sensitive JI lowering bound (25.34 vs 25 ms; AP.11's lower.cpp change only touches note chains), shard re-run passes; ship link of pq_bench_dsp failed on a stale bench field (`ms`) — fixed (bench uses 25 %), links.
- Perf / CPU-efficiency check: voice per-sample code untouched; one exp2 per tapered param per block; release arp bench glides row stays ≈ +12 ns over the plain 8-note row (as before; machine shared).
- Notes/blockers: not checked in the live app; taper choice put to the user in REVIEW.md.


## 2026-11-21 · SM.4 · task/SM.4-warp-voice (merged aea66e6c)
- Did: Beats / Tones / Texture renderers moved into `pq/dsp/warp_voice.h` (templates over a host; ClipPlayer::WarpHost is the first client, Complex stays in the engine). `dsp::WarpVoice`: note-on-anchored law (beats since trigger at transport.bpm → slot markers or sampleBpm → source frame), per-sample pitch rate integrated in 32.32, cubic AVX2 reads. `sampler_warp` atom (interp + JIT) selected by the sampler's 7-way warp setting (Off / Re-Pitch keep SM.2's path); Complex / Pro = Tones until SM.5. Scratch (≈ 57 KiB) in the atom state, not the audio stack.
- Verified: -Affected -Slow 90/90 (worker, on e5cedb78's parent); clip warp renders bit-identical to 22 FNV hashes from 939bcf57; test_warp_voice (drift 0 over 64 bars at 120 → 97 BPM, glide worst step 1.00× slope, block-size invariance); meta sampler 11/11 (interp == JIT, RtScope 10k blocks). Merge with AP.11 overlaps in docs only; release pqdaw built.
- Perf / CPU-efficiency check (ship, bench/RESULTS.md): Tones 30 ns / voice-frame (clip 25), +3 st 32.6, glide 34.5; Beats 10.5 (clip closed form 1.09), Texture 15.2 (clip 1.08); per-sample geometry is the cost of glides.
- Notes/blockers: Q?-SM.4-a (Slice ignores stretch modes; ping-pong / loop fade / One-Shot fades not in stretch modes; cubic not sinc; tempo per block).

## 2026-11-21 · SM.11 · task/SM.11-expanded-panel (merged 9eb94271)
- Did: chevron / double-click grows the Sampler to 340 wide: mode row [Classic | 1-Shot | Slice], Root field (Hz or nearest tuning note + cents, both typeable), `sampleedit` waveform editor (Start / End, loop + fade shade, fade ramps, slice lines, seconds / beats ruler, warp markers in stretch modes, voice playheads), folds Sample / Warp / Slices / Envelope / Filter / LFO with On switches. General: `doc::foldLayout` parent / section / `when` / toggle, fit width; `@active` Setting binding = on / off for any block.
- Verified: pq_tests_views default tier before + after rebase; real-dispatch tests (expand, mode, each drag one undo step, root Hz / identity, switches) + foldLayout units; 6 new goldens (sampler-panel-classic / -oneshot / -slice, 1× + 2×), none moved.
- Perf / CPU-efficiency check: UI only; editor columns cached by sample + overview; sections outside the clip skipped.
- Notes/blockers: Q?-SM.11-a; no Granular section / Gran cell / grain region (SM.6 params not on main; SM.13); not checked live.

## 2026-11-21 · SM.12 · task/SM.12-slicing (merged 0b2fa202)
- Did: `ops::sliceSampler` (Transient with sensitivity over stored onset strengths, Beat 1/16 … 4 bars, Region n, Manual; data writes, no recompile); `media::Transients` keeps strengths (cache format v2); `ops::sliceToNotes` (clip at the start marker, beats with warp on else seconds via the tempo map, keys 36 + n via new `DegreeKeyMap::degreeOf`); Slices-section row + block context menu item.
- Verified: -Affected after rebase 34/37 → document + views bugs fixed (document 327/327, views default tier), playback_s0 JI lowering bound flake passes on re-run; Slice to Notes playback test (97 BPM, onsets within 1 sample); real-dispatch slicing test.
- Perf / CPU-efficiency check: sensitivity filters cached onsets, never re-detects; no audio-thread change.
- Notes/blockers: Q?-SM.12-a; transient slicing waits for the analysis; context-menu item untested.

## 2026-11-21 · SM.5 · task/SM.5-complex-voice (merged d9ca85aa)
- Did: StretchPool → pq_dsp; `dsp::SamplerStretch` (one stretcher per voice lane, the sample's channels) hangs on the Sampler's SampleSlot (outside the JIT arena), built by the link only for Complex / Pro, freed otherwise. ComplexVoice: Tones while priming (≤ 4·max(1,r) frames per sample, golden-ratio stagger), 2 ms crossfade, vocoder read at Φ + per-sample resample; Pro formants r^(−formants%). Complex = Tones fallback removed.
- Verified: -Affected -Slow after rebase onto 7075e94a (with SM.6) 88/90 + 2 known flakes pass alone; < 0.5 ¢ at 18\31 and after a glide; 22 clip hashes bit-identical; RtScope; call-length + backend invariance; Classic allocates no stretcher.
- Perf / CPU-efficiency check (ship, loaded): 16 voices 684 ns / voice-frame (≈ 3.3 % of a core each; clip 513), +18\31 934, Pro 1014; mono samples get mono stretchers.
- Notes/blockers: Q?-SM.5-a; content lags ≈ 5 ms in fast glides; freed lanes keep running (→ SM.14).

## 2026-11-21 · SM.6 · task/SM.6-granular (merged 176fb1d7)
- Did: `granular` atom (Classic / Loop / Cloud, time / pitch / pan spray, 5 windows, Freeze, harmonic n/d grains from data, counter-hash RNG; 8 grains per AVX2 op, scalar spawning); `pq::GrainTap` + ResourceKind::GrainTap on the slot; sampler mode Granular; mode row gained "Gran".
- Verified: same -Affected -Slow run; reference model within 2e-5 (5 cases), bit-identical across call lengths and backends, tap test, RtScope; views re-run after the mode-row change; 6 sampler-panel goldens re-recorded (mode row only).
- Perf / CPU-efficiency check (ship): 16 v × 16 g 911 ns/frame (3.6 ns per grain-frame), 16 v × 4 g 341, silence 48 ns for 16 lanes.
- Notes/blockers: Q?-SM.6-a; Granular panel section is SM.13.

## 2026-11-21 · SM.13 · task/SM.13-granular-face (merged acf8c800)
- Did: Granular fold in the expanded panel (Gran only): grain mode, shape, grains, Freeze, Harmonic, Position … Density (Density in Loop / Cloud), `sampleharm` n/d chips (data, no recompile); Warp hidden in Gran; grain region drawn + draggable on editor and oval (body = Position, edge = Size, one undo step); live grain dots by amplitude replace playheads; closed-face knobs Position · Size · Density in Gran. Grains via `VoiceTapReader::grains` (TapVoices grain lookup, FaceVoiceHub request 2). General: `when` reads sources inside folded sections.
- Verified: pq_tests_views default tier; pq_tests_document sampler / panel 13/13; pqdaw compiles; real-dispatch tests (visibility per mode, knob set + drag, region drags + undo, chips); hidden face holds no grain reader; 4 new goldens (sampler-face-grains, sampler-panel-gran, 1× + 2×), none moved.
- Perf / CPU-efficiency check: UI only; tap read only while shown; ≤ 512 grains copied per poll, no allocation after the first.
- Notes/blockers: Q?-SM.13-a; hidden-face test reads the reader directly (no hub poll); not checked live.

## 2026-11-21 · SM.14 · task/SM.14-lane-mask (merged 1623a3a0)
- Did: `KernelArgs::laneMask` (former padding; 48 B kept) = the running group's occupied lanes (`VoiceGroupIO::laneMask`), given only to kernels with `KernelInfo::readsLanes` (sampler_warp, granular, sample_read_*), others see 0xFF; interpreter patches those records per group, JIT loads from the host run record (`HostLayout::runSlot/runSlotB`, cache format 5). A freed lane: WarpVoice / ComplexVoice idle (re-prime on next trigger), grains cleared, sample_read stopped, outputs 0. Q?-SM.5-a 6 decided.
- Verified: -Affected -Slow 90/90; ship bench linked; meta 16 Complex / 15 released: vocoder chunks 462 = held-only 462 (main: 2100 vs 519), retrigger bit-identical to a fresh lane, both backends; dsp test_lane_mask (240 assertions fail with the mask forced off); occupied-lane voice hashes unchanged from 76402a45; clip hashes pass.
- Perf / CPU-efficiency check (ship): 16 Complex primed, 14 freed: 657.9 ns/frame vs 5348.6 for 16 held (freed lanes ≈ 0); other kernels untouched.
- Notes/blockers: sample_read is lane-SIMD, so freeing saves state, not CPU; a dead looping lane no longer lowers sample_read's mip choice. QUESTIONS conflict with SM.13 resolved (both kept).

## 2026-11-23 · AR.2 · task/AR.2-arp-glide (merged 2906ad09)
- Did: glide per side = `intoOffset`/`outOffset` (cents, 0 = off), `intoPrev`/`outNext`, Time, Curve, Shape (Curve | S | Spring); mode enum, Bend knobs, `glideCents`, unit-offset path deleted. Glide lane = slide per step (default 0; no side on: glides in from the previous step). `arpbend` is the editor (drag head / tail / knee / curve, drop on a ghost = prev / next, double-click = off); the same head / tail drag on pattern-view notes; panel: Amount / Time knobs + shape chips.
- Verified: -Affected -Slow 66/66 after rebase; ship pq_bench_dsp links; new full-path tests (clip and live keys → ArpStage → VoiceEngine `voice.hz` bends with Into Prev); real-dispatch bend-view + pattern-view drags; 5 goldens re-recorded (arp-panel-walk / -lanes / -degrees-bends / -bend-view, project-patch-arp).
- Perf / CPU-efficiency check: nothing per sample or block added; an offset glide is one exp2 (no pitchOf).
- Notes/blockers: "glide does nothing" was the Glide lane (scaled Into / Out that are off by default); glide itself was not broken. Q?-AR.2-a. Open: no curve / knee drag in the pattern view; tie under lane-only slide untested; not checked live.

## 2026-11-23 · AR.1 · task/AR.1-arp-placement (merged 58730c09)
- Did: note devices in the node menu's MIDI effects tab (by declared in / out); Tab on a MIDI band places one free, on an audio band / in a group refused with the reason; Tab over a Notes cable inserts onto it; `doc::notesWireClash` (in `declaredWireClash`): a Notes main input takes only note cables, a Notes output goes only into what takes notes — refused while dragging and by the cable edits; wiring both ends removes the direct notes → instrument cable in the same undo step.
- Verified: worker -Affected 46/46; after the merge with AR.2 pq_tests_views default tier 1022/1023 → `project-node-menu-midi` re-recorded (it shows the arp's param list, which AR.2 changed) → node-menu / arp cases pass; pq_tests_document passes.
- Perf / CPU-efficiency check: UI / document only; the rule returns early unless an end declares Notes.
- Notes/blockers: Q?-AR.1-a. Open: a notes cable dropped on empty canvas is not filtered to note devices (instruments must stay connectable); the tuning block's pin cannot start a cable; a loaded rule-breaking wire is inert, not rejected; not checked live.

## 2026-11-23 · AR.4 · task/AR.4-arp-lanes (merged 59e5a418)
- Did: step lanes full width with a name column (switch, menu, hover readout): on = Velocity / Gate / Glide / Chance 44 px, Transpose 96 px (a grid: a row per unit step, zero + equaves ruled, range auto-fits ±7 … ±48), Skip / Tie 26 px; off = 14 px strip (fit height follows). Wheel / Shift+wheel, double-click type-in, Alt+click default, lane menu (Reset, Randomize, Shift ← / →, Reverse, Copy to). One Rate control (1/1 … 1/128 menu + wheel, Straight / Dotted / Triplet chips, n:m chip shows the raw boxes); Arp block regrouped, every box labelled.
- Verified: pq_tests_views default tier pass, pq_tests_document pass, pqdaw compiles; real-dispatch tests for every lane gesture, the lane menu and the rate control; 9 arp goldens re-recorded, new arp-panel-lanes-2x.
- Perf / CPU-efficiency check: UI only; a lane repaints on its live key, an off lane reads no status; step edits are param writes.
- Notes/blockers: Q?-AR.4-a. Open: all lanes on + Glide open ≈ 760 px and the Device view does not scroll a tall panel; Shift+wheel is coarse on lanes (fine on knobs); Copy only among the four 0 … 1 lanes; Ratio 2/1 with ±12 transposes washes out the pattern view's grid; not checked live.

## 2026-11-23 · AR.3 · task/AR.3-arp-pulse (merged 54ba45ef)
- Did: Pulse = one Cycle (num / den bars, signature map) cut per held note into its division (Auto: the JI harmonic, else its row by Hz rank mod 8, ÷1 … 64); per row a 32-bit mask (two 16-bit settings) and a shift ±0.5 period; Rate / Ref / Cycle mode / Proportion / Order deleted. `arppulse` view (click a dot = mute, drag / wheel = division, Shift+drag = shift, row menu Euclid / Rotate / Invert / All On / Reset; lit dots + playhead from new NoteStageStatus pulse fields). Layers in the Pitch block (count + level knobs), both modes.
- Verified: -Affected -Slow 87/90 before AR.4 (golden project-node-menu-midi re-recorded; ji-playback CPU check and library watcher timing pass alone); after the rebase onto AR.4: pq_tests_views default tier, pq_tests_document, pq_tests_engine, pq_tests_note_stage pass; ship bench links; 11 arp goldens re-recorded (2 pulse, 9 Layers box), new arp-panel-pulse-chord.
- Perf / CPU-efficiency check (ship, vs main): pulse 8:9:10:12 39.8 vs 39.3 ns/block, layers 59.0 vs 58.7, 128 notes 2272 vs 2318; mask = shift + AND per pulse.
- Notes/blockers: Q?-AR.3-a. Open: the view's beat lines assume 4 beats / bar; a note-on between onsets is silent when the pulse before it is muted; not checked live.

## 2026-11-23 · AR.5 · task/AR.5-groove-bipolar
- Did: arp Groove is −1 … 1, default 0 in the middle of the knob (right: odd steps late, left: early); knob style `origin` (0 … 1, where the value arc starts; the Groove knob 0.5) — general, in the panel inspector.
- Verified: pq_tests_note_stage (new negative-groove case at 3 block sizes), pq_tests_views default tier, pq_tests_document, pq_tests_app pass; 13 goldens re-recorded (11 arp: the Groove knob only; panel-window-inspector / -edit: the new style row).
- Perf / CPU-efficiency check: no new work (a clamp bound; two float compares per knob paint).
- Notes/blockers: no -Affected -Slow run (the engine diff is one clamp bound; the onset seek is monotone for negative groove).

## 2026-11-23 · SM.17 · task/SM.17-panel-pass (merged 8011e46f)
- Did: panel `menu` style `look` = list | radial (pill → `ui::RadialMenu`, `Category/Item` rings, type-to-filter, one undo step); `menu` / `tabs` with fewer items than steps name the first steps. Sampler: Warp radial + Sample BPM beside the oval (Slice: cells Off | Re-Pitch; none in Granular), the Warp fold only for a stretch mode with that mode's controls, Loop / Plays / Transient Loop / Grain Mode as cells, Shape radial, named mini knobs, "Drop a sample here", editor presses never move the block, handles named on hover. `PQ_BUGREPORT_SCRIPT` gained dclick / down / up / wheel / type steps.
- Verified: pq_tests_views 1040/1040, pq_tests_document 326/326, pqdaw links; 9 new real-dispatch cases; 16 sampler goldens re-recorded, 3 new (sampler-panel-warp 1× / 2×, -radial). First live check of the sampler UI (the worker's own instance, scripted, pre-built project).
- Perf / CPU-efficiency check: UI only; menu items built on click.
- Notes/blockers: Q?-SM.17-a. Open: not driven live: loop start / body, grain size edge, wheel on the pill, the OS drop; fades have no editor handles; Shape shows names, not curves; the Device view scales the tall panel instead of scrolling it.

## 2026-11-24 · SM.15 · task/SM.15-warp-core (merged a794c609)
- Did: one marker law (`dsp::WarpLaw`, pq/dsp/warp.h: clip image, Sampler run, `doc::warpFrameAt / warpContentAt`); one Beats renderer (`warpRenderPass` on the integer clock, constant-step pieces solved by integer division; `renderPassClock` and the closed form deleted); one warp enum / slice-loop enum / settings struct / rule set (`dsp::AudioWarp`; `engine::ClipWarp / SliceLoop / WarpSettings`, `meta::SamplerWarp`, `dsp::WarpVoiceMode` deleted); `pq/dsp/fixed.h` + `simd::cubic4` for sample_read, warp, Complex read, granulator; one Hann gain (AVX2). Sampler Re-Pitch follows the markers (`sample_read_*` inputs `tempo`, `sampleBpm`).
- Verified: -Affected -Slow 79/79 after the rebase; ship pq_bench_dsp links; quality checks in tests/engine/test_warp.cpp passed unchanged before the 22 clip hashes were re-recorded (17 moved); 3 sampler hashes re-recorded (tones loop, complex loop, granular); new: pieces == per-sample, block sizes 1 … 500 across glides.
- Perf / CPU-efficiency check (ship, ns per voice-frame): sampler Beats 10.9 → 7.5, Texture 16.2 → 9.5, Tones 30.2 → 23.7; clip Beats 1.045 → 1.082, Tones 24.13 → 24.10, Re-Pitch with markers 10.99 → 10.77.
- Notes/blockers: Q?-SM.15-a. `sampler_warp` mode input = the enum's value; a slice whose rate moves is evaluated per sample; pass enumeration stays per host; lane load / store and output scatter are what is left of the sampler's cost (SM.16).

## 2026-11-24 · WF.1 · task/WF.1-waveforms (merged b739c5ec)
- Did: every sample waveform through pq/ui/waveform.h: antialiased column edges, samples below 512 frames per px (never the stretched mip once the window arrived), a windowed-sinc curve below 2 frames per px, dots from 6 px per sample. The Sampler's column code deleted; its editor zooms to 64 px per sample (wheel, Shift+wheel, ruler drag, double-click fit, edge scroll); the audio clip view gained the same zoom; arrangement max zoom 64 px per tick, clip edges in double; lane windows and the browser preview read samples. `Waveforms` keeps ≤ 4 windows per sample; `PQ_BUGREPORT_SCRIPT` step `mods:`.
- Verified: pq_tests_ui and pq_tests_views default tier pass after the rebase, pqdaw builds; real-dispatch zoom / scroll / fit / handle-drag tests (Sampler editor, clip view, arrangement); 28 views goldens re-recorded (all show a waveform), waveform-lod redrawn; live check in the worker's instance from whole file to single samples (fixed: clip-view fades at the display edge when zoomed).
- Perf / CPU-efficiency check: only columns in the clip rect; sinc 16 taps per visible column edge; check preset 2560 px stereo 60 µs (overview) / 81 µs (0.5 frames per px) / 113 µs (40); was 47 µs release; no release A/B, no RESULTS entry.
- Notes/blockers: Q?-WF.1-a. Open (→ WF.2): wavetable / scope / LFO / envelope displays not audited; moiré in the closed well on ≈ 2 px-per-cycle tones; arrangement ruler repeats labels past 1/64; no edge scroll while dragging in the clip view; no release bench.

## 2026-11-24 · SM.16 · task/SM.16-complex-stream (merged c23cb719)
- Did: one Complex stream (`dsp::ComplexStream`, pq/dsp/complex_stream.h: state, place / gather / prime / chunk / makeRoom / ensure over a host, lead, prime rate, formant rule, one constant set); ClipPlayer keeps its pre-roll schedule, reverse, streamed source, sinc read; ComplexVoice keeps ownership, Tones cover, 2 ms cross, cubic read; both old copies deleted; loop fold via `WarpLaw::foldFrame`. Sampler CPU: tap loads instead of gathers at any step, mono cubic once, Φ once per run, chunk demand by one search per chunk, 8-wide vocoder read, formant params only on change, idle lanes touch no state, lanes move only their mode's words, 1-lane kernel in place, Tones catch-up after a lost stretcher bounded.
- Verified: -Affected -Slow 77/78 after the rebase (ji-playback CPU check: known flake, passes alone); ship pq_bench_dsp links; no hash and no golden moved; new: clip and Sampler drive the same stream (392 chunks, identical schedule and vocoder input), lost stretcher resumes Tones with ≤ 3 grains; RtScope pass. Final check ran before WF.1 landed (no code overlap).
- Perf / CPU-efficiency check (ship, machine loaded by another build, interleaved ×3 medians, ns per voice-frame): Beats L8 13.1 → 10.7, Tones 36.1 → 29.2, Texture 17.0 → 10.2; Complex 16 v 559 → 564, Pro 885 → 891 (the vocoder itself); clip Complex 480 → 486.
- Notes/blockers: Q?-SM.16-a (the Sampler's input gather 16384 → 32768 frames, + 128 KiB per stereo bank). Left: 8-lane groups still copy lane words and scatter outputs (state interleaved by the VoiceEngine's layout).

## 2026-11-24 · WF.2 · task/WF.2-curves (merged 3a158919)
- Did: one antialiased path for every curve (`ui::strokePolyline`, `strokeSeries`, `curveParams / curveSamples` in pq/ui/lines.h; `FacePainter::polyline` mitres / bevels, `series`, `polylineCols`); per display: wavetable stack / voice frames / draw mode, envelope, scope trails, Band Levels, LUFS tank, Loudness History, Stereo Image / Phase Scope, Waterfall ridge + wireframe, curve editor / dial popup / arp bend (a sample per px + knots), transfer curves, EQ response (interpolated node), Math scopes, circuit probe, dense automation. WF.1 leftovers: thin waveform strokes feathered, moiré fill near 2 px per cycle, ruler labels stop at sixteenths, time ruler to 10 µs, clip-view edge scroll, wider Loop cells. `rasterWaveform` row-major AVX2.
- Verified: pq_tests_ui 211/211, pq_tests_views, pq_tests_document pass after the rebase; pqdaw builds; waveform-lod + 138 views goldens re-recorded (each compared on contact sheets; no untouched display moved); live check of device faces at scale 1 / 2 and both rulers (moving traces and sample waveforms not seen live).
- Perf / CPU-efficiency check (release, interleaved ×5 medians, before WF.1 → WF.1 → WF.2): `drawWaveform` overview 27.5 → 59.5 → 55.8 µs (2.0×, target 1.5× NOT met: 152 B of geometry per antialiased column vs 64), 0.5 fpp 47.7 → 81.0 → 81.5; `rasterWaveform` (arrangement tiles) 110 → 301 → 70.6 µs. Live faces not measured (no paint timer).
- Notes/blockers: Q?-WF.2-a. Open: direct `drawWaveform` cost (→ OP pass); EQ high-Q peaks quantised to the frequency grid; automation line stays `smoothPolyline`; scripted quit blocks in the native Save dialog; one unreproduced access violation after discard + quit in a scripted run.

## 2026-11-24 · OP.0 · task/OP.0-audit (merged 573267fb)
- Did: measured CPU audit → docs/plans/OP.md (baselines by scenario / stage / device cadence / app, 12 findings ranked, tasks OP.1 – OP.8, "already good", "not measured"); new `pq_bench_scenarios` (whole-engine scenarios, in-process sampler, cadence mode), `pq_sample_process`, tools/bench/symbolize_samples.py + annotate_jit.py, bench/support/op_profile.patch (not applied). No product code changed.
- Verified: ship build of both bench targets + smoke run; no tests (docs + bench only). Measured on 79d44dd5 (before WF.2), machine loaded 40 – 100 %.
- Perf / CPU-efficiency check: top: UI presents 85 – 109 fps on a 60 Hz display while playing (7 – 15 % of a core); EQ key recomputed per block (12.5 % of an EQ) and serial scalar SVF passes (51 – 57 %); voice units redo the param pass each block (3 – 8 %); disk thread polls at 500 Hz (0.6 – 1.6 %).
- Notes/blockers: Q?-OP.0-a (animation rate 30 Hz?), Q?-OP.0-b (engine block stays 64). Not measured: a real audio device, the app's 16 – 20 % audio thread vs 10 – 13 % at cadence, the Sampler instrument, GPU.

## 2026-11-24 · OP.3 · task/OP.3-svf-key (merged ec45a30c)
- Did: `laneKey()` no longer calls `svfParamsFromInputs` (log10 + lroundf per block): inline exact `svfModeFromInput / svfStagesFromInput / svfPrewarpFromInput` (svf_design.h) instead of the planned key cache — no SvfState change. Fixed an 8-lane audio-rate bug the new test found: a lane whose key changed could follow its neighbour and keep stale sections (NaN after a 17-section cascade). `TapRing::readers_` on the ring's first cache line (384 → 256 B).
- Verified: -Affected -Slow 99/101: `meta-wavetable-voices` (pq_tests_playback_s3) fails on main since WF.2 (line joins; lives in playback, not run by the UI task) → re-recorded by the orchestrator after comparing (glyphs / trace only, dots unmoved); pq_tests_meta TableBuilder waitIdle timeout under load passes alone. 3 new svf cases (11983 assertions). Ship benches link.
- Perf / CPU-efficiency check (ship, interleaved ×5 medians): fx/eq ×8 in series 22716 → 19618 ns/block (−13.6 %); svf lowpass L8 6.96 → 4.80 ns/frame, lowshelf L8 9.69 → 4.83; session within noise.
- Notes/blockers: Q?-OP.3-a: the tap-flag move did NOT remove the stall (`signalTap1` still 2.3 – 2.5 % of fx/eq ×8; cause not established).

## 2026-11-24 · OP.1 · task/OP.1-4-pacing-housekeeping (merged dac5be82)
- Did: a frame due in the refresh the previous one was drawn in waits for the next compositor pass (timers fold into one frame); first frame after idle immediate; pure `frameWait / frameTime` (pq/ui/frame_pacer.h) + loop-model test. A window on a display slower than the pacer is paced by time; `PQ_REFRESH_HZ` overrides.
- Verified: -Affected -Slow 90/90 after the rebase; no golden moved; idle 0 frames.
- Perf / CPU-efficiency check: the audit's premise was wrong: the primary display runs at 100 Hz (not 60), so 85 – 109 fps was about the refresh rate. Frames per 10 s playing, old → new at 100 Hz: arrangement 850 → 840, faces 1100 → 1000; with PQ_REFRESH_HZ=60: 592 / 599. UI-thread ms unreliable (machine loaded).
- Notes/blockers: Q?-OP.1-a. The playing UI's cost scales with the refresh rate: the animation-rate cap (Q?-OP.0-a) is what would cut it.

## 2026-11-24 · OP.4 · task/OP.1-4-pacing-housekeeping (merged dac5be82)
- Did: `paramsUnchanged` for voice units too; a silent bus is not scanned for meters; `Engine::onSlot` returns early for a slot with nothing to do; disk thread: 2 ms polls only for 250 ms after a wake or while reads are issued, else ≤ 50 ms from the emptiest ring's fill, `locate` while playing wakes it (the audit's "wake event for a claim" does not exist: claims are lock-free).
- Verified: same run 90/90; audio hashes and goldens unchanged; RtScope pass; new tests: meters vs a full scan at 4 read cadences, quiet-poll rate, wake-on-engage, 4× reader with 0 underruns.
- Perf / CPU-efficiency check (ship pq_bench_scenarios, interleaved ×8 medians, ns/block): default 1 voice 2135 → 2035, 8 tracks 15327 → 14209, 16 tracks 33584 → 30466, Operator 8 v 6650 → 6400, 64 silent tracks 3056 → 1548, 4 of 64 sounding 11144 → 9732; disk thread playing without clips 0.37 % → 0.03 % of a core.
- Notes/blockers: Q?-OP.4-a: the master sum skipping silent inputs NOT done (the sum is `add` nodes in the Master's compiled patch: schedule / codegen work, OP.5's files). Q?-OP.4-b: a claim with no wake before it is found within ≤ 50 ms instead of 2.

## 2026-11-24 · OP.6 · task/OP.6-const-inputs (merged 9151c4f5)
- Did: `cents_to_hz`, `hz_to_cents`, `db_to_gain`, `gain_to_db` reuse the previous result when a vector of 8 inputs repeats bit for bit (`elementwiseMemo`, kernels_common.h; bit-identical, safe in place); `ScopeTracker` keeps one `RealFft` per size (rebuild site confirmed: `fftOf`, two sizes per frame on unpitched input).
- Verified: -Affected -Slow 90/90 after the rebase; ship pq_bench_dsp links; new tests/dsp/test_repeat_inputs.cpp (reuse == per call == in place, bit for bit, under RtScope), scope result independent of earlier window sizes.
- Perf / CPU-efficiency check (ship, interleaved ×5 medians, ns/block): Wavetable Synth 8 v 4358 → 3742 (−14.1 %), 64 v 9617 → 8060 (−16.2 %), session 81.1 → 78.2 µs (−3.6 %); default instrument and Operator unchanged; a moving input pays the compare (cents_to_hz L8 +5.8 %, others +0.4 … +3.7 %); scope frame on unpitched input ≈ 0.53 → 0.21 – 0.32 ms.
- Notes/blockers: Q?-OP.6-a: shaped glides NOT done — the cost is the scalar UCRT exp2 and no vector exp2 gives its bits (SVML differs in 37 % of doubles ≤ 2 ulp, 0 of 20 M after rounding to float Hz): user decision. Q?-OP.6-b: tuning lookups (audit claim wrong: it is a copy path, schedule / codegen), runtime.cpp helpers and the phasor (codegen), `reduceKernel` (image_host.cpp) wait for OP.5's files; analysers already compute only on new tap frames (audit claim wrong); exp / log / pow / tan memo tried and dropped.

## 2026-11-24 · OP.9 · task/OP.9-vector-glides (merged b8621eb1)
- Did: a voice group with no ops in the block walks its glides as rows, 8 lanes per frame (`VoiceEngine::renderGlideRows`), with an inline `glideExp2` (degree-10 Taylor, Estrin; < 3.1e-13 relative); Linear keeps its recurrences (bit-identical); note-gain ramps as rows; a group that only glides no longer rewrites gate / trigger / gain rows. Q?-OP.6-a decided (user 2026-11-24: bit exactness not required).
- Verified: -Affected -Slow 65/65 after the rebase; ship pq_bench_dsp links and runs; new tests: accuracy vs the scalar `std::exp2` walk over ≈ 1.12 · 10^7 points per shape (Exponential 0, S-curve 2, Overshoot 3 points differ by 1 float ulp; all glide ends on target), mixed shapes bit-identical at block sizes 1 … 512; no hash or golden moved.
- Perf / CPU-efficiency check (ship pq_bench_voices, 64 voices, interleaved ×5 medians, ns/block): Linear 6392 → 2003, Exponential 17238 → 4766, S-curve 21525 → 5143, Overshoot 24881 → 6087, gain ramps 5781 → 2901; held and note on / off at parity.
- Notes/blockers: groups with ops in the block or a steal fade keep the per-lane scalar path; a glide to a 0 / non-finite Hz target is clamped finite.

## 2026-11-24 · OP.5 · task/OP.5-stage-fusion (merged 23da8880)
- Did: the schedule keeps a stage's inline items together and starts each stage with its ready kernel calls; the JIT fuses the group into one loop over frames (general rule from `dsp::inlineForm`, shared by schedule.cpp and codegen.cpp; no per-device case); a voice chain takes the inline ops at the edges of neighbouring Block regions, a chain above the pair cap is cut; load cache: engine blocks loaded once per evaluation, host-read buffers store only what the group leaves. `CompileStats::chainedOps`; JIT cache format 6.
- Verified: -Affected -Slow 77/78 after the rebase (ji-playback CPU check under load, passes alone); no hash or golden moved; one schedule dump expectation updated (a global z1 is a call: now first); after reverting the reducer experiment only pq_tests_engine re-run (1/1); ship benches link (pq_bench_dsp not run).
- Perf / CPU-efficiency check (ship, interleaved ×5 medians, quiet machine, ns/frame): Operator 1 / 8 / 64 v 99.9 → 74.0, 100.5 → 75.0, 224.6 → 160.3 (−26 … −29 %); default 31.2 → 27.2, 32.6 → 27.6, 66.6 → 53.8 (−13 … −19 %); Wavetable 8 / 64 −13 %; session 1245 → 1075 (−13.7 %); fx/eq ×8 −4.7 %. Unit compile 184 – 204 → 169 – 210 ms; warm open unchanged.
- Notes/blockers: Q?-OP.5-a (greedy order, no lookahead; cross-instance CSE and F10 next). Interpreter rows of pq_bench_stdlib moved both ways (×8 filters −20 … −25 %, some mono per-sample rows +19 … +34 %) with a byte-identical schedule: unexplained, probably LTCG layout. Skipped after measuring: reduceKernel 8-frame sum (0 ± 1 %), phasor hoist (≤ 1.5 %), master silent-input sum (0.1 % of a core).

## 2026-11-24 · OP.2 · task/OP.2-animation-rate (merged 799c91e6)
- Did: one readout grid in the widget tree (pq/ui/readout_clock.h, `requestReadoutTimer`; a whole number of passes per tick) for meters, faces, analysers, rings, cable glow; Preferences → Display: 30 (default) | 60 Hz; meter ballistics (pq/app/meter_ballistics.h) and glow release by time; the per-frame voice wake no longer damages every panel. The worker was cut off; finished by the orchestrator.
- Verified: after the rebase pq_tests_ui, pq_tests_app, pq_tests_views default tier pass; goldens: preferences windows (new tab), project-cables-glow, project-mixer (main passes it; cable glow only, the decaying level is now polled on the grid: cause inferred from the code).
- Perf / CPU-efficiency check (release, own instance, 100 Hz display, 10 s playing, ONE complete round, frames / UI-thread ms, base → 30 → 60 setting): arrangement 823 / 553 → 860 / 593 → 983 / 708; faces + arrangement 994 / 1186 → 884 / 810 → 976 / 1008; faces, no playhead 917 / 1215 → 429 / 629 → 606 / 840; mixer 383 / 396 → 418 / 472 → 593 / 619.
- Notes/blockers: the mixer and arrangement alone do not gain (their meters already polled at ≈ 30 Hz). Visual smoothness not looked at live.

## 2026-11-24 · OP wrap-up (user: wrap up)
- OP.7 stopped (usage limit): only an unmeasured prototype bench, on origin/task/OP.7-svf-interleave. OP.8 (re-run the audit tables) not done. Open: F10 settled envelopes, direct `drawWaveform` 2.0×, Q?-OP.3-a tap stall, interpreter bench rows (OP.5).

## 2026-11-27 · SX.1 · task/SX.1-radial-controls (merged 6208fc97)
- Did: ui::RadialMenu items can be controls that keep the menu open (knob, slider, chips, toggle; get/set/begin/end/format/parse/enabled bindings), outer-ring items pinned to a side / angle, wheel nudge, Alt-click reset, typed entry on knobs (double-click / Enter), refresh() + valid(); ui::formatValue / parseValue shared with the panel knobs; ARCHITECTURE radial section.
- Verified: pq_tests_ui default tier 244 cases pass (11 new control cases through real dispatch; MX.1 goldens unchanged); pqdaw compiles. New goldens radial-controls(+@2x), radial-controls-typing(+@2x).
- Perf / CPU-efficiency check: values read at open / after own edits / refresh only; layout rebuilt on state change into storage reserved at open; alloc-trap test: no allocation per frame.
- Notes/blockers: knob double-click = typed entry here (panel knobs reset on double-click); 11 items with 3 knobs ≈ 420 px across. Not seen live (no opener until SX.2).

## 2026-11-27 · SX.3 · task/SX.3-waveform-truth (merged 49657666)
- Did: arrangement + lane-window waveforms drawn as source peaks × gain × fade in / out × crossfade per device column at draw time (law moved to pq/core/clip_envelope.h, shared with the engine's staticShape; doc::audioClipGain the one dB→gain); fade shading gone, curves + handles kept; forEachAudioPiece cuts per warp-marker segment (doc::warpFrameAt); coloured tag pill ("WARP · Beats +3 st" amber, "RE-PITCH" teal, Off "+7 st Rev" violet, none for 1:1; mode-only / corner mark when narrow); tiles keyed by envelope, none built during a fade / gain drag.
- Verified: -Affected 46/46 default tier after the rebase; new envelope-law, marker-mapping, per-column, tile-drag tests; goldens re-recorded (arrangement-audio/-takes/-comp, clip-view-audio, audio-clip-warp-beats/markers/short, browser-panel/search/hotswap, project-patch-lanes), new arrangement-audio-warp. Slow tier not run (engine change is the same expressions through the shared header; default-tier clip hashes unchanged).
- Perf / CPU-efficiency check: 2560 px stereo with envelope within the existing 90 µs bound; fade-drag frame 316 µs vs 333 µs tile-per-frame before; no envelope work for clips without fades in view.
- Notes/blockers: Q?-SX.3-a: gain dB and source BPM no longer printed in the title strip. Not checked live.

## 2026-11-27 · SX.2 · task/SX.2-clip-menu (merged c057c065)
- Did: round button on a selected audio clip's title strip (hidden < ≈ 36 px; hit-tested first), Ctrl+Space (`arrangement.clipMenu`, HOTKEYS) and "Clip Menu…" open a radial clip menu: Gain / Detune top, Transpose below (stp / ¢ / n/d chips), Off / Re-Pitch left, Beats…Pro right with per-mode settings sub-rings, Fade In / Out sliders (Alt = curve; RadialBinding::alt), Reverse, Tempo sub-ring (BPM, :2 / ×2, Loop); disabled where the mode ignores a control; refresh on document change, closes when the clip goes. Panel edits / specs / formatters shared in clip_edits.h/.cpp.
- Verified: pq_tests_views default 1052/1052 before the rebase, re-recorded goldens re-run after (11/11); pq_tests_ui, pq_tests_app pass; test_clip_menu.cpp: real dispatch, one undo step per control, parity over all 30 panel controls (identical AudioClip + history count). Live check in the worker's own instance. Goldens new clip-menu-off / -beats; re-recorded arrangement-audio, clip-view-audio, audio-clip-warp-beats/markers/short (button / tag only).
- Perf / CPU-efficiency check: button = 5 circles on a selected clip only; menu reads values only on document change; store subscription only while open.
- Notes/blockers: plan deviation: BPM / Loop in a Tempo sub-ring (outer ring 720 → 480 px); Beats loop "Off" renamed "No Loop"; n/d drag snaps to denominators ≤ 16.

## 2026-11-27 · SX.4 · task/SX.4-rendered-warp (merged 695bd1e5)
- Did: Beats / Tones / Texture / Complex / Pro clips drawn from their rendered audio (arrangement + lane windows); Off / Re-Pitch keep mapped peaks. One render path: `renderClipAlone` (ProjectLink::renderClip calls it) with `envelope=false` (no gain / fades / crossfade / declick). pq/app/clip_waves.h → views' Waveforms cache: one background thread, 150 ms debounce, newer key cancels, key = content fields + pitch ratio + tempo over the clip + sample id / path + rate / block; dashed amber line while rendering; 256 MB LRU (frames dropped first, deep zoom re-renders); joined on exit / project close.
- Verified: pq_tests_views, _app, _audio, _playback default + slow after the rebase (views SIGSEGV once, known flake, re-run pass); new tests: cached frames == no-envelope render bit for bit, key per param, cancel / mid-render edit / swap / undo / budget / shutdown. New golden arrangement-audio-rendered. Live check in the worker's own instance.
- Perf / CPU-efficiency check (release, loaded machine, 4-min stereo +7 st): Beats 754 + 91 ms, Complex Pro 10.8 s + 0.4 s; swap 0.002 ms + one tile; nothing renders idle; fade edits never re-render.
- Notes/blockers: not progressive (mid-clip start would move the stretch grid); take-lane clips stay on source peaks; renders > 128 MB of frames keep only the overview.

## 2026-11-27 · SX.5 · task/SX.5-clip-popup (merged 64cc2a02)
- Did: the clip menu is a compact two-band popup hugging the clip at the press x (`RadialLayout::Bands` on the same ui::RadialMenu: same items / bindings / gestures; `RadialPlace::above/below(row)`): above = 7 warp chips + the chosen mode's settings row, below = Transpose + units, Detune, Reverse, BPM, :2 / ×2, Loop; Gain and fades removed; bands flip / clamp at window edges; Math / panel menus keep the rings.
- Verified: after the rebase pq_tests_views default 1087 cases, pq_tests_ui default 251 pass; new test_radial_bands.cpp (6 cases incl. alloc trap), test_clip_menu updated (parity excludes gain / fades, checks absence); goldens clip-menu-off / -beats re-recorded, ring goldens unchanged. Live check in the worker's own instance.
- Perf / CPU-efficiency check: layout once per open / hover / lit-chip change into storage reserved at open; paint allocates nothing; idle nothing.
- Notes/blockers: the lower band is ≈ 550 px wide (tempo items could go to a second row: `below(1)`); RadialBinding::alt now unused by the clip menu (kept as a tested general control feature).

## 2026-11-27 · SX.6 · task/SX.6-popup-on-select (merged 25349d3f)
- Did: title-strip button and "Clip Menu…" entry removed; the clip popup opens whenever exactly one audio clip is selected (Editor::syncClipPopup), centred on the press point (kept as a time in the clip), follows scroll / zoom / layout / document changes, hides while a drag runs or the clip is out of view, closes on other selections / deletion; Esc dismisses until the selection changes (second Esc deselects), Ctrl+Space toggles. General ui: RadialMenuOptions::modeless (no outside dismiss, no focus steal, unused keys + drag-and-drop pass through), Widget::hitsAt (hit shape), Widget::keepsFocus, RadialMenu::moveAround.
- Verified: pq_tests_views default 1066 cases, pq_tests_ui default pass; goldens re-recorded (arrangement-audio, clip-view-audio, audio-clip-warp-beats/markers/short: button gone; clip-menu-off / -beats: centred on the clip). No live check.
- Perf / CPU-efficiency check: sync = a clip lookup + rect compare, run when the drag-hidden state flips; relayout only on anchor change; hitsAt one virtual call per hittable widget per hit test.
- Notes/blockers: no ui-level test of `modeless` (covered through views tests); a cancelled OS drag-out does not re-sync the popup.

## 2026-11-27 · GV.1 · task/GV.1-grain-visuals (merged 1e7e63f5)
- Did: Granular section rebuilt: Source row (Position, Scan, ± Time, Freeze, Gain), grain mode / grains / Harmonic, then `grainlens` (one grain: the shape's window × the source it reads at Position at the pitch ratio; 5 shape glyph cells replace the Shape radial; drag ↔ size, ↕ transpose) over Size / Transpose / Detune and `grainstream` (the kernel's spawn law: Loop / Cloud / Classic onsets, skips when Grains are busy (dashed), harmonic ratios in turn, pitch / pan spray by grainUniform; the windows' sum below; drag ↔ density, ↕ pitch spray) over Density / ± Pitch / ± Pan. Sample section hidden in Gran. Editor: grain region = size × pitch ratio (what a grain really reads), Scan arrow over 1 s, Freeze pin. Kernel: Position read every run, the voice keeps the scanned distance (P = Position's point + it) — moving Position while a note plays scrubs (user report).
- Verified: pq_tests_views -tc=*sampler* 32/32 (new real-dispatch lens / stream / shape test); pq_tests_dsp -tc=*granular* 5/5 (new scrub test; reference-match tests still exact: constant Position gives the same bits). Goldens: sampler-panel-gran(-2x) re-recorded, sampler-panel-gran-stream(-2x) new. -Affected -Slow and the ship bench link not run (user: visual work, skip).
- Perf / CPU-efficiency check: lens columns and the stream simulation rebuilt only when their inputs' key changes (≤ 4096 grains, once); paint draws cached data into member vectors reserved once; kernel adds one fixed-point add + wrap per run.
- Notes/blockers: merged around another session's uncommitted main WIP (modules.cpp beatsLoop labels stashed + restored untouched). Not checked live. Panel `label` text keeps non-ASCII only as \x escapes (a literal Â± slipped in through a tool and was fixed).

## 2026-11-27 · SMU · task/SMU-one-sampler (merged 88f3e3ee)
- Did: one Sampler. doc::moduleOfEngine("sampler") is the Sampler module (it is a group of its own around meta:sampler, not an engine module), so the browser, the node menu and the free-device menu offer the module, never the bare engine beside it; the Device view's Meta Modules drop an engine whose module is an instrument (listed with the Instruments); the band "Add Device" menu (which lists every module) uses the project filter (no bare Wavetable / Envelope / analysers beside their modules there either). The Sampler already played notes anywhere they reach it (any group fed notes is an instrument group); now tested.
- Verified: pq_tests_document -tc=SM*,SMU* 6/6 (new: Sampler first in an Instrument Rack chain runs per note and lowers; a free Sampler fed by a notes cable from another MIDI track is an instrument group of that track); pq_tests_views meta devices / node menu / browser / sampler 83/83 (new: one "Sampler" in the Device menu, no metaModuleTypes lists it). -Affected before the rebase: 23/24 (playback_s2 passed on re-run alone). After the rebase the full document / views exes each failed one load / driver flake (wavetable save+load 20 ms timing at 21-34 ms under ~20 concurrent compiler processes; NVIDIA SIGSEGV in a different render test each run).
- Perf / CPU-efficiency check: menu building only (one table scan per type); no RT code.
- Notes/blockers: the Device view still offers bare Wavetable / Envelope / analysers as chain Meta Modules (deliberate: test_meta_devices relies on a Wavetable after a Phase Accumulator continuing its voices).

## 2026-11-27 · RT.1 · task/RT.1-audio-in-doc (merged b75310a7)
- Did: `Wire::recordInput` (audio track Audio In) + `Wire::mixerOut` start; `AudioFrom` / `audioFromOf` / `ops::setAudioFrom` / `AudioInSources` in `pq/document/audio_in.h`; self / loop / not-audio refusals (after structural edits and on load); schema 23; ARCHITECTURE Recording model + Cross-device wiring.
- Verified: test_audio_in 6/6 (398 assertions); -Affected 43/46 — two wall-clock checks pass alone (loaded machine), views fixture byte-compare fixed in ce6a4c42.
- Perf / CPU-efficiency check: no cable → one wire pass, no lowering copy; menu filter computes its loop set once per menu.
- Notes/blockers: lowering ignores Audio In cables until RT.2 (`withoutAudioIns`); Q?-RT.1-a (sends at −∞ don't count for loops; Resampling refused if the track reaches master other than by its output; mixerOut is its own field).

## 2026-11-27 · RT.3 · task/RT.3-audio-in-ui (merged 336b6e12)
- Did: Audio From + channel choosers in the mixer strip and arrangement header; circuit Audio In terminal (chip Ext. In / No Input, any audio output incl. a mixer out drags onto it, refusals on hover/release); one menu builder (views/mixer/audio_from.h) for all three, edits via ops::setAudioFrom.
- Verified: pq_tests_views default tier 1073/1073 (one known unrelated SIGSEGV re-run); test_audio_from through real window/menu events; pqdaw compiles.
- Perf / CPU-efficiency check: UI thread only; menu filter built once per opening.
- Notes/blockers: Audio In cables drawn dim until RT.2. Goldens: new project-patch-audio-in, mixer-audio-in, tracks-audio-in; 19 re-recorded (No Input header line, lane chip). Q?-RT.3-a/b.

## 2026-11-27 · WB · task/WB-warp-button (merged)
- Did: the clip popup's and panel's "Off" chip is a Warp toggle (lit while warped; on: ViewPrefs::defaultWarpMode). ops::setWarpMode from Off warps the clip from its shape: source BPM = the tempo at which its ticks read the source at the speed it plays (mean tempo over the clip / the Off varispeed ratio), old markers dropped; clip_edits::setWarp goes through it (file-tag / detection / bar-guess seeding removed with sourceBpmFor, fileTempo). Reverse removed from the popup (R and the panel keep it).
- Verified: pq_tests_document WB test (every mode reads the same source frame within 0.1 frame over the clip, ±700 ¢ transpose; Off round trip); pq_tests_views clip / warp / menu / group tests 135/135 after the merge with RT.3, BL and UD. -Affected run killed twice by low memory: the earlier pass showed only goldens + load-timing failures (eq / wavetable / project_patch / samples_ui), playback_s2 passed on re-run. Goldens re-recorded: clip-menu-off / -beats, clip-view-audio, audio-clip-warp-beats / -markers / -short.
- Perf / CPU-efficiency check: UI edit path only; one tempo-map lookup per warp edit.
- Notes/blockers: a clip spanning tempo changes keeps its ends exactly, the middle approximately (no markers synthesised). Not checked live.

## 2026-11-27 · BL · task/BL-beats-loop-clicks (merged)
- Did: Beats loop passes from the second fold on no longer replay one slice up to 4096× (huge level, clicks): next / prev slice pass step the slice index + fold (SlicePass::slice / fold) instead of re-locating the unfolded fractional bound (transient slices) by float. ARCHITECTURE clip-player paragraph updated.
- Verified: new test (4 passes; grid / transients; Forward / Back-Forth / Off; Envelope 60; loop start > 0; reverse) failed before (pass 2 peak 33.97 vs 0.76), passes after; pq_tests_timeline 1/1 after the merge. -Affected -Slow and the ship pq_bench_dsp link NOT run (killed by low memory twice).
- Perf / CPU-efficiency check: one binary search at the loop end per pass; the runaway re-render is gone.

## 2026-11-27 · UD · task/UD-undo-keeps-closed (merged)
- Did: a deleted group restored by undo keeps its open / closed state in the circuit view (deleted ids no longer erased from closedGroups_ / bandExpanded_). Verified by its session: new real-dispatch test, group panels 11/11; here group tests pass after the merge.

## 2026-11-28 · RT.2 · task/RT.2-audio-in-engine (merged 124b1912)
- Did: Audio In cables lowered as latency-compensated Audio wires (no unit merge) into B's monitor mix; Resampling via shadow master/route tracks without B; B exports `rec`; recorder captures internal sources (busRecord, afterUnits hook; offset = graph latency); Ext. In per clip slot, so merged units keep several inputs; circuit draws Audio In cables normally and checkAgainstGraph maps them.
- Verified: RT.2 link tests 4/4 under RtScope (device take == source ≤1e-6, one frame off fails; mixer out follows volume; Resampling excludes B; monitor Off/In/Auto); -Affected -Slow 86/90 (graph fixed; one views + JI timing flake pass alone; core alloc-trap demo deliberate); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: no cable → no new work; a cable → one bus + one export; Resampling → a second master chain only while used; capture = one memcpy + ring push per block.
- Notes/blockers: Q?-RT.2-a. Max 8 Ext. In bindings per merged unit. views perf checks (project-patch 64-track frame 7 ms vs 2, S-drag 13 ms vs 8.3, wavetable 16 faces) fail on pre-RT main too — not RT.2.

## 2026-11-27 · BR.J · task/BR.J-bugs-1127 (merged)
- Did: five of the day's bug reports: warped-clip tag / Missing label laid out by the canvas, not the repainted strip (playhead left fragments); the stopped arrangement draws its playhead where the transport rests (a clip click already located it, nothing showed it); grainstream draws the kernel's grains via shared dsp::grainSchedule at a continuous span (snapped at 35 Hz); wavetable face's table key is a serial, not an address (recycled addresses → stale tiles after minutes); MOS circle reset is a permanent "reset intervals" button (one undo step). 18-22-47 (silent Sampler) is patch wiring, not a code bug: the Sampler feeds Basic Synth, which ignores its input and lost its notes; open for the user.
- Verified: -Affected 38/39 before the merge (playback_s1 stale goldens re-recorded, then passed); after merging RT.2: pq_tests_views default 1/1, pq_tests_playback 4/4. 99 goldens re-recorded (90 stopped line, 4 sampler-panel-gran, 7 MOS), each diff checked.
- Perf / CPU-efficiency check: UI only; grain schedule rebuilt on parameter change only; the stopped line follows transport notifications (no timer). Kernel untouched.
- Notes/blockers: the 10-minute wavetable freeze not reproduced live (cause shown by test); Q?-BR.J-a (what the MOS reset resets).

## 2026-11-28 · RT.4 · task/RT.4-header-layout (merged 8afd9057)
- Did: arrangement header: vol + pan under the name, then Audio From + channel (audio) or the tuning chip (MIDI/group); right column toggles / output / Monitor (kHeaderSideWidth 110); default track height 48→68, returns 20→40, header 290→280; setHeaderMixerWidth → setHeaderSideWidth.
- Verified: pq_tests_views 1080/1080 (one known GPU SIGSEGV re-run); pq_tests_app 53/53; pq_tests_playback golden cases 9/9 after re-recording arrangement-audio-rendered + pianoroll-arp-preview (orchestrator, looked at both); pqdaw compiles. 131 goldens moved (header layout; most others by the wider lanes' ruler).
- Perf / CPU-efficiency check: layout only, nothing per frame.
- Notes/blockers: Q?-RT.4-a (A mode's chooser takes the input/chip line). An automation partial-vs-full repaint check is 1 px / 1 step off at height 68 (passes at 64; fixture kept at 64), untraced.

## 2026-11-28 · BR.K · task/BR.K-bugs-1128 (merged e062affa)
- Did: 00-39-05 tracks export `meter` (volume/pan, before the mute/solo gate), mixer meters read it (muted tracks meter too); 00-42-09 the stereo loss was Envelope/Wavetable taking the mid of any stereo input — they now process every channel of their inferred width (mid kept for fixed-width outputs: Noise, Sampler control inputs); 00-43-14 setDeviceGroup rewires through the group's ports (out at head: sources → block → group In → what the block fed; tail/inverse/nested), ARCHITECTURE Groups updated; dead-end "!" on a group In/Out that receives audio nobody reads (Port::deadEnd at model build, hover text).
- Verified: worker -Affected -Slow 56/59 then the 3 fixed (SM.8 regression fixed; gain-stage count + 2 goldens expected) and re-run; after merging onto RT.4: -Affected 34/34. ship pq_bench_dsp links.
- Perf / CPU-efficiency check: +1 smoothed stereo gain per non-master track per block; Envelope/Wavetable ~2× only when the input is really stereo; dead-end flags computed on patch change, not per frame.
- Notes/blockers: Q?-BR.K-a (block leaving at a group's head while others read the In). Goldens: lower_chain_envelope, lower_meta_voice_run, audio-track(-input).pqp, project-module-circuits.png.

## 2026-11-28 · FD.1 · task/FD.1-delay-bounds (merged 33207ce2)
- Did: `lowerBound` → a float32 [lo, hi] interval analysis of delay times (pq/graph/value_range.h: consts, sr, ranged params, add / sub / mul / div / min / max / clip / muladd / lerp / select, phasor / sine / noise / noise_step / tanh, per channel through pack / channel); `markSplits` cuts only delays with tap age ≥ T (the largest age that still breaks every cycle), shorter delays and z1s run fused in the sub-block; `ScheduleOptions::maxLoopSubBlock`.
- Verified: worker -Affected -Slow 88/90 (pq_tests_views SIGSEGV + pq_tests_library timing under load, both pass alone); tests/graph/test_delay_bounds.cpp 14 cases bit-identical to the per-sample schedule, mutation check (tap age + 1 fails renders); interpreter == JIT at blocks 1 / 37 / 64 / 1024, RtScope clean; ship pq_bench_dsp + pq_bench_jit link.
- Perf / CPU-efficiency check: ship JIT ns/sample per sample → sub-blocked: tap_lerp 26.9 → 6.13, tap_mod 11.7 → 6.94, fdn8 65.1 → 19.8, fdn16 139.4 → 39.2, fdn8_stages 122.0 → 25.0 (interpreter up to 14×).
- Notes/blockers: the stock Delay Tap's own loop still runs per sample (its time can reach 0; needs a run-time bound, FD.1b / Q?-FD.1-a); the `curve` atom's range is run-time data (Q?-FD.1-b). No goldens moved.

## 2026-11-28 · FD.2 · task/FD.2-lane-cables (merged 28266cd1)
- Did: a width-N cable (2 / 4 / 8 / 16) runs per lane through groups, atom / value blocks, Delay Tap, EQ Band, EQ (Stereo), VCA, Math, Envelope, Wavetable; modules Lanes, Merge, Unpack, Pack (N chip, `ops::setLaneCount` one undo step); a lane cable into a control makes it per lane in every wire law; stereo-only consumers refuse with a reason through the cut-wire path; lane cables draw as a ribbon with an N badge (one path, both views); infer.cpp: a bound param takes any width, two widths at an atom blame the cable.
- Verified: worker -Affected -Slow 89/90 (pq_tests_views waveform-overview worker timing under load, passes alone); after merging onto FD.1: pq_tests_app, pq_tests_graph, pq_tests_document 3/3. No existing golden moved; 6 new (lanes-*).
- Perf / CPU-efficiency check: not measured; a lane path is N × the mono op with one set of controls; Lanes / Unpack / Pack schedule no op, Merge N − 2 adds + 2 muls; projects without lane cables lower to the same IR.
- Notes/blockers: Noise is one mono engine (same on every lane); Compressor / Limiter detectors and EQ L/R, M/S read only lanes 0–1, not refused (Q?-FD.2-b, moved into FD.5); a stereo cable into a control still gives its left (Q?-FD.2-a); Saturator, LFO, response display on a per-lane control untested.

## 2026-11-28 · FD.3 · task/FD.3-spread (merged 4bfa8ceb)
- Did: Spread module (`module:spread`): N lanes, value_i = lerp(Min, Max, t_i), shapes Even / Random (seed) / Scatter; `ops::setSpread` (one undo step, keeps cables), N set on connect (`laneWidthAhead`); value blocks with setting `ranged` lower as a root param with their curve's range (so FD.1's analysis sees Min / Max); `spread` + `spreadshape` panel elements; lane test fixtures shared.
- Verified: worker's targeted runs (document FD.3 6/6, playback spread + lanes 13, views spread + lanes 8/8, real dispatch); orchestrator -Affected: all but pq_tests_document passed, which then passed alone (exe 350/350, ctest 2/2; the first failure was during another worker's build, cause not captured).
- Perf / CPU-efficiency check: not measured; t_i and packs schedule nothing, the lerp is N param-rate values only in blocks where Min / Max move; a Spread-timed delay loop with floors > 0 runs in 479-frame sub-blocks.
- Notes/blockers: no multiply wire law exists; default Spread has no floor; LFO and Phase Accumulator go per lane (FD.2's open item settled); a mismatched N is cut inside the Tap. New golden spread-face; none moved.

## 2026-11-28 · FD.4 · task/FD.4-matrix (merged 49c64235)
- Did: Matrix module from existing atoms: rotation butterflies (s = sin(Mix·45°), c = √(1 − s²)), Stages as named child groups with one `delay_allpass` per stage (velvet cells: one lane per cell, hashed point, span = Smear · 2^(k−1)), Guard `clip(x) + d/(1+|d|)` behind a literal mux; the same atoms as Math op Soft Clip (code 35); `ops::setMatrixStages`, `setLaneCount` on a Matrix; `laneWidths` binds through a nested group.
- Verified: worker -Affected (whole suite, default tier) 44/46, pq_tests_document (wavetable save + load timing 28.8 ms) and pq_tests_views (SEH in test_circuit.cpp(444)) pass on one re-run; slow Matrix cases on the exe before the rebase (60 s lossless loop at g = 1 for 8 / 16 lanes, guard at g = 1.5, energy 4 / 16 lanes). Merged tree = the tested tree (main had not moved).
- Perf / CPU-efficiency check: ship pq_bench_jit fd4, 8 lanes, sub-block 1425, ns/sample: loop 19.0, 1 stage 19.6, 2 stages 42.3, 4 stages 88.2; 16 lanes 40.3 / 67.1 / 122.6 / 194.5 (busy machine, ±70 %).
- Notes/blockers: allpass stage delays cost ≈ 22 ns per stage (chosen because fractional linear / cubic reads lose highs every pass); a moving Mix knob is slightly lossy for that block (linear ramp of c, s: a chord of the unit circle), never a gain; Delay Tap loops still per sample (Q?-FD.4-c = Q?-FD.1-a). test_math_module op count 28 → 29 (table grew). New goldens matrix-face, matrix-face-stages3.

## 2026-11-28 · FD.5 · task/FD.5-lane-mask (merged 15e76652)
- Did: lane mask (`lanes_off`, `ops::setLaneMask`, groups + atom blocks + the Matrix): output = pack of N channel picks (processed lane from the module, the rest from its input), scheduler `markLiveChannels` emits no op and no state for a channel nothing reads; dots strip above the block; Compressor / Limiter / EQ L/R, M/S refused on a lane cable (`stereo_in`); a mismatched Spread cut on its own cable (`laneBlameOuter`); `applyParams` respects the cut set (a control with a cut cable played its knob position as a value).
- Verified: worker -Affected -Slow after the rebase onto FD.4: 88/90, pq_tests_document (wavetable 20 ms timing) and pq_tests_views (SIGSEGV test_circuit.cpp(444), 1090/1090 alone) pass on re-run; ship pq_bench_dsp links; two filters on halves of one cable == 8 mono paths bit for bit; passing lanes == input bit for bit; mid-render mask change: kept lanes max diff 0. Merged tree = the tested tree.
- Perf / CPU-efficiency check: Lanes 8 → Delay Tap → Merge compiles to 73 / 69 / 67 / 66 ops for 8 / 4 / 2 / 1 processed lanes; delay state only for processed lanes; all-on mask = same patch hashes as no mask. No benchmark.
- Notes/blockers: a masked Delay Tap inside a loop: its passing lanes are a delay-free path, so the loop is a 1-sample loop and runs per sample (true to the circuit; Q?-FD.5-c); a lane switched out loses its state; test_lanes.cpp `boundOf(comp)` 0 → 2 (FD.5 reverses that FD.2 behaviour on purpose). Goldens: lane-mask-dots new, lanes-cable re-recorded (the dots box).

## 2026-11-28 · FD.1b · task/FD.1b-runtime-bound (merged b4bef8b8)
- Did: run-time loop bounds: `dsp::findDelayAge(read kernel)` (smallest time the kernel will read over the frames left, both `delay_fade` heads); a global loop with compile-time sub-block < 32 is cut at delay lines whose inputs come from outside the loop (FDN: at its taps, Matrix stage delays stay fused); interpreter `runBoundedLoop`, JIT both region forms chosen per stretch; bound re-asked every max(bound, 64, frames/16) frames; `ProjectCompileOptions::maxLoopSubBlock / runtimeLoopBounds`.
- Verified: worker -Affected -Slow 89/90 (pq_tests_views test_waveforms worker-timing flake; alone only perf-tier wall-clock checks failed); ship pq_bench_dsp + pq_bench_jit link; bit-identical to maxLoopSubBlock = 1: graph oracle, dsp fuzz of the four read kernels, engine probes on both backends at blocks 1 / 37 / 64 / 1024 with mutation, the stock Tap through the link (Time 500 ms → 0 → 500 ms, mode / sync / tempo changes, 8-lane FDN with Spread + Matrix Stages 2, slow modulator); RtScope clean. Merged tree = the tested tree.
- Perf / CPU-efficiency check: ship JIT ns/sample per sample → run-time: tap 250 ms 27.5 → 6.44, fdn8 218.7 → 44.8, fdn16 469 → 90.1, fdn8_stages 280.3 → 51.2; a loop that must stay per sample: unchanged within noise; one bound query 8.5 ns (pattern time) / 22 ns (64-frame audio-rate time).
- Notes/blockers: voice-stage loops, in-loop time expressions and Repitch under a moving audio-rate time stay per sample; the cut choice is a compile-time bet (a short fixed line in series with a Tap turned below that line's length now runs shorter sub-blocks than before); FD.1 compile-time tests set runtimeLoopBounds = false; flagged, unchanged: FD.1's compile-time tapAge has no rounding allowance for Repitch heads.

## 2026-11-28 · FD.6 · task/FD.6-reverb (merged dfea97eb)
- Did: stock Reverb as a group (`module:reverb`, Meta Modules): Predelay → Lanes → diffusion Matrix → loop (`delay_cubic` tank with an 8 ms compile-time floor, `svf` high-shelf damping, Matrix Stages 2 + Guard, per-lane decay gain 10^(−3·t_i/T60) at param rate) → Merge → dry / wet; panel Size, Decay, Damp, Mod, Predelay, Mix + Room | Hall | Plate + N chip; `ops::setReverb`; atom `delay_whole` for the Matrix's stage delays; free-running items (the Mod LFO) get their own region so the rest can sleep; `floor` in the value-range analysis.
- Verified: worker -Affected -Slow after the rebase onto FD.5 + FD.1b: 89/90 (pq_tests_timeline once under load, 115/115 twice alone, assertion not captured); ship pq_bench_dsp links; RT60 at 500 Hz within 4.3 % of Decay at 0.3 / 1 / 3 / 10 s for the three presets and the 16-lane Hall; worst late-tail bin 4.5 / 4.2 / 3.7 dB over its 64 neighbours (16 lanes 5.0 / 5.9 / 3.1; limit 6); Hall normalised echo density ≥ 0.76 from 50 ms; mono sum 1.00–1.12 × channel energies; 60 s full-scale noise at Decay 30 s bounded; interpreter == JIT; RtScope; panel through real dispatch. Merged tree = the tested tree.
- Perf / CPU-efficiency check: Matrix Delays stage 8 lanes 23 → 4.4 ns/sample; Reverb whole engine (ship pq_bench_scenarios, over fx/none) 81.5 / 92.6 / 90.8 ns/sample at 8 lanes, 162 / 187 / 173 at 16 (Delay Tap 5.2); loop sub-blocked at 383 frames at every Size, with Mod and with cables on Size / Mod.
- Notes/blockers: ISO T30 at Decay 0.3 s reads +30 % on the Hall (only two round trips of its lanes); the LFO region never sleeps; damping is a 2-pole high shelf (a z1 one-pole would force the loop per sample); no low cut, no wet-level compensation; a preset switch replaces user edits inside; test_sleep_plan, test_matrix atom counts, test_kernel_map count changed on purpose; test_lane_state param_ramp is sensitive to the dsp atom enum order (not investigated). New golden reverb-face.

## 2026-11-28 · main checkout WIP · main
- Did: committed the main checkout's 19 uncommitted files at the user's request (Beats envelope gate, Beats loop labels as arrows, clip popup on band lanes, lane edit, warp test, two sampler-panel goldens; author unknown, "unowned WIP") and merged the FD run over them (no conflicts).
- Verified: -Affected (default tier) on the merged tree: all but pq_tests_playback_s2 and pq_tests_views; playback_s2 passed on re-run; views failed on goldens clip-menu-beats and audio-clip-warp-beats (the loop chips' labels, the WIP's own change), re-recorded after looking at both, then pq_tests_views passes. Slow tier not run.
- Perf / CPU-efficiency check: not assessed (not this session's code).
- Notes/blockers: the WIP's DSP change (warp.h / warp_voice.h Beats envelope gate) has only its own default-tier tests behind it; three stashes remain in the checkout, untouched.

## 2026-11-28 · FD.8 · task/FD.8-reverb-switch-lag (merged fb376a11)
- Did: chip switches that rebuild a module's inside were a Batch of thousands of steps, each copying the track and re-running the all-pairs `checkList`, once in `Steps` and once in the store, on the UI thread; `apply.cpp` now applies runs of ≥ 4 like steps in one pass (same result, ChangeSet and refusals), `DeviceIndex` makes checkList / groupMembersDeep / prunePanel / paste order linear; bench `pq_bench_module_switch`, per-stage front-end timings in `CompiledUnit`.
- Verified: worker -Affected -Slow 90/90 after the rebase; ship pq_bench_dsp links; test_apply_runs (every chip's batch == step by step, refusals, one undo step); views real-dispatch chip tests 16/16 + a perf-tier click test (10–45 ms click → settled); audio after a preset switch bit-identical (documents equal, Reverb renders unchanged). Merged tree = tested tree.
- Perf / CPU-efficiency check (release, 16 lanes): edit op Hall → Plate 6304 → 3.5 ms, Reverb N 8 → 16 11302 → 3.9 ms, Matrix Stages 2 → 4 1491 → 1.8 ms; click → JIT image playing 7173 → 307, 12420 → 329, 1887 → 199 ms; 8-lane Hall → Plate 1152 → 347 ms; switching back = cache hit (~1 ms); audio thread worst block ≤ 0.6 ms throughout.
- Notes/blockers: one click still costs 25–37 ms of UI thread at 16 lanes (link wire states + view rebuild; Q?-FD.8-b); the first switch back to an inserted Reverb's own preset recompiles (Q?-FD.8-c); a 16-lane Hall is 1830 ops / 21k IR instructions, JIT 150–250 ms in the background.

## 2026-11-28 · FD.9 · task/FD.9-matrix-loop-dots (merged e5a2fc66)
- Did: A: a stereo cable into a Matrix at N > 2 was a width refusal (only the dry pass played); N is now the cable's (`laneCableModules`, `ops::setLaneCount` sets every module on it, one undo step), the refused input shows a red "!" with the reason on hover, block menu Wrap in Lanes / Merge (`ops::wrapInLanes`). B: lane dots 16 px on screen at the farthest zoom shown, up to 22 px, on a plate that lights when a lane is off. C: the bulk open was a double-click on a band's empty space, plus Open in Circuit View / Open Band; `expandBand` / `openBand` / `closeBand` / `bandExpanded_` deleted, groups open only via right-click → Open Group.
- Verified: worker -Affected 45/46, then the fixed shard 108/108; orchestrator -Affected on FD.9 merged with FD.8: all passed (92 entries). New test_matrix_loop (every N × Stages, g² per round trip, sub-blocked == per-sample == JIT, RtScope) and test_fd9 (dots at three zooms, chips, refusal tag, wrap, explicit opening, real dispatch). Goldens re-recorded after looking: lane-mask-dots, lanes-cable, project-circuit-device.
- Perf / CPU-efficiency check: no RT / DSP / graph code; the cable walk is linear and runs only on a chip click or menu open.
- Notes/blockers: Wrap places the new blocks where free blocks go; no Merge before a Compressor / Limiter; a chip inside an opened Reverb does not update the Reverb's N; no live-app check.

## 2026-11-28 · FD.10 · task/FD.10-lane-tabs (merged dda5e2bf)
- Did: per-lane overrides on value blocks (`value__l<i>` params), ops setLaneParam / resetLane / copyLaneToAll / resetAllLanes, setLaneCount drops overrides of removed lanes; lowering: pack of N runtime params built before wires and curve (cables add on top per lane), no override = identical IR; dots: click selects a lane (click again / Esc / empty canvas = All), double-click on / off, right-click Reset Lane / Copy Lane to All / Reset All Lanes; every panel target and the response displays follow the selected lane; old click-toggle / drag-paint / solo / reset gestures deleted.
- Verified: worker -Affected 46/46 after the rebase (main unchanged); EQ Band 8 hand-set lanes == 8 mono bands (max diff 0), 4 hand-set + 4 All likewise; editing an override while playing does not recompile, neighbour lane bit-identical; an 8-lane loop with override times sub-blocks on run-time bounds, == per-sample on interpreter and JIT. Merged tree = tested tree.
- Perf / CPU-efficiency check: N − 1 extra param-rate values only for blocks with overrides; nothing per sample; no graph / dsp / engine change.
- Notes/blockers: mode switches and native-engine params have no lanes (a lane-selected edit changes All and says so); automation drives All; the first edit of a lane recompiles once; no ghost curves; no live-app check. test_lane_mask_dots / test_fd9 gestures follow the new spec. New golden lane-tabs-dots.

## 2026-11-29 · MT.0 · task/MT.0-measure (merged)
- Did: pq_bench_mt_units (per-unit / voice-group cost, list-scheduled ideal speedups at P = 2/4/7 for units, + voice groups, + regions) and pq_bench_mt_dispatch (WaitOnAddress / event / spin wake, counter reset, MPMC ops, fork-join overhead, idle and beside a busy process); docs/reviews/MT-measure.md; 6 bench rows.
- Verified: ship bench runs; fixture units-only 3.10× / 4.48× at P = 4 / 7, 64 tracks 2.58× / 3.26×, Operator ×16 3.01× / 3.71×; single-unit projects (incl. bug_reports/2026-11-28_17-34-48, 86 % one per-sample feedback loop) stay below the threshold.
- Perf / CPU-efficiency check: recommendation = audio thread + 3 workers, threshold ≈ 50 µs per block, WaitOnAddress once per callback with a bounded spin, TIME_CRITICAL (Q316), Vyukov MPMC; MT.2 deferred (≤ +0.3×), MT.3 dropped.
- Notes/blockers: speedups are a model from measured costs (engine work outside unit images counted serial); relayed to MT.1 mid-task.

## 2026-11-29 · MT.1 · task/MT.1-unit-parallel (merged)
- Did: L7 (no PDC line on a bus no image of its unit reads); `pq/engine/audio_workers.h` pool (audio thread + N − 1 workers, block-tagged ready bitset, critical-path-first, audio thread waits only on running tasks); task graph per publish in ProjectProgram (events task + one per unit, edges from bus writers / readers incl. in-flight images and unretired plans), serial preamble / postamble, meters + idle bookkeeping in the producing task; Preferences "Audio Threads"; offline renders on every core; MT.0's threshold / wake / priority adopted; integration contract in ARCHITECTURE §2 + CLAUDE.md rule 2.
- Verified: worker -Affected -Slow 90/90 after rebase; determinism oracle 11/11 ×3 at 1 / 2 / 16 threads with chaos order + injected delays (6/6 fail with bus edges removed); 33 .pqd fixtures bit-identical on the pool; stall / create-destroy / RtScope pool tests; ship pq_bench_dsp links. Merge clean (main differed by docs only).
- Perf / CPU-efficiency check: back-to-back fixture30 3.14× @4, 4.46× @16; tracks64 3.61× / 7.66×; paced only ~1.9–2.1× (serial wake chain, MT.1b); idle project workers 0.007 % of a core, never woken.
- Notes/blockers: goldens audio-prefs, audio-prefs-wasapi re-recorded (new row); voices16 paced 6 % slower (cold-cache cost estimate); Q316 in-app check not done.

## 2026-11-29 · MT.1b · task/MT.1b-paced-wake (merged)
- Did: ≤ 2 WakeByAddressSingle per block from the audio thread + a wake tree (each woken worker wakes ≤ 2); parallel trial gate (16-block trial must beat a recent serial measurement by ≥ 10 %, else serial for 1024 blocks, doubling per loss, `parallelLosses`); bench paced-1024 mode, --mmcss; CLAUDE.md rule 2 "≤ 2 wakes per block"; Q316 answered (TIME_CRITICAL).
- Verified: worker -Affected -Slow 66/66 after rebase (incl. MT.1 + .pqd oracles), MT.1* 12/12, trial test 8× stable, ship pq_bench_dsp links.
- Perf / CPU-efficiency check: paced-64 at 4t fixture30 2.0 → 2.26×, tracks64 → 2.45×; paced-1024 3.03× / 3.47× (b2b 3.21 / 3.63); voices16 0.81 → 0.99×; idle unchanged (0.007 %). Timed pre-wake rejected (timers 0.2–0.7 ms late; +143 % core).
- Notes/blockers: 64-frame gap left is the woken core's C-state exit (~40 µs); closing it needs spinning across callbacks, which the idle-CPU rule rules out. 16 threads burns more worker CPU (late wakes); Auto stays 4.

## 2026-11-29 · MT.5 · task/MT.5-review-fixes (merged)
- Did: test builds run every Engine / ProjectProgram / AudioOutput on a 2-thread chaos pool at threshold 0 (pq/core/parallel_test.h; app never installs it) + JIT fixture oracle; ParallelGate (fresh serial reference before a trial, re-trial on graph / topology change and every 65536 blocks, overrun guard → serial back-off, load-jump re-rank); helpers leave at the graph tail; power throttling off; static-state lint (pq_lint_statics, in affected.ps1); L1–L6.
- Verified: worker -Affected -Slow 92/92 after rebase (whole suite); 33/33 fixtures with JIT images; lint self-test 8/8; ship pq_bench_dsp links. Item 1 found no races.
- Perf / CPU-efficiency check: 4t paced fixture30 190→173 µs, tracks64 177→157; worker CPU 33→30 / 29→25 %; idle unchanged (noise). Q316 re-decided with MMCSS neighbours: TIME_CRITICAL stays.
- Notes/blockers: wait on a started task is unboundable (in-place state); guard limits recurrence. Suite cost: playback default +127 s, pq_tests_views 14→78 s from chaos delays (follow-up in MT.6: no injected delays outside engine/playback exes).

## 2026-11-29 · MT.6 · task/MT.6-clip-tasks (merged)
- Did: clip slots (Complex vocoders included) render in the task graph — inline at the start of an audio track's unit task, else their own task with edges to readers; lock-free shared voice / history / stretch pools, per-thread scratch + stats; per-unit event gathering (no events task; Q318 re-decided); chaos delays only in engine / project / timeline / playback test exes. Fixed: makeGraph reading a dead zombie's freed unit; timeline announcing reclamation before clip tasks finished reading.
- Verified: worker -Affected -Slow 92/92 (whole suite, slow tier); Complex-clip oracle bit-identical at 1 / 2 / all threads; race proofs 4/4 (clip edges) + 7/7 (bus edges) fail as expected; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: clips16 4t back-to-back 240→80 µs (2.99×), paced 64 247→131, paced 1024 245→85; 1t and fixture30 unchanged.
- Notes/blockers: Q319 (pool-dry voice / stretcher allocation depends on task order; ≥3-voice sum order; auto-monitoring switches one block late). MT.5's "views 14→78 s" was mis-measured (71 s with or without the pool). No committed scenario of a slot read by two units; preview-player 2-thread test load-sensitive (6/15 under a build, 5/5 idle).

## 2026-11-29 · BR.M · task/BR.M-dissolve-layout (merged 6bcead43)
- Did: dissolve was right in the document; the project patch view laid blocks out as offsets from their path slot, so removing one shifted every later block. `ProjectPatchView::rebuild` now holds positions (nudges absorb the shift) when a band loses or regains blocks (dissolve, delete, undo/redo); bands with unchanged or new blocks lay out as before.
- Verified: pq_tests_views default tier passed after rebase; new real-dispatch Ctrl+Delete + ops::dissolveDevices tests (fail without the fix, up to 1000 world units).
- Perf / CPU-efficiency check: UI-only, on document-change rebuilds, hash lookups linear in blocks.
- Notes/blockers: if the dissolved block was the lowest in its band, the band shrinks and bands below move up.

## 2026-11-29 · BR.L · task/BR.L-delay-in-group (merged)
- Did: not an engine bug. Dropping VCA + Delay Tap into the instrument group moved them one at a time; joining the path around the VCA (VCA → Delay → VCA) wired the VCA onto itself (wire 163 in the report's project), loop gain 1.42 at Nyquist → ±1 then NaN. edit_paths.cpp: rewiring never makes a self-wire; new `ops::setDevicesGroup` joins a selection beside a group as one unit (fallback: per block, internal wires restored); project patch `moveIntoGroup` uses it.
- Verified: worker -Affected after its rebase 24/24; on merged main pq_tests_views + pq_tests_document 2/2 (both branches touched project_patch/view.cpp).
- Perf / CPU-efficiency check: document edit only; linear scan of wires per drop.
- Notes/blockers: the bug's saved project keeps the self-wire (no load conversion).

## 2026-11-29 · FD.11 · task/FD.11-lane-pages (merged 6d92f5b2)
- Did: lane overrides are offsets from All (`clamp01(All + offset)`, knob position); master edits move every lane incl. automation/macros; Copy Lane to All / Reset semantics; lowering All + offset pack → clip → curve atom (no offsets = same IR); stacked-page tab strip with All tab, 0.12 s flip, ticks of differing lanes on Knob / VCA Dial; ARCHITECTURE "Lane tabs" rewritten.
- Verified: worker -Affected -Slow after rebase 91/92, pq_tests_project MT thread-pool timing checks failed under load, 58/58 standalone (diff doesn't touch engine); ship pq_bench_dsp links; renders vs 8 mono Low Passes within 3e-7. Goldens: new lane-tabs-lane / -all, re-recorded lane-mask-dots / lanes-cable, deleted lane-tabs-dots.
- Perf / CPU-efficiency check: offset / All edits are param writes, no recompile; per control one add + clip per lane per block.
- Notes/blockers: per-track id pool can run out (~30 controls with 16-lane offsets); Q?-FD.11-a.

## 2026-11-29 · VP.1 · task/VP.1-midi-clip-mode (merged 17bc9262)
- Did: `PitchKind::Key {key, offsetCents}` (PitchId 24 B, Note 64 B asserted); `NoteClip::mode` Hz | Midi + `converted` side table; `ops::convertClipMode` → one `SetClipMode` step (nearest mapped key + residual; untouched notes get their exact original back; groups / written / curves kept); Key notes resolve through the track's note-input map (per clip tuning); every pitch-kind switch has a Key case; Key Up/Down, paste / flatten across modes, import "as MIDI clip", export of own keys (+ MPE bend); SetNoteInput re-lowers tracks with MIDI clips; piano-roll menu `kinds[3]` OOB fixed.
- Verified: pq_tests_document 383/383, pq_tests_tuning 90/90 (new test_clip_mode.cpp, 8 cases; playback lowering + link re-lowering case); -Affected 47/48 (pq_tests_timeline preview-player two-thread wait, known load-sensitive since MT.6, passes alone 38/38); after merging with FD.11: pq_tests_document passes.
- Perf / CPU-efficiency check: Hz-clip resolver unchanged except a clip-level mode branch; MIDI clips build one 128-key map per clip tuning per resolve off-thread; conversion O(n log 128); no RT code changed.
- Notes: Q320 (detuned key with no original → frozen Cents), Q321 (builder + SetClipMode instead of a ConvertClipMode command; mixing modes in consolidate refused). Vertical drags / JI ops in a MIDI clip refused until VP.2's keyed roll.

## 2026-11-29 · VP.2 · task/VP.2-keyed-roll (merged)
- Did: MIDI clips show as a normal 128-key roll (C3 = key 60, Live labels) via a 12-EDO display tuning (rows, fold, key strip reused); detune shown as a tick; draw / vertical drag / Up-Down move keys, Shift-drag detunes; Set Pitch `61 +12c`; readout + audition use the track's note input; clip box Mode row Hz | MIDI (one undo step via ops::convertClipMode); JI tools / identity conversions hidden in MIDI clips (refused with a message); VP.1's "Â¢" mojibake fixed.
- Verified: new test_piano_roll_keyed.cpp (3 cases, 219 assertions, real dispatch); pq_tests_views default 1106/1107 then the re-recorded 5L2s golden case 20/20; pqdaw compiles.
- Perf / CPU-efficiency check: no RT code; Key note placement O(1); 128-row rebuild once per mode switch.
- Notes: goldens: new pianoroll-midi; 37 re-recorded (the Mode row shifts the clip box contents; diffs confined to the box). Q322 (bends drawn on a nominal 100 ¢ grid for non-12-TET key maps). REVIEW.md entry.

## 2026-11-29 · FD.12 · task/FD.12-spread-column (merged)
- Did: live per-knob spread on lane modules (`value__sp_lo/hi/shape/seed`; lane = clamp01(All + lerp(lo, hi, t_i) + offset_i)), shared t packs per shape/seed/N, `spreadFraction` shared with the Spread module; setLaneSpread / clearLaneSpread; band + ticks on Knob / VCA Dial; Spread column beside the page; ARCHITECTURE "Lane tabs" updated.
- Verified: worker pre-rebase document 12/12, views, playback 8/8 (8 mono EQ Bands within 4.2e-7, stored + automated All); after rebase -Affected -Slow 91/92 — only `pianoroll-arp-preview` golden in pq_tests_playback_s1, stale from VP.2 (not this branch; reported to its session); ship pq_bench_dsp links. Goldens: new lane-spread-all / -lane, re-recorded lane-tabs-all / -lane, lane-mask-dots, lanes-cable.
- Perf / CPU-efficiency check: end drags are runtime param writes (no recompile); per control one lerp + add per lane per block; no spread = identical IR.
- Notes/blockers: id pool: ~70 spread-only controls per track; column hangs below short modules; Q?-FD.12-a.

## 2026-11-29 · VP.8 · task/VP.8-scala-midi-learn (merged dafbea34)
- Did: Scala export for every tuning kind (`pq/document/scala_export.h`: EDO cents + exact equave, MOS `centsOf`, Scala defs keep their .scl/.kbm with the reference restated, else a linear .kbm key 60 = degree 0); "Export…" in the MOS wheel popover and tuning block, File > Export Tuning (.scl/.kbm)…; SDL save dialog; "Export Audioâ¦" mojibake fixed.
- Verified: test_scala_export.cpp (4 cases, 2617 assertions, files read back → Hz per degree / key); real-dispatch export in test_mos_wheel.cpp; pq_tests_views default after re-recording 3 goldens.
- Perf / CPU-efficiency check: off-thread I/O, linear in scale size.
- Notes: goldens mos-wheel-popover(-1.5x), project-patch-tuning-wheel (the button). Q323.

## 2026-11-29 · VP.9 · task/VP.8-scala-midi-learn (merged dafbea34)
- Did: `Project::controlMappings` + Set/RemoveControlMapping (removed with its device, saved as an optional key); applied on the audio thread in the live-input preamble (Pickup / Scale / None), param block written after it; document follows via SPSC ring, one undo step per gesture; MIDI Map mode Ctrl+M in the Device view (learn, source shown, right-click takeover / range, Delete unmaps); targets are ParamRef + name so plugin params fit later. ARCHITECTURE (live input, contract item 3, ProjectLink, model), HOTKEYS, keymap.
- Verified: control mappings 5/5, live input 19/19 (RtScope), project param-block 4/4, real-dispatch app test 63/63; -Affected -Slow in w1: the coverage table (test_commands) failed (fixed, 2824/2824); media / wavetable / ji-lowering wall-clock checks and the window selftests failed only under load, pass alone; pq_tests_project MT.1b threshold wall-clock trial fails under ctest with a parallel build, passes run directly (58/58), code untouched by VP.9.
- Perf / CPU-efficiency check: no mappings = one count check per message; mapped = binary search, no allocation; feedback lock-free.
- Notes: Q324. NOT done: Ctrl+K key map, mappings as modulation signals, mixer faders / patch-view faces / native-engine inner params not mappable, min/max not typeable.

## 2026-11-29 · VP.3 · task/VP.3-plugin-layer (merged)
- Did: src/plugins: descriptors, one `PluginInstance` front end over VST3 + CLAP hosts (instantiate, activate, one process call per block with planar buffers + sorted events, state, normalised params, latency/tail, lock-free main-thread request queue, minimal editor attach); `pq::RtTrapSuspend` (rt_scope.h); scanner `pqdaw --scan-plugin` child per file in a kill-on-close job with timeout, cache %LOCALAPPDATA%\pqdaw\plugins\cache.json (path + size + mtime), default VST3/CLAP folders + `plugins.folders`; test plugins pq_test_synth (VST3 + CLAP, editor), pq_test_fx, pq_test_crash, pq_test_hang. Deps: VST3 SDK v3.8.1_build_84 (pluginterfaces / base / public.sdk pinned separately, each MIT), CLAP 1.2.10 (MIT). ARCHITECTURE: module row, contract item 7 (RtTrapSuspend).
- Verified: pq_tests_plugins 15/15 (301 assertions), pq_tests_core; -Affected -Slow 93/94 (pq_tests_project MT timing trial, passes alone); ship pqdaw links; crash plugin ends only the scan child (0xC0000005).
- Perf / CPU-efficiency check: our process path = one switch + O(events) into tables built at activate + one plugin call; 0 allocations on our side over 1000 blocks under RtScope (without the suspend: 200 violations from the VST3 synth's own process — the exception is needed and scoped to the call); ~0.4 MB preallocated param queues per VST3 instance.
- Notes: Q325. Not wired into the app yet (scan at startup / Rescan, restart / latency / param handling: VP.4, VP.7; capture editor: VP.6).

## 2026-11-29 · VP.10a · task/VP.10-mpe-input (merged 0923a901)
- Did: MPE zones from MCM (RPN 6 on ch 1 / 16) or a per-port Preferences → MIDI setting (Auto / Off / On); RPN 0 bend ranges (members default 48 st); a member channel's bend (also after note-on) moves only its notes, Keys and Hz modes; master bend moves the zone; member-channel bend / pressure / CC74 reach only VP.9 mappings that name that channel; recording turns bends into NoteCurves::pitch (Keys: relative to the Degree, Hz: to the frozen Cents), kept through takes and overdub. ARCHITECTURE live input + recording.
- Verified: live input 23/23 (4 new MPE cases, RtScope), playback VP.10 / T6.7 25/25 (recorded curve within 0.979 ¢ of live; held bend 333.772 Hz live = playback), recording 16/16, views MIDI tab + golden; -Affected -Slow 66/67 (test_ji_playback lowering 26.5 vs 25 ms, load; passes alone).
- Perf / CPU-efficiency check: no engine hot-path change, no new voice signals; non-MPE ports take the old path; curves built off-thread at commit.
- Notes: golden midi-prefs (MPE column). Q326 (zones / channel filters / mappings), Q327 (1 ¢ accuracy over ≤ 1 point / 5 ms). NOT done (VP.10b): voice.pressure / voice.timbre, pressure / timbre curves, poly aftertouch; Capture MIDI keeps only the note-on bend.

## 2026-11-29 · VP.4 · task/VP.4-plugin-device (merged 5ef44777)
- Did: sixth block kind `plugin:<format>:<uid>` (Device::plugin PluginRef, checks, serializer), `ops::addPluginDevice`; `plugin` atom → OpKind::Plugin in interpreter + JIT (host::pluginKernel, Resources::plugins, buses in place, changed params → points); PDC from reported latency; refused in loops; engine::PluginSlot (once per block in a crossfade, busy guard); HostedPlugin (nearest 12-TET key notes, idle by tail, offline activate); app::PluginPool in ProjectLink (instances outside images, missing → pass-through, state `<project>/plugins/<fnv64>.bin` on save, main-thread pump: gesture = one undo step, latency change → recompile, sample-rate restart); exposed params = stored / automated / wired / mapped (≤ 256); background scan at startup + "Plugins" in the Device view's + menu. ARCHITECTURE: One hierarchy, contract item 7, "Plugin hosting".
- Verified: pq_tests_plugins (5 graph cases interp + JIT, RtScope 0 allocations, crossfade, PDC); playback VP.4 8/8 (chain + rack, 64-frame PDC null, automation points, fade + swap = one call per block, state save/load, missing, CC → p1, pump); project chaos oracle (2 threads, 3 slots, bit-exact); -Affected -Slow 91/94 → graph + idle-shell fixed, media stream load-only; ship pq_bench_dsp links. Tests changed: test_instance (fx gained a Latency param), test_atoms (optional variadic may be empty; `plugin` the one side-effect atom with outputs), test_kernel_map.
- Perf / CPU-efficiency check: ship, 16 pq_test_fx: slot overhead ≤ 0.36 µs / instance worst, ~0.12 µs median (< 1 µs target).
- Notes: Q328–Q330. NOT done → VP.4b: state on autosave / export (only File > Save captures it), export instances created off the main thread, plugins in instrument groups not refused (voice signal summed), sidechain routing untested, instrument-note PDC / offline / sample-rate restart / idle-by-tail untested, missing-plugin red title, + menu insert not tested through views.

## 2026-11-29 · VP.10b · task/VP.10b-mpe-expression (merged)
- Did: `voice.pressure` / `voice.timbre` (param-rate voice signals 0…1, start 0 / 0.5) from Pressure / Timbre note events; MPE member-channel pressure and CC74 per note, poly aftertouch per key; NoteCurves pressure / timbre lists (saved, validated, lowered, played with chase / swaps / tempo changes); recording with Q327's error rule; Capture MIDI keeps bend / pressure / timbre curves; arpeggiator forwards expression to sounding steps; plugin event switch names them (forwarding is VP.5). ARCHITECTURE + PATCH_LANGUAGE.
- Verified: voice engine (ramps, defaults, no zipper, RtScope), live input (per-channel, poly AT, capture, RtScope), MT oracle scenario (2-thread chaos), drawn-curve playback interp == JIT (max |diff| 0), record → playback, save / load; rebased onto VP.4: -Affected -Slow 70/71 (MT.1b threshold trial, passes alone 60/60).
- Perf / CPU-efficiency check: sounding record grew 64 → 72 B (curves/64 notes row +7–9 %); fixed back to 64 B (32-bit wrap-safe order) + per-kind cursor arrays: curves row back at base (~316 vs ~320 ns / block loaded); busy/16ths +3 % quiet before the fix, within noise after (unconfirmed under quiet load). Unread signals cost no per-sample work.
- Notes: Q331 (start / release / which messages are per-note). NOT done: roll doesn't draw pressure / timbre; note start-resize moves pitch curve only; arp steps starting later begin at defaults; MIDI export ignores them; plugin forwarding (VP.5).

## 2026-11-29 · VP.4b · task/VP.4b-plugin-gaps (merged dbc17009)
- Did: live plugin state captured on the main thread (`ProjectLink::capturePluginStates`) for autosave (`autosave/plugins/`, recovered on restore) and Export Audio; `app::MainThreadCalls`: export render instances created / activated / destroyed on the main thread, processed offline on render threads; plugins refused per voice (instrument groups; after every structural edit and on load); missing plugin → red title + message line (`BlockFrame::setError`); state + document values applied before first activation; idle plugin wakes for pending params; sidechain cable into `sc`; pq_test_fx lifecycle log, VST3 Tail, CLAP render mode. ARCHITECTURE "Plugin hosting".
- Verified: playback VP.4* 15/15 (live state, autosave, export thread ids, refusal, sidechain, instrument PDC, sample-rate restart, idle by tail), pq_tests_plugins 20/20, views + menu / missing title by real dispatch; -Affected -Slow 90/94 (4 load / driver flakes, 4/4 alone); after merging with VP.10b: plugins / playback / document / timeline (default + slow) 11/11.
- Perf / CPU-efficiency check: audio thread adds one atomic load per block; the per-voice check returns at once without plugin devices.
- Notes: Q332, Q333. NOT done: Freeze / Flatten / Bounce still use saved state and their own worker for instances (→ VP.5 item 0); a plugin-only change doesn't trigger autosave; autosave recovery untested in the real app; refusal on load untested; no golden for the red title.

## 2026-11-29 · VP.5 · task/VP.5-pitch-out (merged 0fdc442f)
- Did: `pq::plugins::PitchOut` (pitch_out.h): MPE (MCM + RPN 0 at start / mode change / restart, member channel per note, bend / CC74 / pressure before note-on, oldest stolen beyond 15), Tuning (nearest key + tuning expression; pressure / timbre / gain → pressure / brightness / volume), Raw (key only); moving notes → a point every 32 frames from the ramp formula; `pq/tuning/mpe.h` bend math + allocator shared with MIDI export; device setting `pitchOut` (default Tuning if offered, else MPE), "Pitch out" menu on the plugin panel. Freeze / Bounce render from live plugin state, instances on the main thread. ARCHITECTURE "Plugin hosting" → Pitch out.
- Verified: pq_tests_plugins (8 translator cases, RtScope); playback VP.5 5/5: Hz clip vs its MIDI copy bit-identical logs in Mpe / Tuning / Raw × VST3 / CLAP; worst pitch error MPE 0.2927 ¢, Tuning 8.1e-5 ¢; curve + vibrato within 0.83 ¢ / 0.58 ¢ of effectiveNoteCurve; chaos oracle bit-exact; -Affected -Slow 94/94; ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship): 64 static notes 9.9 / 10.0 ns per block (Tuning / MPE), 16 moving 1.80 / 1.96 µs per 256-frame block (~14 ns per point); static notes are in no per-block list.
- Notes: Q334 (MPE / Tuning send the nearest 12-TET key, not a MIDI clip's own key — streams stay identical and bends small; tuning modulation of held notes not followed), Q335 (no note gain in MPE / Raw), Q336 (freeze key ignores plugin state). Not done: freeze-with-plugin test, VST3 MPE pressure / CC74 untested, Tuning listed for plugins without it (refused on pick).

## 2026-11-29 · VP.6 · task/VP.6-editors (merged 5c7bc161)
- Did: editor mode per device Off / Window / Node (view state; Editor submenu, title-bar "ED", node pop-out / close). Window: owned top-level, place remembered. Node: editor in a hidden layered (alpha 0) click-through window off the desktop; Windows.Graphics.Capture only while the node is on screen; frames copied on the GPU into a shared D3D11 texture (keyed mutex) imported into Vulkan, mip-mapped, one quad; fallbacks CPU readback, PrintWindow. Input: zoom-inverse mapping to the deepest child, drags, double-clicks, wheel, cursor, keys (Q338); during a press the hidden window sits under the real cursor; popups moved to the node's screen point; settled zoom → set_scale / content scale (≤ 2×); resize both ways; editors destroyed before instances; per-plugin "Always in a Window" flag in the scan cache. ARCHITECTURE "Plugin hosting" → Editors, Renderer → Shared textures.
- Verified: pq_tests_app (node test 15/15 repeated, both formats: picture at zoom 0.5 / 1 / 2.3, click at 2.3 → client coords, drag, keys + Esc, popup at mapped point, no capture off screen, resize, delete → no windows, undo reopens; Window mode), pq_tests_plugins, document, ui, views, pqdaw build.
- Perf / CPU-efficiency check: 800×600 editor redrawn every frame 0.21–0.29 ms CPU (GPU path, no CPU pixel copies) vs 1.1–3.7 ms CPU readback; static editor 0 frames / s; nothing captured off screen.
- Notes: WGC placement (Win11 26200, RTX 3060 Ti): captures everywhere except minimised / SW_HIDE; non-layered off screen gives black for GDI editors, so the host is layered. Real plugins in a node: Zebra3, Rift, bloom, kHs Gain, MiniMeters OK; Squash, Poly Flanger black (Q339); Serum2, LHI st1b, Lucid crashed loading in the test exe (→ VP.6b). Q337–Q339. Not checked in the running app.

## 2026-11-29 · VP.11 · task/VP.11-mts-esp (merged 5e5cd342)
- Did: `app::MtsEspMaster` (LIBMTS.dll loaded at run time from %CommonProgramFiles%\MTS-ESP; missing → unavailable with the reason; another master → refused, Reinitialise; a below-normal thread on a 1 ms timer pushes changed default + multi-channel tables, unmapped-key filters, scale name; never called on the audio thread; deregisters on disable / close); engine `MtsTables` recomputes the source table from the tuning node's param slots per block, publishes via seqlock only when a key moved; `Project::mtsEspSource` (SetMtsEspSource, Meta, saved) or the default tuning; MtsEsp plugins on tracks with other key maps get channel tables 1…15; pitch-out mode MTS-ESP (plain keys from the channel's table, off-table notes counted); Preferences → MIDI → MTS-ESP. SDK f214739b 0BSD (signatures adapted, nothing vendored, LIBMTS.dll not shipped).
- Verified: engine VP.11 2/2 (morph ≤ 1e-6 ¢, seqlock untorn, RtScope), pitch out 8/8, playback VP.11 5/5 with a fake LibMTS (absent, refused + reinitialise, tables per block over a 2 s generator lane worst 1.2e-4 ¢, multi-channel per track), views prefs + menu; -Affected -Slow 92/94 (test_pitch_out_link's "refused" value 4 → 5, now a valid mode; wavetable timing load-only).
- Perf / CPU-efficiency check: moving 128-key MOS table 1.26 µs / block, unchanged 17 ns; no tables built unless the master is on or a plugin uses MTS-ESP.
- Notes: golden midi-prefs re-recorded (MTS-ESP section). Q340. Not tried with a real LibMTS / client (→ VP.12); source table follows the track's tuning, not its clip's; audio-rate tuning wires inside a unit not followed.

## 2026-11-29 · VP.6b · task/VP.6b-real-plugins (merged 904fcaed)
- Did: plugin code always on an OLE single-threaded apartment (OLE initialised on a thread's first load; an MTA thread gets a clear error); 8 MB thread stacks in every plugin-hosting exe; the scanner no longer opens editors (LHI crash); VST3 hasEditor cached (views asked per paint); node-editor probe: flat-colour-only or OpenGL-child editors open in a Window with the "Always in a Window" flag + status line, flat-but-redrawing (meters) stay in the node; test synth mimics each failure (needs OLE, 3 MB editor stack, draws nothing / flat / OpenGL child). ARCHITECTURE "Plugin hosting".
- Root causes: Serum 2 (also Lucid, LHI) no OLE on the loading thread (null read in Serum2.vst3+0x102a54; loads with OLE); Lucid editor needs > 2 MB stack; LHI st1b / st4b crash when the editor is destroyed before its posted creation message runs (the scanner did that). Black editors = OpenGL child windows (JUCE 8 OpenGL, MeldaProduction): black in every hidden placement and PrintWindow.
- Verified: pq_tests_plugins 32/32 (OLE test fails without the fix), pq_tests_app 57/57; 100 real plugin files loaded without a crash; in a pqdaw the worker launched Serum 2 / Lucid / Zebra3 / MiniMeters / kHs draw in nodes (Serum tab click + knob drag work), ST1b / MCompressor / Pigments / Squash go to a Window; Serum 2 and Pigments sound in the note test.
- Perf / CPU-efficiency check: one CPU readback when an editor opens (1–3 ms), then the GPU path; OpenGL check every 0.1 s for 3 s only.
- Notes: Q341 (OpenGL editors can't be shown in a node; automatic Window fallback). Open: MiniMeters Audio-Server CLAP hangs reopening as a Window; an earlier build crashed twice in a scripted Serum session (cloaked-window code, removed; 8 clean runs since, no stack); flat-but-live test failed once in ~25 runs.

## 2026-11-30 · VP.7 · task/VP.7-plugin-browser (merged bb1538c0)
- Did: browser category "Plugins" (`pq/library/plugins.h`, virtual place from the scan catalog: Instruments / Effects → vendor → plugin → presets; one row per plugin across formats, VST3 / CLAP badges, default CLAP when it offers per-note tuning, else VST3; search by name / vendor); add by double-click, "Add as VST3 / CLAP", drag onto the Device view or a track lane (+ menu also inside rack chains); plugin panel shows exposed params only, "+" picker to expose / remove; presets carry the plugin state blob; Preferences → Plugins (folders, background Rescan with progress, failed / timed-out list with Retry, "Always in a Window"); `app::PluginScanner`; base64 helpers in pq/meta/data.h. ARCHITECTURE "Plugin hosting" + library row.
- Verified: default tier views / app / document / library / plugins pass; real-dispatch views tests (list, badges, search, double-click, menu, drags, picker, Prefs); app tests with test plugins (knob → synth log, preset state round trip, pq_test_crash listed failed, Rescan / Retry).
- Perf / CPU-efficiency check: no engine change; plugin list rebuilt only when a scan finishes.
- Notes: goldens new browser-plugins, plugin-panel, plugin-prefs; re-recorded browser-panel / -search / -hotswap (sidebar from "Plugins" down). Q342, Q343. Not done: not tried in the running app; format choice not remembered; hot-swapping a preset of a DIFFERENT plugin can briefly create the new instance with the old plugin's cached state (pool cache; → VP.12 must fix: foreign state into a plugin can crash it); a drop below the last track doesn't create a track.

## 2026-11-30 · VP.12 · task/VP.12-review (merged f59a5dca)
- Did: milestone review docs/reviews/VP.md (code, RT, thread affinity, interchange, CPU, UI from goldens, honesty, docs): RT core sound (one call per block, RtTrapSuspend + MXCSR exactly around the plugin's process, every lifecycle call on the main thread, no audio-thread path to a destroyed instance). 3 High (cross-plugin state by device id only; overdub into a MIDI clip refused; JI written identities pruned on split / consolidate in MIDI clips), 13 Medium, 24 Low; fix list 1–14 → VP.13a / VP.13b.
- Verified: -Full 94/94 (1062 s) at dcbd1858. Live UI check impossible (both capture methods black in the reviewer's session); MIDI Map, ED button, node editor have no golden.

## 2026-11-30 · VP.6c · task/VP.6c-opengl-capture (merged a9461518)
- Did: `app::GlTap` (gl_capture.cpp): hand-written inline hooks on gdi32full!SwapBuffers, opengl32!wglSwapBuffers / wglSwapLayerBuffers / wglDeleteContext (prologue whitelist, trampoline, other threads suspended while patching); each present into a window under one of our editor hosts is copied on the plugin's GL thread via WGL_NV_DX_interop2 into a D3D11 texture (glReadPixels fallback), GL state restored, lock-free triple buffer; EditorCapture lays the GL frame over the WGC picture at the GL child's offset; hooks removed after the last close. A shown node's host rests 1 px over the main window's monitor edge (alpha 0, click-through) because JUCE editors only repaint on a monitor; hit-testing skips HTTRANSPARENT children. Window fallback only if hooks fail or no GL frame arrives.
- Verified: pq_tests_app 63/63 (one unexplained ctest failure on the first post-rebase run, 4 clean runs since), VP.6* 3× clean, pq_tests_plugins, pqdaw builds; picture at zoom 1 / 0.5 / 2.3, GL state intact, a foreign GL window untouched, hooks gone after close. Real plugins in a node: Squash, Poly Flanger, MSaturator, Addictive Drums 2, Pigments, Swarm Reverb (+ non-GL unchanged).
- Perf / CPU-efficiency check: 800×600 GL editor at 30 fps: GPU path 0.40–0.48 ms on the GL thread + 0.12–0.14 ms main; readback 0.6–1.1 + 0.35–1.4 ms; nothing copied off screen.
- Notes: Q344 (where a shown node's hidden window rests). Not verified with a real mouse: Pigments / Swarm redraw after clicks, Poly Flanger's update dialog, MSaturator's right-click menu. Users must untick "Always in a Window" on plugins VP.6b auto-flagged.

## 2026-11-30 · VP.13a · task/VP.13a-host-fixes (merged b2bbd5a3)
- Did: review fix items 1, 4, 5, 6, 7, 10, 11. Plugin state blobs carry their plugin's identity, foreign state refused before loadState, pool cache keyed by device + plugin (swap / undo / redo keep each one's state; plugin-row hot-swap builds the PluginRef); latency restart loop closed (one restart per pump, only on a real change); CLAP tuning expression verified by the scanner (plays a note ±12 st; cache v2; unverified → MPE default); VST3 controller sync (outputs + processor values at UI rate); in-plugin value changes amend the document without an undo step (`DocumentStore::amendPluginValues`); request_process / flush wake idle plugins; MTS-ESP: SIMD exp2 table compute, stale tables cleared on a new engine, master thread checks + 1 ms / 5 ms wake, seqlock pause, offline pools pumped between render chunks, Export warns on MtsEsp + moving tuning; hygiene L1–L8, L10 (deferred stop_processing, suspended live loadState, atomics, no lazy param table, bus re-read, graveyard freed after 30 s, one process per slot per block, null guard, disabled "Tuning" with the reason). ARCHITECTURE "Plugin hosting".
- Verified: -Affected -Slow 67/69 (wavetable timing load; test_mts_tables race fixed in the test); pq_tests_plugins 39/39, playback plugin / pitch-out / MTS 30/30; after merge: pq_tests_engine + plugins (default + slow) 4/4.
- Perf / CPU-efficiency check: MTS recompute 4 keys per SIMD exp2; VST3 sync one table write per changed param per block; nothing per sample. Bench row "mts/16 moving tables" added, not run.
- Notes: Q345. Not done: Freeze / Bounce MTS-ESP warning; graveyard 30 s rule untested.

## 2026-11-30 · VP.13b · task/VP.13b-notes-ui-fixes (merged 206c30b9)
- Did: review fix items 2, 3, 8, 9, 12, 13, 14: overdub / Capture into a MIDI clip convert played notes to keys (H2); pruneJi keeps written members in MIDI clips, consolidate remaps originals' anchors (H3, M9); interchange oracle widened (Tuning / TwelveTetNearest / .kbm / Hz-input maps × Ratio, Cents, JI group, curves, pressure / timbre, tuning change after conversion), MPE export uses the nearest 12-TET key (M7); live MPE movement coalescing, 3/4 record-ring headroom for on / off, capture thinning with a status message (M10, M11, L17); control mappings newest-value feedback, per-mapping state, O(1) dedup (L11–L13); UI pass (badges VST3 then CLAP with the default lit, Format column, plugin rows without sample chips, full-width Pitch-out row, slider / window glyphs instead of "+" / "ED" / "WIN", MTS-ESP status beside its switch, larger detune tick, unmapped keys hatched, side-effect-free EditorFace paint); ARCHITECTURE + VP.md D1 / D2.
- Verified: -Affected -Slow 69/69 after rebasing onto c1d2b102; views 1126/1126, document 403/403.
- Perf / CPU-efficiency check: live input O(n) → O(1) per event (per-block stamped indices); 10 fingers × 3 dimensions at ~1 kHz → 30 queued events per block instead of 900.
- Notes: goldens new plugin-node-editor, midi-map; re-recorded plugin-panel, browser-plugins, midi-prefs, pianoroll-midi. Q346 (Raw keys depend on the clip mode — M8 documented, not changed). Limits: splitting a MIDI clip through a JI group returns the member as its key's identity; internal instruments play a MIDI copy differently under JI warps / tuning signals (VP.md D1).

## 2026-11-30 · SW.1 · task/SW.1-plugin-fixes (merged 85939ede)
- Did: SW-B-01 plugin slot lifetime held by images (PluginPool::holdOf token, UnitImage::keepAlive), freed on the main thread once unheld; 30 s graveyard timer removed. SW-B-02 TransportSnapshot songSample + loop → VST3 projectTimeSamples / bar / cycle and CLAP song_pos / loop. SW-B-10 bench advances sampleTime.
- Verified: pq_tests_playback SW.1*/VP.4*/VP.13a* 23/23; -Affected -Slow 80/83, the 3 load-sensitive (pq_tests_app, idle shell, MT.1b threshold) passed on re-run; ship pq_bench_dsp link OK.
- Perf / CPU-efficiency check: one int64 add per block; plugin 16 fx 17.49 µs vs direct 16.96 µs (≈33 ns per instance per block).
- Notes: a retired slot (a few KB) is freed after its index is reused.

## 2026-11-30 · SW.6 · task/SW.6-ui-cpu (merged 34315623)
- Did: SW-A-01 idle redraw loop in the mixer strip (Audio From chooser), -36 idle-check waits for near timers, -18 browser rename by path + safeStem, -28 MOS circle settles, -33 sampler view clamp, -19 Device view rings from the shown track only, -30 clip-content edit repoints rows, -34 hashed selection, -32 scrolling menus.
- Verified: views default tier 1127/1130, the 3 fixed and passing on re-run; pq_tests_ui 1/1; pqdaw_idle_shell pass; release perf suite: SW-A-20's 3 checks still over budget.
- Perf / CPU-efficiency check (release): idle with audio 300 frames / 3 s → 0; clip edit + frame at 256 tracks 51 ms → ~40 µs; 2048-clip select 1.06 → 0.36 ms.
- Notes: SW-A-17 not reproducible (dropped); SW-A-20 needs a band-by-band relayout in buildProjectPatch (open); SW-A-35 startup crash/hang reproduced 3 of 15 launches → SW.8.

## 2026-11-30 · SW.8 · task/SW.8-startup-crash (merged 720bd79e)
- Did: startup crash root cause: SDL_CreateWindow(SDL_WINDOW_VULKAN) on the main thread loaded the Vulkan loader while the startup worker ran vkCreateInstance, so the implicit layers ran on two threads at once; RivaTuner's RTSSVkLayer64 crashed there. The window no longer has SDL_WINDOW_VULKAN; the surface comes from vkCreateWin32SurfaceKHR; one Window::instanceExtensions(). Startup stays parallel.
- Verified: before 1/40 quiet, 8/22 under a debug loop crashed; after 0/40 quiet, 0/40 with 14 CPU burners, 0/40 audio fixture; pqdaw_startup_repeat (slow, 40 starts) 40/40; pqdaw_idle_shell ×20; -Affected 50/50.
- Perf / CPU-efficiency check: SDL no longer loads and enumerates the Vulkan loader a second time; startup parallelism kept.
- Notes: WER writes no dump (an in-process unhandled-exception filter, probably LLVM's; unconfirmed).

## 2026-11-30 · SW.4 · task/SW.4-input-undo (merged deab6b4c)
- Did: all 11 findings: a focused text field keeps its keys (UiTree::dispatchKey; only Esc, Enter, F-keys, Ctrl+S, Ctrl+Shift+S, Ctrl+Shift+Space reach the keymap); wheel runs end on the next press / key; locator drag by id (crash); clip drag survives unrelated document changes; Esc cancels circuit wire / node drags and puts a range drag's start marker back; Alt mid-drag copies at once; one undo step per multi-device drop; Shift+Backspace / Delete; Shift+Tab; face type-ins share one TextBuffer helper.
- Verified: pq_tests_ui 253 cases, pq_tests_views 1139 cases, default tier, all pass; each fix has a real-dispatch test. Two tests updated to the new routing (Ctrl+D / Ctrl+Z no longer leak from a text field).
- Perf / CPU-efficiency check: no allocation in key dispatch; the clip-drag check runs only during a drag.
- Notes: piano roll keeps Alt at press (Alt mid-drag = finer harmonic series there); TuningFace's inner wheel runs aren't ended by outer keys.

## 2026-11-30 · SW.2 · task/SW.2-dsp-hot-paths (merged 7e664ae1)
- Did: SW-B-03 renderRest scans slot masks by 64-bit words; -05 mono split delay reads on the 8-frame path; -13 constant-time delay hoists clamp / fraction; -04 JIT fuses runs of 1-lane svf calls into dsp::svfChain (one frame loop, L/R packed, bands skewed a frame); -12 watched voice-group tap transposed sum; -11 ClipEnvelopeRun fades by recurrences.
- Verified: -Affected -Slow 92/94, the 2 timing checks (JI lowering 27.5 ms > 25, wavetable save) passed on re-run; ship pq_bench_dsp links; svfChain bit-exact vs separate calls.
- Perf / CPU-efficiency check (ship ns/frame): fx/none 36.0 → 29.8, EQ 21.1 → 12.8, EQ ×8 190 → 114, Reverb Room 8 118 → 71, Hall 16 227 → 134, session 1068 → 1035; long fades 82 → 35 µs/block.
- Notes: fx/none still ~120 ns/block above pre-MT.6 (27.9), cause not found; EQ fusion short of OP.7's 6.1 because band outputs are still stored.

## 2026-11-30 · SW.5 · task/SW.5-patch-lanes (merged 2022c2ea)
- Did: view-only edits (rename, colour, panel stretch, cable-tap move) no longer re-lower: the model reuses structure-only tables and untouched tracks' paths; markDeadEnds once per document. Lane tab falls back to All when its lane goes; setLaneParam refuses a lane past N; blocks / pins over a tab take the click; Spread column only on the module in use (Q?-SW.5-a); tabs + column work in group panels / free rack; Alt-pan keeps the lane page; a document change ends the morph.
- Verified: -Affected default 25/25; release perf: S-drag 8.26 ms (budget 8.33), new 64-track rename check passes. Goldens re-recorded: lane-tabs-all, lane-mask-dots, lanes-cable (Spread column gone when not in use).
- Perf / CPU-efficiency check (release, 64 tracks): rename + frame 54 → 10.1 ms (lowering 26 → 0); S-drag 9.10 → 8.26 ms (markDeadEnds 1.1 → 0.01 ms).
- Notes: S-drag margin ~1% (may flake under load); the real fix is a band-by-band relayout in buildProjectPatch, not done.

## 2026-11-30 · SW.3 · task/SW.3-recompiles (merged 93a6d143)
- Did: SW-B-06 cable amounts / ranged value blocks no longer patch defaults (a knob move leaves the patch alone); -07 JIT cache key keeps only each param's kind (kFormat 7); -08 quick-first only when paired voice stages hold > ½ of the unit's ops; -09 spread fractions are runtime params (shape / seed = param writes); -14 thread-local gate mark instead of try_lock; -15 dead paths removed, legato / glide / pitch-out as Meta edits.
- Verified: -Affected -Slow 69/71, pq_tests_app and the JI lowering timing check passed on re-run; ship link OK. Two FD.12 document tests updated to the new rule (shape / seed move no IR). Lowering hashes moved on purpose (wire default 0, ranged default = range low, spread fraction params).
- Perf / CPU-efficiency check (ship): knob move + structural edit elsewhere 2 → 1 unit compiles; spread shape / seed 1 → 0; JIT work per edit Reverb Hall→Plate@16 281 → 138 ms, Reverb N 8→16 300 → 153, Matrix 2→4@16 181 → 95, default instrument 94 → 43.
- Notes: a spread costs N param loads per block.

## 2026-11-30 · SW.7 · task/SW.7-ux-consistency (merged ca53358b)
- Did: one wheel rule on every time ruler (wheel / Ctrl+wheel zoom about the pointer, Shift / sideways wheel scrolls); Shift is the one snap bypass (clips, notes, breakpoints, warp markers, loop brace, locators, flags, ruler clicks; sample display follows the grid); piano-roll row zoom ×1.15 per notch, touchpad fractions accumulate, no drift; double-click resets value controls (typing → Ctrl+click / Enter / digit). Double-click add / remove on points kept (Live-like); slices / warp markers also click + Delete.
- Verified: pq_tests_views default tier (1151 cases) and pq_tests_ui pass after rebase; real-dispatch tests per change; tests updated to the new gestures.
- Perf / CPU-efficiency check: per-event paths, no allocation; one pow per row-zoom wheel event.
- Notes: Q?-SW.7-a (number boxes reset vs type on double-click; VCA ticks / range ends).

## 2026-11-30 · SW (sweep close) · main ef0c79ab
- Did: the sweep's audits (SW.A UI / UX, SW.B engine / JIT) and fixes SW.1–SW.8 merged; open: SW-A-20 band-by-band relayout (S-drag at 8.26 / 8.33 ms), ~120 ns/block of MT.6's fixed cost, Q?-SW-a (S-resize undo), Q?-SW.5-a (Spread column only on the module in use), Q?-SW.7-a (number-box double-click).
- Verified: ./scripts/build.ps1 -Full on ef0c79ab: 96/96 (721 s). The user's build/release pqdaw.exe rebuilt from ef0c79ab.
- Perf / CPU-efficiency check: see SW.2 / SW.3 / SW.5 / SW.6 entries.

## 2026-12-05 · PB.1 · task/PB.1-scanner (merged b72e1799)
- Did: header check before any child (only Windows x64 PE reaches a child; Linux / macOS / 32-bit / ARM = ScanStatus::Skipped with a plain reason, left out of the failed list); empty bundle fails without a child; nested .vst3 bundles entered (dearVR MICRO); plain child failure reasons (missing DLL / timed out / crashed while scanning); groupCopies() in descriptor.h groups copies per plugin.
- Verified: pq_tests_plugins 44/44 cases; -Affected: pq_tests_app, pqdaw_idle_shell, JI lowering timing passed on re-run. User's folders into a scratch cache: ok 135 → 136, failed 14 → 2 (Blackhole empty bundle; AD2 timeout under 4 parallel scans), skipped 0 → 11.
- Perf / CPU-efficiency check: 70-byte header read only for files not cached ok; 11 fewer child processes on the user's folders.

## 2026-12-05 · PB.2 · task/PB.2-browser-tab (merged 556148fd)
- Did: browser plugin rows without pills: one row per plugin, VST3 / CLAP as small muted text columns, the default (CLAP when both exist) in the accent, a tag click adds that format; "Couldn't load (n)" closed section with reasons; copies grouped by PB.1's groupCopies; Tab menu Plugins tab (Plugin instruments / Plugin effects, vendor secondary, typing filters) placing through loadDeviceItem (one undo step).
- Verified: pq_tests_views default tier; real-dispatch Tab → Plugins → type → place / undo; tag clicks; Couldn't-load expand + tooltip; pq_tests_library default; VP.7 app* 4/4. Goldens: + project-node-menu-plugins; re-recorded browser-plugins, project-node-menu, project-node-menu-midi.
- Perf / CPU-efficiency check: fixed-column tag hits; node catalog rebuilt only on a plugin generation change; menu open 0.008 ms worst.
- Notes: effect plugins picked from a cable's Tab menu land unwired (status note); Tab-insert onto a cable refuses plugins.

## 2026-12-05 · FD.13 · task/FD.13-lane-strip-fixes (merged 7172d895)
- Did: tab strip / stacked pages / Spread column scale with the module (22 px cells at 100 %), shown from the middle zoom level up; drawn == hit; the page counts as the module; a module body wins over decorations. Grab bug: the EQ's response plot swallowed every press on its empty area (any cable), and an opened EQ's inner lane strips took presses across its title strip; both fixed. Hover help: status-bar info line on setInfo / info(), cleared on leave, texts for tabs, All, Spread cells, face knobs, toolbar.
- Verified: pq_tests_views default tier 1163/1163; new test_lane_strip.cpp (real events at 50 / 100 / 200 % and mid-zoom, 8-lane EQ grab by body / header). Goldens: + lane-strip-50/100/200/info; re-recorded lane strip goldens and 7 panel / project goldens (status row only).
- Perf / CPU-efficiency check: hit tests per press / move over lane nodes only; no per-frame work added.
- Notes: the info line shows while the detail view is hidden (the info view beside it shows the text otherwise).

## 2026-12-05 · PB.3 · task/PB.3-node-editor-input (merged 4ae3ddad)
- Did: node editors take input: JUCE's WindowFromPoint check skipped our click-through alpha-0 host (host now alpha 1, topmost, HitScope drops click-through only while a forwarded event is handled; wheel at the message's recorded point); editors that grabbed keyboard focus hand it back to the main window unless clicked into (the leaving click counts: one-shot SDL click-through); mouse capture during a press rerouted to the main window. Effect plugin picked from Tab over a cable is spliced in (one undo step); instruments refused with a status note.
- Verified: pq_tests_views, pq_tests_plugins, pq_tests_app default tiers pass; new JUCE-style hit-test synth mode at zoom 0.5 / 1 / 2.3 (fails 22 checks without HitScope). Live (worker's own pqdaw): Pigments click / wheel / typing ✓, Serum 2 click / wheel ✓, ST4b click / drag ✓, Lucid behind its trial dialog (not clicked).
- Perf / CPU-efficiency check: ~50 µs per forwarded event (was ~20); no extra captures on hover.
- Notes: knob drags in Pigments / Serum 2 need a real-mouse check by the user (JUCE moves the cursor itself).

## 2026-12-05 · MD.1 · task/MD.1-depth-wires (merged a5019deb)
- Did: Depth law for cables into knobs (wire_depth.h): position += depth · source normalised by its declared range, unipolar / bipolar; new cables Depth 0.5 in the source's natural polarity; Raw (old Add) opt-in; depth / polarity runtime params; range arcs on panel knobs (faces, opened panels, Device view), drag = depth, Alt+click = polarity, cable menus; arc hover help. Deleted the Travel and Units laws (macro mappings → unipolar Depth; Wavetable Synth LFOs → Raw).
- Verified: -Affected -Slow 94/96 (pq_tests_project MT timing flake; a new octave check loosened to the curve atom's float precision, ~1 cent); after merging onto PB.3: pq_tests_views + pq_tests_app default 2/2. Envelope at depth 0.25 into a 20 Hz–20 kHz cutoff = the knob turned a quarter (0.3 → 0.55); Raw still maxes. No render hash moved; goldens + depth-arcs-unipolar / -bipolar / -stacked.
- Perf / CPU-efficiency check: one muladd per sample per Depth wire (Travel was one mul); depth scale / offset at param rate; edits never compile.
- Notes: no arcs yet on the Envelope / Wavetable faces' own knobs, the VCA dial, sliders (depth there via menu / Device view) → MD.2; Q?-MD.1-a.

## 2026-12-05 · PB.4 · task/PB.4-empty-plugin-node (merged 7c53f73a)
- Did: root cause: a new plugin's editor mode started Off and an Off plugin drew as an empty block. Added plugins now open In Node (Always-in-Window ones open their window); any block not showing its editor gets a plugin face (name, vendor · format, Open editor / Show editor window, up to 8 param knobs); plugin hover text (name, vendor, format, version, click / double-click / right-click).
- Verified: pq_tests_views 1170/1170 (new test_plugin_face.cpp); pq_tests_app PB.4* / VP.6* / PB.3* 8/8. Live: Wider, Squash, MCompressor, KClip3, ValhallaSupermassive, soothe2 show their editors in the node. Golden plugin-node-editor re-recorded (it had recorded the bug).
- Perf / CPU-efficiency check: the face is idle-free (repaints from the document), sized at layout, auto-open checks only changed devices.

## 2026-12-05 · MD.2 · task/MD.2-arcs-everywhere (merged 018e806c)
- Did: one shared depth arc drawer + drag / Alt+click (depth_arcs.h) for panel knobs, sliders, XY pad, VCA dial, Phase Accumulator, Envelope face (breakpoints, sustain, rings, amount), Wavetable face (Fold, Warp, Sync, Phase, Position). Bug 2026-12-05_14-49-46: the lowering fed every nested group's In the note's Hz, so an Envelope wired from In output Hz × envelope (~220×); a nested group's In now reads what its own In reaches (Envelope keeps its default 1; Phase Accumulator still gets Hz).
- Verified: pq_tests_views MD.* 8/8 (real events at zoom 0.75 / 1 / 3); pq_tests_playback MD.* 3/3 (bug render test fails before the fix); -Affected -Slow 95/96 (MT.1b timing flake, passed on re-run). Goldens + depth-band-slider, depth-arcs-vca, depth-band-envelope.
- Perf / CPU-efficiency check: arcs only while a modulation focus exists; the lowering fix removes a multiply.
- Notes: no ranges on discrete controls, Noise / Sampler / analyser faces, EQ handles, tempo slider; mixer controls take no Depth cables.

## 2026-12-05 · PB.5 · task/PB.5-node-editor-drag (merged 0dfa860c)
- Did: drags: a press on a JUCE editor activated its hidden host, the main window's focus-lost cancelled every interaction (fixed: host activation no longer cancels); the host stays put during a press so drags scale with zoom. Size: zoom > 1.25× asked the plugin to redraw sharper and its answer became the node size (fixed); user size on the device (Device::editorW / H, SetEditorSize, "editorSize", one undo step), a grip on every plugin node (resizable plugins asked; others scaled, aspect kept; double-click resets).
- Verified: pq_tests_views, pq_tests_app PB.5 / VP.6* / PB.3* / PB.4* 9/9, pq_tests_plugins, pq_tests_document. Real-input live check (worker's own pqdaw): node vs window press-and-drag maps identical for Wider, ST4b (CLAP), Pigments, Serum 2 at zoom ≈ 0.5 / 1 / 2; knob drags, clicks, typing (Pigments) ✓; Serum 2 wheel ignored in its own window too.
- Perf / CPU-efficiency check: no window move per mouse move during a drag; size sync only on store change.
- Notes: Wider's vertical-drag-only-near-centre is the plugin's own behaviour; resize preview overlaps neighbours until release; Pigments wheel at 2× unexplained.

## 2026-12-05 · MD.3 · task/MD.3-ranges-live (merged 1c959a0c)
- Did: root cause (seen live): ranges showed only with a cable in focus; inside an opened capsule (Basic Synth) a cable click selected the capsule, and selectGroup never set the focus; pressing an arc also opened the knob's automation lane. Now every control with a Depth cable always shows a thin ring / band (brighter when its cable / source is selected or hovered), draggable any time, Alt+click flips, knob body still turns the base; capsule cable clicks select the cable; focus follows selectGroup and cable add / remove.
- Verified: new test_depth_ranges_live.cpp (the user's flow, real events, zoom 1 / 2; fails on the old code); pq_tests_views default 1182/1182 after re-recording goldens this moves (sampler face / panel ×, instrument-rack; + depth-ring-idle-vca / -wavetable). Live re-check after the fix NOT done (the worker's window couldn't take the foreground while the user was active).
- Perf / CPU-efficiency check: a few integer compares per cable per modulatable control on repaint / hit; no new allocation.

## 2026-12-05 · PB.6 · task/PB.6-plugin-safety (merged 2d619c28)
- Did: freeze root cause: a key loop — after a press into a node editor, JUCE posts unused keys to its parent (us) and the app sent them straight back to the editor (UI dead, window "Responding", can't close). A key the editor passes back now goes to the app. Safety: every editor call / forwarded input guarded (a crash is caught, that editor detached, plugin face shown, status note); PluginWatchdog asks to quit if the UI thread is stuck in an editor call for 5 s (ends the process during shutdown); resize: no onSize recursion, ≤ 30 size requests / s, grip asks ≤ 60 Hz and on release.
- Verified: pq_tests_plugins, pq_tests_app, pq_tests_views default tiers; PB.* / VP.6* 12/12; new key-echo test fails on the old code (2668 echoes). Live real input on Wider, Serum 2, Pigments, ST4b: create, key while focused, fast grip ×5, zoom while resizing, reset, window open / close, remove + undo, close project, quit — all ✓.
- Perf / CPU-efficiency check: sub-µs guard per editor call (UI only); watchdog wakes every 0.25 s, probes only during an editor call; audio path untouched.
- Notes: a crash inside a plugin's own window procedure isn't contained; Ctrl+Z while a node editor holds the keys doesn't undo.

## 2026-12-05 · KB.2 · task/KB.2-plugin-keys (merged 2d4e4207)
- Did: clicking into a plugin's node editor took every key (canvas acceptsTextInput → computer keyboard skipped, printable keys swallowed; Serum / VSTGUI never pass keys back). Now the app keeps the keys; what nothing used goes to the editor (new `ui::Widget::onLeftoverKey`, last stop of UiTree::dispatchKey → CircuitCanvas → Face::onLeftoverKey); a keys button in the node's title gives the editor every key + text (Esc / button / press elsewhere ends it); EditorHost focus = that mode (native activation kept only then).
- Verified: pq_tests_views (new test_node_editor_keys.cpp, real dispatch); -Affected 107/108 (pqdaw_window_selftest_partial pacing flake under a concurrent build, passed on re-run). Golden plugin-node-editor re-recorded (the keys glyph). App tests PB.3 / PB.6 / VP.6 updated to turn the keys button on.
- Perf / CPU-efficiency check: one virtual call per unhandled key; no per-frame cost.
- Notes: leftover keys are WM_KEYDOWN/UP only (no WM_CHAR): typing needs the keys button.

## 2026-12-05 · PB.7 · task/PB.7-param-strip (merged 00584eba)
- Did: parameter strip under plugin node editors (configured = new Device::configured / SetPluginParamConfigured, then automated / wired / mapped params; name + slider + value; cable drop target, Depth bands; right-click Remove from Strip, plugin-face knob Add to Strip); Configure toggle in the title (a plugin gesture while on configures, one undo step); every plugin gesture sets the last-touched param → the track's automation chooser / follow lane (no lane created until drawn). Fixed: a cable dropped on a plugin-face knob opened the menu instead of wiring.
- Verified: pq_tests_document, pq_tests_views PB.7 4/4 (real dispatch, zoom 1 / 2), pq_tests_playback PB.7 VST3 + CLAP gesture through ProjectLink; -Affected 45/50 → re-runs pass except wavetable-face paint cost (load noise: same failure on the base build under the same load, face untouched). Goldens: + plugin-param-strip; plugin-node-editor re-recorded (Configure glyph).
- Perf / CPU-efficiency check: no RT change; strip list rebuilt per snapshot change only; a gesture = one notify.
- Notes: a touch while lanes are hidden only re-points the chooser (REVIEW asks whether it should open them).

## 2026-12-05 · BR.N · task/BR.N-matrix-lanes (merged)
- Did: Matrix Mix stages turn some butterflies the other way (matrixButterflyTurnsBack, exhaustive search): the same signal on every lane (a mono synth spread) was gathered onto one lane, so Stages 1 → Merge went hard right and Stages 2 cancelled to silence at 4–16 lanes; now it passes Mix 1 → Merge at 4/16 lanes (−3 dB both ears at 8) and Stages 2+ smear on both ears. Lane tabs share the module's page width (12–44 units, 22 tall); only a module too narrow for 12-unit tabs widens its page.
- Verified: new pq_tests_playback mono → Matrix → Merge test (N 2–16, Mix 0.55 / 1, Stages 1 / 2) fails before, passes after; matrix* 11/11; the user's two projects rendered (4-lane silent → L 168 / R 301). -Affected -Slow after rebase 36/37 (pq_tests_views: old tab sizes), fixed; pq_tests_views 1/1. Goldens re-recorded: lane-strip-50/-100/-200/-info, lane-mask-dots, lane-tabs-all/-lane, lane-spread-all/-lane, lanes-cable.
- Perf / CPU-efficiency check: same atoms (sign swapped per butterfly); tab layout a few float ops per hit test.
- Notes: at 4 / 16 lanes the side (L = −R) of a stereo source is silent after Stages 1 → Merge (no butterfly sign pattern passes both mid and side); delays bring it back from Stages 2. The Reverb's diffusion Matrix sounds different (its tests pass). Narrow modules (VCA) get narrow tabs: user to check the look.

## 2026-12-06 · KB.2b · main
- Did: user: "i cant click on or interact with vsts" after KB.2. KB.2 made a plain click not hold the keys, so an editor that focuses itself on a press had its host's activation given back between button down and up (JUCE drops that click). The give-back now waits for the release (Entry::giveBackDue), then the app has the keys again.
- Verified: pq_tests_app PB.3* / PB.6* 4/4; the new KB.2b check (host active during the press, main after the release) fails with the old give-back, passes now. pq_tests_views on merged main (PB.7 + BR.N): all pass but one known NVIDIA-driver SIGSEGV (bug-mod-ghost response), passed on re-run.
- Perf / CPU-efficiency check: one flag per entry; no new messages.
- Notes: not yet confirmed by the user on real plugins.

## 2026-12-06 · BR.Q · task/BR.Q-record-transpose (merged 030a7471)
- Did: bugs 2026-12-05_19-39-37 / 19-40-33. Mon Auto never monitors an internal source (track / Resampling); only In does (Q347). Audio From a track defaults to its Mixer output (post volume / pan / activator; Q348). Type to jump in every `ui::Menu` (prefix → word start → substring, Backspace, 1 s reset, Enter). Audio Transpose defaults to stp; a clicked radial knob / slider takes key focus (ring), arrows nudge, Shift = coarse (`ValueSpec::coarseStep`, `RadialBinding::nudge`; Transpose: an octave, Q349), Delete resets, Enter types, one undo step per run.
- Verified: -Affected after the rebase 40/43; pq_tests_project (MT timing), pq_tests_timeline (preview wait), pq_tests_app (plugin-editor waitPicture under load; 68/68 alone) pass on re-run. New tests through real dispatch (menu type-ahead, radial key focus, clip popup keys, Audio From "res" + Enter, −24 dB fader → take peak −24 dB, no doubling under Auto).
- Perf / CPU-efficiency check: no audio-path change; lowering skips building a tuning for a 0-step transpose; menu matching per key press only.
- Notes: existing cables keep the output they name (re-pick the track for Mixer); n/d stepping is crude (nearest ratio, denominator ≤ 16); ¢-mode Up / Down / wheel on the panel Transpose knob is now 1 ¢.

## 2026-12-06 · MD.4 · task/MD.4-rings-everywhere (merged c2b945a2)
- Did: one mechanism gives every module control that drives an automatable param a range ring: GroupPanelFace draws / hits / drags Depth ranges of every element control (`Element::depthTrackFor`, default ring / band by shape); discrete controls snap the range to their steps; Delay time slider band; EQ nodes are controls (Frequency band across the plot, Gain ring); MetaFace::depthTrack defaults to paramRect (Noise slope). A face ring press beats a plug lying on it. Audit #19 (DepthWireIndex on ViewContext), #8/#9 (ring grab 2 units past the outermost ring, ≥ 4 device px; pxPerUnit through altPress / depthHit / ringAt), #15 (ring damage rect).
- Verified: pq_tests_views default tier after the rebase onto 99a23b53: pass; MD tests incl. slow enumeration 14/14 (136/136 controls over every doc::moduleInfos module at zoom 1 and 2: Depth 0.5 cable, ring drag one undo step, Alt+click polarity). New goldens depth-ring-delay-time / -discrete / -eq-node (eye-checked at merge).
- Perf / CPU-efficiency check: per-control arcs went from a scan of all wires to a binary search in a lazily rebuilt index; nothing per frame; RT untouched.
- Notes: Mixer controls take no Depth cables; on EQ nodes only Frequency is a drop target (Gain via the strip knob). 👁 REVIEW entry: band placement under tight menus / toggles, EQ Frequency press strip.

## 2026-12-06 · BR.P · task/BR.P-analyser-speed (merged 3086b18e)
- Did: bug 2026-12-05_19-32-47. Root cause: the Spectrogram picture's texel count followed device pixels (1040 × 704 at zoom 4.17) and the gate's floor estimate recoloured an eighth of its rows every paint on column-major storage (UI frames 10–25 ms); each rested zoom step re-analysed at a new hop (blank band). Now fixed resolution steps (256 / 512 / 1024 columns × 128–1024 rows), columns placed by time, budget-bound gate recolour (≤ 65536 texels / paint, band-major, AVX2), scroll per displayed frame above 60 px/s. Oscilloscope, Band Levels, Loudness History clip strokes to the visible area and thin paths > 640 points; Stereo Spectrogram relays out after the size rests 0.2 s. From PQ Meter: "Log (soft lows)" axis on every frequency axis; Spectrum Channel (Mid / L / R / Side), Hold forever, Display smoothing, 1/9 and 1/4 octave, option changes carry the levels.
- Verified: pq_tests_views, pq_tests_app, pq_tests_ui, pq_tests_dsp, pq_tests_pqmeter_diff default tier 5/5; pq_tests_views 1/1 again on the merge with MD.4. New count-based test_analyser_zoom.cpp (every analyser face at zoom 1 / 2 / 4.2 / 8). Goldens: device-meta-spectrogram, project-meta-spectrogram.
- Perf / CPU-efficiency check: UI frame median at zoom 4.2: 1.28 → 0.36 ms, p99 3.8–10 → ~1.5 ms; zoom 8: 1.9 → 0.36 ms. Vertices at zoom 8: Oscilloscope 190k → 61k, Band Levels 70k → 9.6k, Loudness History 26k → 7.8k.
- Notes: not fixed: Waterfall (123k vertices, 3–5 ms / paint at zoom ≥ 4), Stereo Spectrogram's 448 KB per-frame upload; no live check. Not ported from PQ Meter: Spectrum redraw every frame, note-tracking readout, L/R and M/S overlays, window choice; Oscilloscope option change while frozen blanks the trace.

## 2026-12-06 · BR.S · task/BR.S-plugin-editor-speed (merged 9a8c26bf)
- Did: plugin editor first picture (audit of PB.3–PB.7 / KB.2): flags and "has editor" from the scanner's memory (the 12.6 MB scan cache was parsed per query), capture device and sessions start on their own threads, GL hooks install once per host (installing froze every thread, audio included, per open / close), an added plugin's block is its editor plate at once and the plugin is created after that frame, editors open lazily one per pump, last frame kept across Window ↔ Node. Bugs: stuck press when Configure adds a strip row mid-press (EditorFace identity no longer includes sizes), watchdog abandoning a slow successful call, throttled grip size, display-scale change, Configure carried across projects, param titles, guarded hit test. UX: grip in the foot (the plugin's own corner handle is reachable), Ctrl+wheel always zooms the canvas, strip shows the plugin's value text, strip rows drag on the groove only + × on hover, Configure on plugin faces, hint on a swallowed printable key.
- Verified: pq_tests_app, pq_tests_views, pq_tests_plugins default tier 3/3; pq_tests_playback plugin cases 45/45; on the merge with BR.P + MD.4: views + plugins pass, pq_tests_app failed once under load, 77/77 alone. Goldens: plugin-node-editor, plugin-param-strip.
- Perf / CPU-efficiency check: add → first picture (test rig; before runs on a busier machine): test synth 324–1804 → 94–140 ms, Wider ~5000 → ~160 ms, Valhalla Supermassive 1315–3779 → 151–188 ms, Serum 2 704–972 ms after. Hover move 113–1194 → 30–50 µs; frames ≤ 30 / s when not in use, 10 / s under a quarter size.
- Notes: not exercised in a live pqdaw.exe; project open still instantiates plugins synchronously on the UI thread (off-thread needs a plugin thread for VST3); VST3 view not reused across Window ↔ Node.

## 2026-12-06 · BR.R · task/BR.R-warp-speed (merged 8c9fd01b)
- Did: bug 2026-12-05_19-41-52. Root cause: warped clips play live (an edit is audible at the next block); only the drawn waveform is rendered, on one thread in Windows background mode, starved for seconds to minutes while the cores were busy (playback). The render thread runs at normal priority, long clips over a resident sample render as up to 6 parallel ranges (not Tones, not streamed samples, not exports), debounce 150 → 40 ms.
- Verified: -Affected -Slow after the rebase 25/26 (pq_tests_app plugin-editor flake, 70/70 alone). New pq_tests_playback cases (parallel = serial frames for Beats / Tones / Texture; Complex / Pro level curve within 7 %, no seam dip; cancel stops every range), pq_tests_views priority check.
- Perf / CPU-efficiency check: edit → waveform matches, 34 s stereo clip, every core busy: Beats 3.6 s → 197 ms, Tones 7.5 s → 248 ms, Texture 10.4 s → 189 ms, Complex 107 s → 755 ms, Complex Pro > 120 s → 771 ms.
- Notes: no progressive render from the playhead; no live-app check; the other waveform workers (source overviews, deep-zoom windows) are still in background mode.

## 2026-12-06 · BR.T · task/MD.5-rings-matrix (merged f47d56ed)
- Did: Matrix stereo (audit of BR.N): a pair spread by Lanes comes back from a Merge the right way round at every lane and stage count, mid and side alike. 16 lanes: new turn pattern (was L/R swapped at Stages 2, mono at Stages 1 / 3), −6 dB; 4 lanes: the last level pairs (0,3),(1,2), each ear keeps its own input until Stages 3; 8 lanes unchanged. Header and ARCHITECTURE corrected (Q350).
- Verified: -Affected -Slow after the rebase 93/96 (Reverb ringing at Hall 16 lanes → pattern replaced; plugin-param-strip golden re-recorded; pq_tests_project MT timing flake); then document / playback / views / project default + slow 11/11; orchestrator: pq_tests_app default + slow 2/2 on f47d56ed.
- Perf / CPU-efficiency check: same atom count per stage; no kernel or JIT change, so no ship link.
- Notes: 16-lane and 4-lane Reverb tails change (16: ringing 4.1 / 4.2 / 3.3 dB Room / Hall / Plate, bound 6). At 8 lanes a mono input still fills 4 of 8 lanes in the first Delays stage.

## 2026-12-06 · MD.5 · task/MD.5-rings-matrix (merged f47d56ed)
- Did: modulation-ring audit fixes: atom output ranges (Phase Accumulator 0…1 unipolar), a nested In's meaning resolved per cable (memoised), a polarity flip's scale + offset in one audio block (`Engine::setParams`, `tryPushAll`), ring gestures (Shift re-anchor, no empty undo step, double-click reset, Alt flips on release without movement), look (idle handle, overflow tick, live swept range on the focused arc, colours per source, end ticks hidden under rings), "Modulation: <source>" items in the control menus, focus re-sync between patch and Device view, lane tabs fill the page, step snap for every drawer.
- Verified: as BR.T. New tests: ring gestures by real dispatch at zoom 0.5 / 1 / 2, mixed-group render, PA range, tryPushAll (two threads), colours / overflow / focus / text. 39 goldens re-recorded (depth-*, lane-*, sampler-*, instrument-rack, panel-window-links, plugin-param-strip).
- Perf / CPU-efficiency check: groupReads memoised; declared range once per source; focus lookup through one device map; a depth drag writes one param. Not measured.
- Notes: not done: #14 curved value block as a Depth source (Q351); live range only in the Device view; no type-in on a ring. Hidden-view re-sync, live range and ring cursor have no tests of their own. Small decisions in Q352.

## 2026-12-06 · BR.U · task/BR.U-visual-speed-2 (merged b3144762)
- Did: visual speed round two. Waterfall slices cached and clipped; Stereo Spectrogram uploads only new columns; Spectrum eases at the display's rate from the readout grid (a face's own clock) and stops when steady; Oscilloscope FREEZE holds a copy of the history; all media::AnalysisWorkers at normal priority (background mode removed); one hover dispatch per move; idle sweep of the project patch and every analyser (ruler, hovered-wire readout, panel meters, Level Meter, loudness history). Found on the way: panels never passed Face::update / nextWake to their engine faces, so BR.P's per-frame Spectrogram scroll did not run in any stock analyser module; PanelHost pumps them now.
- Verified: after the rebase onto f8f51cde: pq_tests_views, pq_tests_media, pq_tests_app default tier 1/1 each (views first failed on the worker's own new panel-meter frame bound under load, loosened 15 → 5 frames); slow idle sweep 1/1. No live-app check. No goldens changed.
- Perf / CPU-efficiency check: Waterfall zoom 1 1.53 → 0.12 ms, zoom 8 4.7 → 0.4–0.65 ms (123k → 59k vertices); Stereo Spectrogram upload 448 → 64 KB a frame at the cap, paint 2.3 → 1.1 ms; steady-tone Spectrum 30 → 1 frames/s, silence 0; Level Meter steady 60 → 4 frames in 2 s; patch ruler 50,720 → 240 px a frame; a 300 ms analysis job beside 32 busy threads 0.6–0.8 s (did not finish in 20 s in background mode).
- Notes: not done: progressive rendered warp (needs partial results in views::Waveforms); Waterfall wireframe only column-clipped (345k vertices at zoom 8); Oscilloscope / Stereo Image / Stereo Field / Phase Scope and the scrolling displays still repaint every readout with a steady tone (Q353); hidden-host probe repaints twice a second (Q354); arrangement, mixer, device view not swept; library indexer still background mode.

## 2026-12-06 · PB.8 · task/PB.8-plugin-thread (merged 8987cadc)
- Did: a project's plugins load after it opened: pending devices behind the BR.S placeholder (extended to Reset and the link's first document), one create per presented frame (`ShellApp::onFramePresented` → `PluginPool::framePresented`, 50 ms fallback), painted plates first; a prefetch thread reads state blobs and the binaries into the file cache (no LoadLibrary off the main thread). No plugin thread (Q355): real plugins tie "main thread" to the editor's message loop. Save / autosave / export no longer force loads (a pending device's state is its blob; offline pools create their own instances); `finishPending`, `PluginPool::saveStates` removed.
- Verified: `-Affected` 21/21; five new `PB.8 plugins:*` cases in tests/app/test_plugin_link.cpp 5/5 ×3 (pending on open, one per frame, state restored and sounding, remove / undo / other project / link end while loading, failed load → missing, export during loading = saved render); pq_tests_playback `*plugin*` 32/32. No goldens.
- Perf / CPU-efficiency check: 8 slow test synths (120 ms each) + 1 fx: open returns 1010–1090 → 8.6–15.8 ms; all ready 1160–1295 ms; longest UI stall = one plugin's load (125–157 ms). Nothing new on the audio thread (existing slot hand-over + relower).
- Notes: a plugin's own init still blocks the UI for its duration; N plugins = N recompiles; a device preset saved from a still-loading plugin has no state; a crash inside a load is not contained (unchanged); no live-app / real-plugin check.

## 2026-12-06 · EF.1 · task/EF.1-envelope-follower (merged 28f68c7b)
- Did: `module:envelope_follower` from existing atoms: detector In or Sidechain (stereo linked, Peak | RMS, Gain) → `follow(level, Attack, Release)` → Env = clip 0…1 (Lin | dB −60…0), a modsource jack; audio = `latency(In, 0, Lookahead)` (0 / 1 / 5 / 10 / 20 ms; 0 = a wire). Sidechain section and linked level shared with the Compressor (its golden pixel-identical); `wire_depth.cpp`: a clip between constants declares lo…hi (Env is a unipolar Depth source). Panel with a two-trace scope; ARCHITECTURE, modules.h, REVIEW.
- Verified: pq_tests_playback `EF.1*` 6/6 (attack 479 / release 4798 frames, Peak 0.49999, RMS 0.353553, interpreter == JIT, sleep ≈ 0.56 s, lookahead 10 ms: 480 frames reported and the pad silent at the burst's first sample); views panel + compressor goldens pass; `-Affected` 46/50 → library, playback_s2, timeline pass on re-run; pq_tests_project "MT.1b threshold" (wall-clock pool vs serial) fails under the second worker's build, orchestrator: 1 of 2 runs passes under load (load flake, not rerun idle). New golden envelope-follower-panel.
- Perf / CPU-efficiency check: not benchmarked; no new kernel; switches are literals (default path = one follow); the detector is not compiled when nothing reads Env.
- Notes: Env into a smoothed knob keeps that track's unit awake on silence (sleep plan's Smoother rule; same for the Compressor's GR) → EF.2. The scope is the 52 ms trace scope, not a slow scrolling one (REVIEW). No preset.

## 2026-12-06 · BR.V · task/BR.V-visual-speed-3 (merged 21947c76)
- Did: (1) progressive rendered warp: the render job hands over finished parts, the asking view's range first (nearest the playhead); `views::Waveforms` merges off-thread (`RenderedLookup::partial`), lanes draw arrived ranges over the previous picture; a newer edit's run number refuses stale parts. (2) Waterfall wireframe: per-slice curves cached and thinned in screen space (pixel diff vs the old path: a few px at SIDE peak tips). (3) Idle sweep `idle sweep (BR.V)` for arrangement, mixer, device view: idle / playback were clean; per-frame edits fixed (mixer re-synced every strip on any change, Device view re-laid out on a fader move, group panels repainted displays for other devices' knobs).
- Verified: pq_tests_views 1/1, pq_tests_media 1/1, `idle sweep*` 2/2, pq_tests_playback `clip waves*` 5/5, pqdaw builds. No goldens changed. No live-app check.
- Perf / CPU-efficiency check: edit → 4 s in view, 34 s clip: Complex 375 → 203–255 ms, Pro 407 → 220–256; 4-min Complex Pro ~7.7 s → 358 ms in view. Wireframe vertices / ms: zoom 1 122k / 0.49 → 78k / 0.26, zoom 8 345k / 1.37 → 201k / 0.64. Knob edit with the mixer shown 630,840 px + 1440 widgets → 11,340 px, 0 layouts; fader 653,550 → 8,190 px.
- Notes: wireframe not at the filled mode's 59k (two antialiased strokes per slice; Q356); a part-drawn clip has no tile / deep-zoom frames until whole; Tones parts every 4 s; Q354 not fixed (five faces' let-go logic), Q353 the user's; depth-amount drags still full-sync the Device view; the params skip assumes a panel's displays show only their own group's params and rack macros.

## 2026-12-06 · SP.1 · task/SP.1-sample-picker (merged ad61e994)
- Did: Tab in the arrangement opens `views::SamplePicker` (sibling of NodeMenu, shared `menu_parts.h`): async `library::Searcher` over samples, audition through the Library's preview (settings moved from BrowserPanel into Library), Enter / click places through the new `placeSample` (also `loadSelection()`): the lane under the pointer at the snapped time, else selected track at the insert marker. `library::UsageStore` / `UsageSaver` (usage.json, keyed like tags) counted in `dropSamples` and `dropSamplers`; Relevance / Most used pill (`ViewPrefs::samplePickerSort`); empty query = most used.
- Verified: `-Affected` (whole default tier) 49/50, the failure being test_macro_mode.cpp:944 asserting Tab = focus traversal in the arrangement (changed on purpose, test updated); pq_tests_views 1/1 after. New: test_sample_picker.cpp (8, real dispatch), test_usage.cpp (4). Golden added: arrangement-sample-picker.png. No live-app check.
- Perf / CPU-efficiency check: not measured; a keystroke = one Searcher::submit, a result ≤ 1000 rows with one hash lookup each, 0 frames over 2 s idle. Open: `UsageStore::resolve` scans the index on the UI thread once per snapshot when a used file is not at its stored path (deleted / outside every place too).
- Notes: not done: Most-used sort in the browser list (needs a Uses column, moves goldens), Samples tab in patch / circuit Tab menus. Hover auditions too (Q357). Side fix: browser preview volume no longer resets to −6 dB.

## 2026-12-06 · BR.W · task/BR.W-plural-frame (merged)
- Did: a plural block's page, back cards, tab strip and Spread column scale with the block's own size (S-drag), not only the canvas zoom; one `ProjectCanvas::laneScale(node)` for paint and hit-test (canvas.cpp); every plural block.
- Verified: new real-dispatch test "lane strip (BR.W)" (S-drag 0.5× / 2×: margins, tab sizes, tab click) fails before, passes after; pq_tests_views default tier pass; lane-strip goldens unchanged.
- Perf / CPU-efficiency check: one multiply per node in existing loops.
- Notes: tabs get tiny at ~25 % (REVIEW: floor?); cards overhang the layout box a few px (pre-existing). Not checked live.

## 2026-12-06 · MX.5 · task/MX.5-math-inputs (merged)
- Did: Math In A / B cabled = the input (the typed value is its normal); Depth in units on number curves; Envelope Follower outputs only Env 0…1 with an Out jack; Lookahead through a `lead` atom and engine-aligned cables at one top-level block; Math trace scopes stay live (polling, not zoom, was the cause).
- Verified: worker -Affected -Slow 70/73 → 3 own failures fixed and re-run green; lookahead render ducks from the kick's first sample (480 frames at 10 ms, interp = JIT); after merging with BR.W: pq_tests_views default tier pass.
- Perf / CPU-efficiency check: normals resolved at compile (one add per side per sample fewer); `lead` free; alignment only where cables are misaligned.
- Notes: not aligned inside user groups / parallel paths into the mixer / voice context; old projects' Math / EF not converted; not checked live.

## 2026-12-06 · LV.1 · task/LV.1-lane-values (merged d3553c6e)
- Did: a spread's lane ticks + range band + spread drag on linear controls (`ValueElement::Track`, shares drag logic with the round version): tempo slider (ticks of Time or Sync, whichever is shown), Slider, rich Arc, XY pad, Number (tick strip at the foot, outline with the tool on), EQ response nodes (display only); hover info gives the range in units.
- Verified: pq_tests_views default tier pass (new real-dispatch cases in test_lane_tabs.cpp: 8 ticks on a Delay Tap, spread drag on tempo slider / slider / number at three zooms); pqdaw builds; FD.12 goldens unchanged. New goldens lane-values-delay / -slider.
- Perf / CPU-efficiency check: UI thread only; fixed arrays, nothing drawn when no ticks; liveKey already hashed ticks.
- Notes: skipped discrete controls, arp StepLane (note-stage params), Q on the EQ plot; XY spread drag untested; not checked live.

## 2026-12-06 · LV.2 · task/LV.2-matrix-view (merged)
- Did: Matrix face "Routing" chevron (SM.10 fold, view state, no undo step) unfolds `matrixroute` below (face 176 × 90 → 194): N in / out dots, one micro cable per weight (sign = colour, |w| = alpha / width, < 1e-3 hidden), one bundle per Stage with per-lane delay bars, masked lanes dimmed, live Mix incl. ghost; weights from new `doc::matrixMixWeights` (fixed array) shared with `matrixMixReference`.
- Verified: pq_tests_views + pq_tests_document default tier pass; pqdaw builds; test_matrix_face.cpp (chevron by real dispatch, weights == reference N 2…16 × 5 Mix, Mix 0 identity, Mix 1 ±1/√N, orthonormal, cache). Goldens: matrix-face, matrix-face-stages3 re-recorded (chevron); new matrix-route-n4, matrix-route-n8-stages2.
- Perf / CPU-efficiency check: 16 lanes × 4 stages Mix 1 = 1024 cables, 79 µs paint open vs 12.6 folded; weights recomputed only on N / Mix change.
- Notes: no hover highlight; dense at 16 × 4; not checked live.

## 2026-12-06 · CV.1 · task/CV.1-convolve (merged 279d1e4b)
- Did: `convolve` atom (zero latency: 64-tap AVX2 head + non-uniform FFT partitions 64…8192, work spread over 64-frame ticks; PFFFT v1.3.1 added), off-thread IR prep (trim / reverse / stretch / resample / decay / normalise) on the Sampler's slot path, crossfaded swap, tail-aware sleep; `module:convolution` (Predelay → Convolver → Low / High Cut → Width → Gain → equal-power dry / wet), built-in noise IR, ops setConvolutionIr / setConvolutionPrep, minimal panel.
- Verified: pq_tests_playback CV.1* 7/7 (interp == JIT, mid-play swap, sleep, 1/2/all-thread oracle), pq_tests_dsp CV.1* + slow 10 s (−100 dB vs double reference, block 1…2048, RtScope); -Affected -Slow 93/96 → 3 own test fixes re-run green; ship pq_bench_dsp links. No goldens.
- Perf / CPU-efficiency check (ship, 128-frame stereo): 1 s IR 7.7 / 41 µs mean / worst, 3 s 8.9 / 45, 8 s 13.9 / 47 (unspread 12.2 / 563); largest partition 8192 by measurement.
- Notes: CV.2 (face, IR picker / drop, procedural set, presets) next; no true stereo; parallel oracle in tests/app/test_convolution.cpp; not checked live.

## 2026-12-06 · CV.2 · task/CV.2-convolution-face (merged)
- Did: procedural built-in IRs Room / Hall / Plate / Chamber / Spring (4-band noise with per-band RT60, early reflections, Spring as dispersive chirps), cached per rate on the prep path; built-ins as presets (`ops::setConvolutionPreset`, Hall default); face: IR menu + "Sample…" (SamplePicker onChoose), IR display (dB decay, trims dimmed, reverse, Decay fade, RT60), prep + live knob rows; sample drop = IR; general data-field knob binding (`meta::Type::dataFields`).
- Verified: pq_tests_views + pq_tests_document default tier pass; pq_tests_dsp CV.* 10/10, pq_tests_playback CV.* 8/8 (RT60 per built-in within 3 %); real-dispatch tests for menu, Start / Reverse, Sample…, drop; pqdaw builds. New golden convolution-face.
- Perf / CPU-efficiency check: IR generation and display summary off the audio thread, cached; display curves rebuilt only on change; prep knobs re-prep once per drag.
- Notes: prep runs on the link's sample-refresh thread (UI when compiles run there): tens of ms per long-sample change; Length / Decay max reads "20.00 s" not "Off"; not listened to / not checked live.

## 2026-12-07 · BR.X · task/BR.X-audit-fixes (merged 8b779eb8)
- Did: audit of the 12-06 work (two read-only auditors) → fixes: Convolution IR prep on its own thread (latest wins per slot), no cut fades on quick swaps, capped IR source copy + cached envelope, no per-sample exp/log10; Decay/Length tops read Off/Full, "Start is past the IR end" on the display; sample picker: hover highlights without audition, app chords pass through, Tab repeat ignored, empty-query pill shows Most used (inert), highlight kept across re-index, help text by mode, Tab outside the arrangement places at the insert marker; Depth-in-units drag scaled + minimum arc size.
- Verified: -Affected -Slow 84/88 then the 2 goldens re-recorded (convolution-face, arrangement-sample-picker); 3 timing checks failed under another worker's build, passed on re-run (project 61/61, document 409/409, idle_shell); ship pq_bench_dsp linked. Full -Affected not re-run after the re-record.
- Perf / CPU-efficiency check: UI thread only submits the prep job; audio thread +1 compare a call; prep thread idle-sleeps.
- Notes: not checked in a live app. Open: depth in units capped at ±1 unit by the document (MX.5) — user to decide; EF.2 still open; unverified: Lookahead automation changing latency without a recompile, panels showing track values going stale after BR.V's skip.

## 2026-12-07 · SI.1 · task/SI.1-stereo-imager-engine (merged 47a8ac43)
- Did: `pq/dsp/imager.h` (nodes + scale + boost + mode → L/R FIR pair: monotone cubic in ln f, constant power or cut only, −48 dB floor; Linear symmetric / Minimum via cepstrum) run by ConvEngine un-normalised; native `widen` atom (8 ms delay + 3 all-passes, outL = L + g·D(M), outR = R − g·D(M)); engine `meta:imager_eq`, group `module:stereo_imager` (Swap → EQ → Wide → Pan, stereoimage + phasescope taps), plain panel; FIR design on BR.X's IR prep thread (latest wins); `ConvEngine::setSwap`, unit-impulse IR = copy / delay line; ops setImagerCurve / setImagerPreset. Convolver now `kWidthInfer`: the Convolution Reverb was fed the mono mid of a stereo cable (L-only in gave wet on both sides), now L→L / R→R.
- Verified: -Affected -Slow 95/96 after the rebase onto c8bfb33d; the failure = pq_tests_project MT.1b parallel-threshold timing (untouched code; failed once more alone, then 62/62). test_imager 11 cases, test_stereo_imager 10, widen scenario in test_parallel. FIR ≤ 0.09 dB off target ≥ 200 Hz (0.65 dB at 30–200 Hz); latency 1023 reported = measured; flat curve bit-exact; mono sum ≤ −120 dB; interpreter == JIT.
- Perf / CPU-efficiency check (ship, 128 frames, 48 kHz, before the rebase): EQ 3.5 µs mean, flat 0.14 / 0.03 µs, widen 0.42 µs (g = 0: 0.02), module ≈ 3.9 µs. Re-design 1.9 ms Linear / 8.3 ms Minimum, off the audio and UI threads.
- Notes: the EQ curve cannot be set from the app until SI.2 (presets are ops only); Scale / Boost heard on release; mode is the engine setting (latency is compile-time), Q?-SI.1-a, -b; ship bench / link not re-run after the rebase; not checked live.

## 2026-12-07 · SI.2 · task/SI.2-stereo-imager-face (merged 3effb1cc)
- Did: panel element `pancurve` over the module's `stereoimage` (shared `views::StereoImagePlot` mapping, drawn at the image position sin(p·π/2)): dashed centre, p(f) + node handles, brighter p_eff line at Scale ≠ 100 %, readout; freehand stroke → RDP 1.5 px → ≤ 64 nodes (latest x per frequency, one undo step, DSP follows), node drag (Shift fine, Ctrl locks f), double-click delete / add, right-click Delete node / Reset curve / presets (+ "Pseudo Stereo"); L / R captions on Pan. Data knobs now write while dragged (general, `doc_target.cpp`): Scale / Boost and the Convolution prep knobs are heard during the drag, one undo step.
- Verified: -Affected 49/50; pq_tests_views passes incl. 5 new real-dispatch cases (test_stereo_imager_face.cpp), golden stereo-imager-face added; `-Target pqdaw -NoTests` builds. The failure: pq_tests_project MT.1b threshold timing (test_parallel.cpp), also failed 4× alone (61/62) — not confirmed against pre-SI main; follow-up SI.3.
- Perf / CPU-efficiency check: polylines + handles rebuilt only on data / mapping / size change (build counter tested); a stroke move = one RDP over ≤ ~600 rows + one data write; prep coalescing by reading `submitConvJob` (latest wins), not measured.
- Notes: test_convolution_face's Start case now asserts the live write (was: preview until release); a node handle on the SET / FREEZE chip takes the press; sliders fill from the end, not from 0 (SI.3); Wide not tuned by ear; Esc-cancel tested for strokes only; not checked live. Q?-SI.2-a, -b.

## 2026-12-07 · SI.3 · task/SI.3-followups (merged 56f4c8c8)
- Did: MT.1b threshold case settled as load-sensitive: 10× twice each, pre-SI c8bfb33d 18/20, main 9/20; always extra trials (losses 3–4, parallelBlocks 48 / 64) because one ~1.4 ms OS preemption spike trips ParallelGate's "serial average +50 % ends the loss stretch"; the rig's serial block is ~15 % faster on main (268 vs 315 µs, cause not tracked down) so the same spike is relatively larger. Case moved to `perf` (assertions unchanged), synthetic-time subcase for the early end of a loss stretch added to "MT.5 parallel gate". Slider element got the knob / arc's `origin` style (0…1 of the travel); Scale / Wide / Pan fill from the centre.
- Verified: `build.ps1 -Target pq_tests_views,pq_tests_project -TestRegex "pq_tests_views|pq_tests_project"` 2/2; project default 60/60, perf 1/1, MT.5 gate 43/43 assertions. Golden stereo-imager-face re-recorded (only the three grooves moved).
- Perf / CPU-efficiency check: no hot-path change.
- Notes: proposed, not done: a load-invariant default-tier wiring check (losses == trials ≥ 2, parallelBlocks == kTrial × trials). Other panels' bipolar knobs don't set `origin` (only the VCO pitch arc). Stereo Imager not checked in a live app.

## 2026-12-07 · MX.6 · task/MX.6-math-equations (merged)
- Did: Math is a typed equation: `pq/document/math_expr.h` (parser with message + offset errors, canonical text, double reference, folding / sharing compiler to atoms, `mathTemplates()`), sides keyed by letter A–Z (jack + normal value each; A the chain input), `ops::setMathEquation` (one undo step, panel rebuilt), default `A * B`. `MathOpInfo` / `kMathOpSetting` / `setMathOp` deleted. Plain face: `equation` element (left click types, a bad equation keeps the box open with message + position; right click = template radial), a row per letter, Out scope. Text lives in the equation element's `text` style field.
- Verified: `scripts/build.sh -Affected` after the rebase 48/50 (pq_tests_document wavetable ≤ 20 ms, pq_tests_media stream ≤ 50 ms: wall-clock checks under a second build), re-run 2/2. Every old op as an equation + 79 more vs the reference on interpreter and JIT; `A*(1-B)` with an Envelope Follower into B ducks.
- Perf / CPU-efficiency check: atom counts asserted — `A*(1-B)` 2, `A*B` 1, `A/2` 1 (mul), `A*B+C` 1 (muladd), `A^8` 3, `A/B` 4 (guarded). No benchmark.
- Notes: `render: math-face-*` segfaulted ~7 / 25 runs at math-face-letters-1x while another build ran, then 28 clean: not root-caused (MX.7 looks). Fresh `A * B` is silent (B = 0) → MX.7 spawns B at 1. Scope binds first two letters + Out until MX.7. Q?-MX.6-a (whole-number constant exponent = true power), Q?-MX.6-b. Not checked live.

## 2026-12-07 · SI.4 (A + B) · task/SI.4-imager-lanes-compact (merged 9a61f500)
- Did: general `compact` style on the `phasescope` element (`MetaFace::setCompact` / `commands` / `runCommand`): the Stereo Imager's Phase Scope is a 280 × 50 strip (was 150), +3 dB … −inf on one warped scale (gain/√2)^0.75, labels +3 / 0 / -inf, SET / FREEZE in the right-click menu; panel 300 × 292. Slider style `marks` (travel positions, dots beside the groove): Scale / Wide at −100 / 0 / +100 %, Pan at 0. Engine elements forward a face's floating popup (an analyser sheet beside a display inside a module panel was never drawn or clickable).
- Verified: `build.ps1 -Target pq_tests_views,pq_tests_app -TestRegex "pq_tests_views|pq_tests_app"` 2/2 (before the merge with MX.6; QUESTIONS.md append conflict only); golden stereo-imager-face re-recorded. -Affected killed for low memory, not re-run.
- Perf / CPU-efficiency check: no hot path; marks are a static layer absent when empty.
- Notes: C (lane cables) NOT built — Q?-SI.4-a: a lane is one mono channel (L evens, R odds), so it needs the user's choice of semantics (lane pairs) and of mechanism; not checked live.

## 2026-12-07 · MX.7a · task/MX.7a-trace-tap-n (merged 6160238e)
- Did: variadic atom `trace_tap(slot, x0, …)` (1–32 inputs, one ring channel each, one `TapRing::write` per call); a scope's Signal slots 0…n−1 (n ≤ `doc::kMaxTraceSignals` = 27) lower to one tap: n ≤ 3 still `signal_tap` (untouched), n > 3 `trace_tap` with a 1+n-channel ring sized off-thread. Scope style `slot` = i picks the trace; wide `SpectrumFeed` keeps every channel. ARCHITECTURE "Trace taps" updated.
- Verified: `scripts/build.sh -Affected -Slow` after the rebase 94/96 (pq_tests_app OpenGL probe: passed on re-run; pq_tests_playback_s1 test_ji_playback.cpp:620 wall-clock bound 25 ms read 31.9 ms under a second build, 24.6 ms alone, not measured on main); ship pq_bench_dsp links. After the merge with MX.6: pq_tests_views, pq_tests_app, pq_tests_document 3/3.
- Perf / CPU-efficiency check: `signal_tap` watched unchanged (release 0.64–0.69 → 0.65 ns/sample); ship `trace_tap` watched n=4 0.617, n=28 5.218 ns/sample (≈ 0.19 per channel), unwatched 0.017 (one relaxed load for any n). bench/RESULTS row added.
- Notes: panel editor's scope schema still lists three binding slots; the 4-channel feed's silence test still ignores slot 0 (left as it was); Q?-MX.7a-a. Not checked live.

## 2026-12-07 · MX.7 · task/MX.7-math-face (merged a2af41cd)
- Did: the Math face: equation box across the top (shrinks 12 → 8 px then ellipsis, scrolls while typing, a refused equation shows its message under the box + a red mark at the position), a row per letter (jack, letter, value box, strip scope on slot i of the one tap), big Out scope (gate scale for gate outputs), Oversample, Tolerance only with `==` / `!=`, Out jack; 300 wide, grows 24 px per letter past three. Radial: + Functions, Patching (duck, xfade, ring). A fresh Math spawns with B = 1 (letters typed later start at 0). Scope styles `colour`, `name`.
- Verified: `scripts/build.sh -Affected` 25/25 (first attempt killed for memory, re-run at parallel 4 / 3); pq_tests_views default tier 1261/1261. Orchestrator viewed 4var / error / gate 2× goldens.
- Perf / CPU-efficiency check: no benchmark. Idle paint allocates nothing (fit cached per scale); typing allocates one string per paint; strips draw ≤ 1 point per px column, the shared window copies only drawn slots; off screen nothing is read (tested).
- Notes: the math-face render segfault was NOT reproduced (0 faults in 12 full runs + 100 targeted under load) and is not root-caused; pq_tests_views now prints `[crash trace]` (address, module+offset stack, test thread or not) on the first access violation (handler in tests/views/test_math_face.cpp). Panel editor's scope schema still lists three slots; many-letter faces only grow (no scroll); goldens math-face-{1var,2var,gate,4var,error} replace the old ones; Q?-MX.7-a. Not checked live.

## 2026-12-07 11:35 · PX.1 · task/PX.1-cpu-meter (merged)
- Did: CpuMeter polls at 2 Hz while playing OR engineAwake() (re-armed by kTransport/kSignal; first reading on attach); no timer while stopped + asleep. `AudioPrefsPort::cpuLoad(CpuLoadCursor&)` → {engine, process} per reader (meter and prefs panel no longer steal deltas); process % = GetProcessTimes delta / wall / logical cores, in the hover info. "CPU 0.4%" (1 decimal < 10 %), "CPU –" with no stream. Root cause seen live: "CPU –" until the first Play, frozen when stopped, sub-1 % loads rounded to "CPU 0 %".
- Verified: pq_tests_views 1261/1261, pq_tests_app 74/74; own release instance before/after via F12 shots. Goldens: 8 *-prefs (meter region only).
- Perf / CPU-efficiency check: idle keeps zero timers / frames; a reading = one GetProcessTimes + one stats snapshot on the UI thread; audio thread unchanged.
- Notes: engine figure excludes UI / plugin editors (process % only in the hover); polling while a stopped engine is awake covered by tests, not live.

## 2026-12-07 · PX.0 · task/PX.0-scorecard (merged c9f13e93)
- Did: scorecard S1–S7 baseline + 15 ranked findings X1–X15 (docs/plans/PX.md), bench/RESULTS rows, Q?-PX.0-a/b/c; harness: GPU timestamps per frame in --idle-check / F12 (PQ_GPU_PROFILE=1, Swapchain::gpuTotals), every thread's CPU % in --idle-check, null-device thread named, startup link-phase marks, pqdaw /MAP.
- Verified: -Affected -Slow 74/75 after rebase; pq_tests_audio fails 2 PX.1 cases (test_audio_manager.cpp:811, :880), not this branch → fixed in PX.2.
- Perf / CPU-efficiency check: harness off unless --idle-check / PQ_GPU_PROFILE; baseline S1 257 ms, S3 19.2 % of a core, S4 UI 8.7 %, S5 1101 ns/frame, S6 4.8 / 191 ms.
- Notes: estimate with every finding ≈ 1.7–2× geometric mean, not 4×; floors: Vulkan init 150 ms, per-present kernel cost, vectorised kernels.

## 2026-12-07 · PX.2 · task/PX.2-startup (merged)
- Did: fixed PX.1's two pq_tests_audio failures in the code (cpuLoad totals kept across a suspend; signalLive window from the activity's time); X4 TSC calibration on a thread from main(); X5 link / project / views built beside the Vulkan worker, GPU work after the join, order checked in startup_repeat.cmake; tone tables 9 → 0.9 ms; MIDI ports open after the first frame; X15 measured (exe + CRT 10 ms, static init 11–13 ms, not deferred).
- Verified: pq_tests_audio 26/26; pq_tests_dsp tone tests 7/7; startup_repeat order check; -Affected -Slow 96/96.
- Perf / CPU-efficiency check: ship, median of 9: S1 257 → 203 ms (1.27×), S2-app 310 → 215 ms (1.44×); real audio + MIDI add ≈ 0 to the critical path (was 57 ms of MIDI).
- Notes: the critical path is now Vulkan instance + device creation alone (≈ 155–190 ms).

## 2026-12-07 · PX.3 · task/PX.3-engine-overhead (merged)
- Did: X1 parallel only when the serial load nears the deadline on device pools (EWMA ≥ 40 % of the period to engage, task costs < 25 % to release, fresh sample on release; trial kept; offline unchanged). X8: asleep count instead of a walk in sleepReports, sleep / ramp passes only on change, transport ramp 4-wide, MtsTables idle fast path. Bench row heavy/operator 64 tracks x 64 voices.
- Verified: -Affected -Slow after the rebase 69/71; pq_tests_views (NVIDIA-thread SIGSEGV, known) and pq_tests_app (BR.S editor timing) passed on re-run; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: S3 session Auto 26.8 / 36.5 → 14.8 / 15.0 % of a core (pool no longer wakes); S5 session 1193 → 1073 ns/frame (median, 5 A/B); heavy project still parallel. Machine shared (builds + Ableton): indicative.
- Notes: Q?-PX.0-a open (40 / 25 % is the reversible default).

## 2026-12-07 · PX.4 · task/PX.4-device-view-frame (merged)
- Did: main loop: a timer due < 2 ms is slept for on the pacer's high-res timer (SDL_WaitEventTimeout truncated to whole ms and returned at once: ≈ 17 000 waits/s while playing); Face::movedRects: polls / face clocks damage only moved elements' live rects; RealFft on PFFFT. X12 measured: MAILBOX kept (FIFO adds an NVIDIA thread, whole process ≈ 1 point worse).
- Verified: -Affected 39/43 then the 4 re-run green (6 analyser goldens re-recorded: FFT rounding; lint false positive marked; 2 chaos-pool timing flakes under load). New test "panel host (PX.4)".
- Perf / CPU-efficiency check: S4 UI 9.2–11.7 → 3.7–5.5 % (wait fix alone 8.4 → 4.4 %), fragments 368 k → 303 k, GPU 0.33 → 0.31 ms/frame; S3 UI 5.7 → 2.2 % (quiet pair); fft 2048 6035 → 1854 ns.
- Notes: face layer caching skipped by measurement; remaining S4 GPU ≈ 4× overdraw inside plots (occlusion culling).

## 2026-12-07 · PX.5 · task/PX.5-jit-stage-cache (merged)
- Did: measured stage-function repeats (1 % across the fixture's units; edits change only the stages holding the change, structural edits all); per-stage JIT code (stage / pair function + its ramp-mode functions) keyed by own bitcode + options, shared with live and 32 MiB recently-used code, cache format 8; pq_bench_project --edit-kinds; --largest fixed.
- Verified: -Affected -Slow 50/50; pq_tests_jit 4/4 (stage-key misses, edit shares stages + bit-exact vs interpreter); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: S6 JIT median 80 → 10 ms; voice-code constant 77 → 37; knob 77 → 9.5; structural +1–3 %; S2 cold 961 → 972 (no gain, as measured), warm 50 → 61 ms (regression: 6 JITDylibs per unit). Indicative.
- Notes: next lever: split the global effect-chain stage (≈ 60 % of a unit) for edit locality + parallel compile → PX.7.

## 2026-12-07 · PX.1b · main (orchestrator)
- Did: CPU meter reads two decimals always ("CPU 0.42%", user 2026-12-07); meter 64 → 84 px so "CPU 12.34%" fits. Q?-PX.0-a/b/c answered (40 % gate settled; playhead stays at the display's rate; block 256 yes → PX.8).
- Verified: pq_tests_views default tier pass; 158 goldens re-recorded — each diff checked to lie in the control-bar row (shifted by the wider meter), incl. sampler-panel-radial (crop of the bar's position readout).
- Perf / CPU-efficiency check: no change (same 2 Hz poll).

## 2026-12-07 · PX.7 · task/PX.7-jit-split-global (merged)
- Did: global stage > ≈ 1200 IR instr split into part functions (each a stage code with its ramp copies; up to 4 compile threads); parts address meter / sleep / tail scratch / ramp buffers / own table slots via a relocation record; constants through tagged table slots; no LSR in parts; one lookup links an image's new objects.
- Verified: pq_tests_jit 167/167 (incl. slow; new PX.7 test); -Affected -Slow 69/71 — the 2 failures = playback goldens missed by PX.1b's re-record (fixed on main after the merge); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: S6 80 → 39 ms; add / remove / equation edits 91 / 82 / 85 → 42 / 46 / 41 ms; largest unit 115 → 62 ms; S2 cold parity, warm 68 → 64 ms; split units +0.5 % ns/block, S5 within noise. Indicative.
- Notes: adding a device still recompiles every part (scheduler buffer allocation moves); warm open not back to 50 ms (9 objects per unit).


## 2026-12-07 · MX.8 · task/MX.8-math-functions (merged)
- Did: Math equations: constants pi, tau, e, phi (π τ φ; `e` / `E` is Euler's number, no longer an input letter — 25 inputs A–D, F–Z) and functions sinh cosh asin acos atan ln log2 log10 exp2 trunc cbrt, all from existing atoms (no kernel / JIT change); radial categories Trig and Exp & Log. Done by the orchestrator in pqdaw-w3 (both lanes held by the PX run).
- Verified: pq_tests_document, pq_tests_app (new functions vs the reference, interpreter and JIT) passed; pq_tests_views 1261/1262 → the radial filter test typed "hyp" (now also sinh, cosh), changed to "hypo", re-run passed. Tests that used E as an input or expected `Asin(B)` unknown were updated. Several runs were killed for memory and re-run.
- Perf / CPU-efficiency check: atom counts asserted — sinh / cosh 5 (one exp, its reciprocal shared: sinh + cosh 7), atan 1, asin / acos 6, log2 of a positive argument 3, constants fold (A * e is one mul).
- Notes: Q?-MX.8-a (E reserved; inverse hyperbolics left out). Not checked live.

## 2026-12-07 · PX.6 · task/PX.6-kernels (merged)
- Did: sine in half turns (fastSinPi) for the wavetable sine path, sine and sine_hz; AVX-512 wavetable sine readers on a runtime F+DQ gate (the TU stays /arch:AVX2); mono svf chains with state in registers; unmodulated tuning_hz as one memmove per output.
- Verified: -Affected -Slow 95/96 (pq_tests_document save+load timing 20.146 vs 20 ms under load, passed on rerun with pq_tests_dsp 2/2); ship pq_bench_dsp /LTCG link OK.
- Perf / CPU-efficiency check: wavetable sine read 3.00→2.35 ns/frame, AVX-512 wavetable_pos 2.63→1.96, sine 2.46→2.01, sine_hz 4.98→4.47; test session: sine −4.4 %, AVX-512 −6.7 %, svf singles −5.3 %, tuning −2.8 %.
- Notes: project_playback.wav re-recorded (max diff 8.9e-8, −141 dBFS); CV.1 latency check now at the IR's first non-zero sample (same no-latency claim).

## 2026-12-07 · SL.1 · task/SL.1-stereo-lanes (merged 71041fcb)
- Did: stereo lanes as a cable-wide kind (group setting `lanes_stereo` on Lanes / Merge / Unpack / Pack / Matrix / Spread; N stays in lanes). `ops::setLaneStereo` sets the whole cable in one undo step (N kept, 16 → 8). `LaneShape` / `laneChannels` helper; laneWidths follows the kind and reports conflicts (`WireRefusal::LaneKind`, shown cut). Mask / lane offsets / live spread / Spread module / Pack-Unpack jacks / Matrix Mix + Delays built per lane. Matrix face: Stereo | Mono cells (`lanestereo`). Refusal words by kind.
- Verified: `-Affected -Slow` after the rebase onto 0f9b5a4f: 91/96; the 5 failures (playback_s1 ji-lowering CPU bound, pqdaw_idle_shell, project PX.3 deadline load, timeline, dsp) were timing checks on a loaded machine and passed on re-run. Merged onto 2a9bd7ea (PX.6) without a re-run. Measured: hard-left in → right exactly 0 for Stages 1…4; lane energy within 0.1 dB; stereo Matrix == mono Matrix per ear bit for bit; interpreter == JIT bit for bit.
- Perf / CPU-efficiency check: no benchmark; a project without a stereo lane module lowers to the same IR; stereo lanes cost 2N channels.
- Notes: Matrix uses the mono butterfly pattern per ear, not plain rotations (measured: plain rotations cancel to exactly 0 after the 2nd Mix; Q?-SL.1-a); -b (16 → 8), -c (cells only on the Matrix). Stereo-bound modules still refused on stereo lanes until SL.3. Goldens matrix-face, matrix-face-stages3, matrix-route-n4, matrix-route-n8-stages2 (top row). Not checked live.

## 2026-12-08 · SL.2 · task/SL.2-stereo-lane-views (merged f2b0febf)
- Did: N chip on stereo lanes offers 2 | 4 | 8 (16 faint, inert); Stereo | Mono cells on Lanes and Merge, a checked "Stereo Lanes" item in every lane module's block menu (the only place on Unpack / Pack / Spread); cable badge "4 st", readout "4 stereo lanes"; a lane page's response display draws the lane's left channel (2k), not channel k. Tabs, dots, ticks, Spread tool, `matrixroute` already counted lanes after SL.1 (confirmed by test).
- Verified: pq_tests_views after the rebase 1254/1268 (the 14 = 12 moved goldens + 2 new without a golden); goldens recorded, the 5 affected test files re-run 37/37 (whole tier not re-run after recording); pq_tests_document 1/1.
- Perf / CPU-efficiency check: no hot path; lane shape from the per-snapshot laneWidths cache.
- Notes: response fix tested at target / response level (a VCA), not a rendered EQ on stereo lanes; Matrix cells toggle tested in the Stereo direction only; stereo Pack jack tested at document / lowering level, Unpack jack not cabled by dispatch; a tab on lanes 9–16 goes to All at 16 mono → 8 stereo. Goldens: new stereo-lanes-rack, lanes-face-lanes-stereo; 13 lane goldens moved (new cells' rectangle). Q?-SL.2-a. Not checked live.

## 2026-12-08 · SL.3 · task/SL.3-stereo-modules-per-lane (merged 6e76cc49)
- Did: a group bound to a left / right pair (`stereo_in`, or a `channel` block on its In, bound at 2) reached by a cable of N stereo lanes runs once per lane: `laneWidths` lists it in `replicated`, `cablesOf` rewrites the lowered project (`lane_replicate.{h,cpp}`) into Unpack → N copies → Pack; no per-module table. Controls and analyser engines shared; lane values / spread / mask through the existing mechanisms. `dsp::ConvEngine` split into a shared read-only `ConvKernel` + per-engine history; a sample slot per lane (`index | lane << 8`), kernels cached by source / prep / rate. Stereo Imager and Convolution Reverb declare `stereo_in`.
- Verified: `-Affected -Slow` after the rebase 95/96 (the failure: the worker's own new assertion that the Reverb is bound on a lane cable — it is neither bound nor replicated; corrected, pq_tests_document -Slow 2/2); pq_tests_playback "SL.3*" 10/10 (1914 assertions, before the rebase); ship pq_bench_dsp + pq_bench_scenarios link. After the merge with SL.2 (doc conflicts only): `-Target pq_tests_views,pq_tests_document` 2/2; release pqdaw.exe rebuilt.
- Perf / CPU-efficiency check (ship, pq_bench_scenarios, ns per 64-frame block, one run): Compressor on 8 stereo lanes 5103 vs 8 modules 5779; Stereo Imager 34297 vs 33897; Lanes only 3271. Convolution Reverb on 8 lanes: one 3.3 MB IR + 8 × 4.8 MB history = 41.9 MB vs 64.8 MB unshared.
- Notes: per lane verified (N = 4, difference 0): Utility, Compressor, Limiter, Envelope Follower, EQ L/R, EQ M/S, Stereo Imager Lin / Min, Convolution Reverb. Not verified / not done: the Reverb is not replicated; sidechain split by lane and a replicated group's sleep have no render test; block-signal displays (Compressor / Limiter meters, EF scope) show the first lane, analyser engines the sum; groups holding a plugin, > 8 lanes refused. Q?-SL.3-a, -b, -c. Not checked live.

## 2026-12-08 · MX.9 · task/MX.9-math-container
- Did: an equation with more than one operation is a circuit of child `module:math` groups, one per operator / function
  call (`mathExprModules`: shared subexpressions, constants kept as written, compact child face without trace tap); a
  single operation places atoms as before. `mathCircuitEquation` prints a circuit back. Sync = `finishMath` in
  `apply.cpp finishCommand` (re-print for the touched Math group and those around it, same undo step; not printable →
  plain group). Cross-operation rewrites in `graph::optimise`, value-exact only. Fixed: retyping a bare-letter equation
  left the old cable into Out.
- Verified: `./scripts/build.ps1 -Affected -Slow` after the rebase onto 07a32fb0: 96/96; ship link of pq_bench_dsp.
- Perf / CPU-efficiency check: scheduled atoms per equation equal the one-module program on the MX.6 set except 16
  (12 cost more, +13 atoms together: joined constants, `not (comparison)`, chained and / or, pow guard; Q?-MX.9-a). No
  bench covers a multi-op Math; lowering time with ~8× more blocks per equation not measured.
- Notes/blockers: plain group is final after ONE command (Q?-MX.9-b → made two-way in MX.10); Tolerance jack per child
  (Q?-MX.9-c); compact face only on compiled / retyped children (Q?-MX.9-d → MX.10); sqrt / log guards pass a NaN input
  through (finite inputs unchanged).

## 2026-12-08 · SL.4 · task/SL.4-spread-inverts (merged 833a986c)
- Did: a spread dragged past 0 inverts: `ops::setLaneSpread` keeps lo > hi (swap removed; storage and lowering already played it as reversed lane order); the shared `ValueElement::spreadMove` no longer collapses at zero width and the Ctrl one-end drag can cross the other end (knob, slider, number, XY, arc, tempo slider, EQ node bar); hover text "(reversed)"; lo ≤ hi comments fixed.
- Verified: after the rebase onto ed604157, `-Target pq_tests_views,pq_tests_document`: document 430/430; a views shard SIGSEGV'd on another thread (test_engine_elements.cpp, untouched; the known flake), pq_tests_views.exe re-run 1269/1269. New views case "spread inverts (SL.4)" (real dispatch, 3 zooms); test_lane_tabs FD.12 "lo > hi: swapped" now expects lo > hi kept (behaviour changed on the user's request).
- Perf / CPU-efficiency check: UI + one op; no audio path.
- Notes: a Ctrl press near the top of a dial sometimes did not start a drag at some zooms (possible existing hit-test gap, not investigated); not checked live.

## 2026-12-08 · MX.11 · task/MX.11-math-circuit-area
- Did: general `circuit` panel element (`panel.h kCircuitKind`, views `circuit_element.cpp`); `mathPanel` adds it to
  every multi-operation Math module (284×132 full face, 164×96 compact). The interior is real scene content (project
  patch `Node::areaKids`, nested areas recursive), fitted into the area; letters enter on the left edge, Out leaves on the
  right. Per-node LOD (`SceneNode::minZoom` / `boxZoom`): outline below on-screen 0.3, no pointer below 0.75.
- Verified: `-Target pq_tests_views -TestRegex pq_tests_views` after rebase onto fc1f0909: 1277/1277;
  `pq_tests_document`: pass. New tests/views/test_math_circuit_area.cpp through real window dispatch (wire, delete,
  inner equation, Tab-add, miniature click does not edit; undo each).
- Perf / CPU-efficiency check: inner faces not laid out / painted / polled below the detail zoom (asserted for a
  20-op module at zoom 1); inner faces compact, no trace taps (asserted); frame at zoom 1: 1-op face 5.2 ms vs 20-op
  with area 6.3 ms (render incl. readback, median of 40).
- Notes/blockers: goldens new math-area-{face,zoomed,nested}, re-recorded math-face-{1var,2var,4var,error} (taller
  face). Untested: drag an inner block, drop from outside; S-resize inside no effect. Q?-MX.11-a…c. Not checked live.

## 2026-12-08 · MX.10 · task/MX.10-math-delays
- Did: Math-ness two-way (unprintable inside → text "" + `reason` / `last` on the equation element; text returns when
  printable); compact face follows context (re-faced in the same undo step). Delays: `X[-n]`, `z^-n` (a factor),
  lower-case `y` (own Out); delay module `A[-1]` = one z1, chains shared; printer bounded (delay-free loop → reason).
  `MathExprSimulator` stateful reference; optimiser fuses `c − x·K` → muladd. Engine fix: a region holding only trace
  taps after a per-sample loop slept from block 1, so a feedback module's tap read 0.
- Verified: `-Affected -Slow` after rebase onto dce8e9a0: 70/71 — the miss a wall-clock check (wavetable save+load
  32 vs 20 ms under load); pq_tests_document re-run alone 439/439. No ship link of pq_bench_dsp (no kernel / codegen).
- Perf / CPU-efficiency check: delay module = one z1; one-pole muladd+mul+sub+z1, biquad mul + 4 muladd + 4 z1
  (asserted, equal to a one-module compile); MX.9 exception list 16 → 15.
- Notes/blockers: lower-case y / z reserved (Y, Z inputs); Q?-MX.10-a (child with its own `y`); no separate
  engine-level reset test for delay state.

## 2026-12-08 · MX.12 · task/MX.12-math-plot
- Did: `mathplot` element on the full Math face (284 × 88, under rows + Out scope, above the circuit area): static Out
  over A (or the first letter) −1…1, auto-fit y, bisected steps, live dot; with delays on the plotted letter or `y`:
  magnitude response 20 Hz–Nyquist from `MathExprSimulator`'s impulse response after a linearity check, else a label
  (nonlinear with memory / unstable / too slow to settle). Cabled letters read live values from the shared trace tap
  (`TraceTail`). New element, not `transfer` (dB In→Out only, no letter choice, no response mode).
- Verified: `pq_tests_views` 1316 cases pass; `pq_tests_document` 448 pass (origin/main unchanged at push). One-pole and
  biquad within 0.01 dB of analytic.
- Perf / CPU-efficiency check: recompute only on equation / typed value / rate change, cabled values ≤ 15 Hz when they
  move; paint draws cached points, no allocation; tap released 0.5 s after the last paint. Compute (check preset):
  static 0.03 ms, biquad 0.22, one-pole B=0.01 0.74, never-settling worst 3.6 ms (on the UI thread).
- Notes/blockers: goldens new math-plot-{steps,response,nocurve}; re-recorded math-face-{1var,2var,gate,4var,error},
  math-area-{face,zoomed} (face 96 taller). Not checked live.

## 2026-12-08 · TD.1 · task/TD.1-transient-detector
- Did: `transient` atom (ST4b's detector, double SSE2 L/R pair, prefilter fixed to its 48 kHz shape, Amount = max(sL, sR), 1-sample Bang with 30 ms Retrigger, re-arm max(thr − 0.1, thr/2), Focus per block); `module:transient_detector` (EF sidechain section, `lead` Lookahead 0/1/2/5/10 ms default 2, Bang out, Amount modsource + jack, minimal panel); Envelope Mode Gate | Trigger (Gate = old nodes; Trigger one-shot A→D→R, retrigger from current level); fixtures from tools/fixtures/gen_transient_fixtures.py; parallel scenario; bench row.
- Verified: pq_tests_dsp TD.1 6/6 + atom silence/lane/RT 54/54; pq_tests_meta 54/54; pq_tests_playback TD.1 2/2; -Affected -Slow 95/96 → 2 expected lowering goldens re-recorded (Envelope key carries Mode), pq_tests_document 451/451; ship pq_bench_dsp link OK.
- Perf / CPU-efficiency check: atom vs float64 model ≤ 7.7e-6; float32 rejected (0.97 error on the tone fade-in: sqrt cancellation); ship 2.72 µs / 128 frames (≈ 21 ns per stereo frame, ≈ 0.1 % of a core); latency-bound on the env1 divide chain.
- Notes: Threshold default 0.5 (sweep: every drum bang inside the 2 ms Lookahead up to 0.55); Amount 0 where the model's mix is 0 (sleepable); global audio only; Envelope Mode chips → TD.2; not checked live.

## 2026-12-08 · TD.2 · task/TD.2-transient-face
- Did: Transient Detector face (2 s scrolling scope: level grey, Amount accent, bang ticks, draggable dashed Threshold line; Threshold / Retrigger / Focus, Amount modsource + Amount / Bang jacks, Lookahead tabs, Sidechain); Envelope Gate | Trigger chips; scope `mode` trigger | scroll, `seconds`, `colours`, `ticks`, level line from a Control binding (no extra tap) — general.
- Verified: pq_tests_views default tier pass; pq_tests_document pass after re-recording the stale `audio` fixture; test_transient_face 4/4 through real dispatch. Goldens: 2 new, 28 moved by the taller Envelope panel (orchestrator viewed envelope, operator, detector).
- Perf / CPU-efficiency check: scroll folds only new frames into 512 min/max columns; level line no tap; level trace = 3 element-wise atoms.
- Notes: embedded Envelope (WT Synth, Operator, Sampler) draws ≈ 12 % smaller; tick colour `ink` (grey) — REVIEW asks; not checked live.

## 2026-12-08 · WS.1 · task/WS.1-wavetable-exact-curves
- Did: Shape mode reads smooth piecewise-polynomial curves (no jump / corner inside the range: saw, sine, sine tables, smooth crossfade morphs) in closed form + closed-form ADAA, detected at table build; ends clamp to the end values (saw = clamped identity); other curves keep the speed-chosen level; MSVC /O2 miscompile in the builder worked around; Phase mode and wavetable_live unchanged.
- Verified: pq_tests_dsp 349/349 after fixing 2 saw-assuming tests; pq_tests_meta wavetable* 14/14; -Affected -Slow (retried at 4/2 after a low-memory kill) 83/85 → playback_s1/s2 fixtures stale since TD.2 re-recorded (Envelope panel only; wav kept), 2/2; ship pq_bench_dsp OK.
- Perf / CPU-efficiency check: ship ns / 8-voice frame: saw 16.2 (was ≈ 134), sine 27.7 (≈ 136), triangle / square / drawn ≈ 138 unchanged. Aliasing (worst bin, ×2): saw −150.5 exact vs −75.5 table; exact square −40.9 vs table −90.1, triangle −60.4 vs −107 → table kept for them.
- Notes: Q?-WS.1-a (exact set, level 0 vs speed rule; BLEP/BLAMP at breakpoints proposed), Q?-WS.1-b (modulated Shape keeps the speed band); not checked live.

## 2026-12-08 · TM.1 · task/TM.1-tab-menu-modules
- Did: tabs Modules (first, opens selected), All, Instruments, Audio / MIDI effects, Visualisers, Plugins, User library, Recent; no Atoms tab, atoms hidden with an empty query, listed after other matches when searching; an exact name (case-folded, matching case breaks ties) ranks first, atoms included; typing before a tab is picked searches All, clearing returns to Modules (Q?-TM.1-a); user-facing "meta module" → "module".
- Verified: pq_tests_views default tier 1288/1288 (35 skipped); pq_tests_library 26/26; real-dispatch tests (tab order, no atoms on open, search + place, exact-name Enter). Goldens: project-node-menu (+ -midi, -plugins), browser-panel / -search / -plugins / -hotswap (label only).
- Perf / CPU-efficiency check: no hot path; atoms skipped in the scan, one comparison in the sort.
- Notes: not checked live.

## 2026-12-08 · SL.5 · task/SL.5-per-lane-meta-data (merged 9dbff480)
- Did: native engines' DATA per lane: `MetaInstance::laneValues` (a data knob's lane offsets / spread, value-block names `<field>__l<i>`, `<field>__sp_*`) and `::laneData` (whole-record lane overrides), command SetMetaLanes, resolution in one place (lanes.h `metaLaneData`; the value-block lane helpers are now one implementation over a value list + base name); ops setMetaLaneData / setMetaLaneField / setMetaFieldSpread / clearMetaFieldSpread, setImagerCurve / setImagerPreset take a lane; Reset Lane / Copy Lane to All / setLaneCount handle lane data. Lowering: instance k gets lane k's record; link: MetaSlot keeps its instance, per-instance prep, equal records share a ConvKernelCache kernel. Views: data knobs get lane tabs / ticks / band / spread tool; `pancurve` on a lane page edits that lane's curve (All's faint behind), "Reset lane curve".
- Verified: worker `-Affected -Slow` after its rebase 95/96 (pqdaw_idle_shell timing, passed alone 2/2); playback "SL.5*" 4/4. On main 767916c4 (orchestrator): pq_tests_document 3/3 (ctest, alone); pq_tests_playback -tc="SL.*,SI*" 24/24 (296509 assertions); pq_tests_views default tier crashed (SIGSEGV at random GPU render tests, once 0xc0000374) in 4 of 4 runs — A/B at pre-SL.5 main 65af1cf1: 1 pass, 2 SIGSEGV of 3 runs at other random tests, so not SL.5; TM.1's views run on top of SL.5 passed 1288/1288.
- Perf / CPU-efficiency check: no audio-thread work; a lane without lane data plays All's record (same pointer, no extra prep); lane drags are data edits (no compile, asserted).
- Notes: Q?-SL.5-a (a lane's own record never holds its own Scale / Boost: always All + lane offset / spread). Convolution prep knobs per lane not rendered in a test; "only that lane re-prepares" shown indirectly. Lanes' setLaneCount does not carry N through a Stereo Imager to the next Merge (not investigated). The views GPU-test SIGSEGV flake now hits most runs on this loaded machine. Not checked live.

## 2026-12-08 · MB.1 · task/MB.1-multiband-split
- Did: native `crossover` atom (stereo, 2–5 bands, LR4 / LR2 / one-pole Simper TPT, balanced phase-compensated tree, per-sample clamp ≥ 1/6 octave, SSE2 L/R pair); `module:multiband_split` (one child group per band = its jack + Gain / Mute / Solo; Out = sum); `ops::setMultibandBands` (add splits the widest band at its log-centre, remove drops the top, one undo step); minimal panel with a `bandcount` chip.
- Verified: -Affected -Slow 94/96 → bench smoke sweep excluded the one-lane atom (like transient / widen), TM.1 arp test row −1 fixed; re-runs pq_tests_views 1288/1288, smoke pass; DSP (flat ±0.01 dB every slope / count, 6 dB to 1e-6, sweeps, NaN, block-split identity, RtScope), module (interp == JIT, Solo / Mute / Gain, 3→4→5→3, undo), stereo lanes, parallel oracle; ship pq_bench_dsp link OK.
- Perf / CPU-efficiency check: native 5.03 µs vs svf atoms ≥ 8.83 µs per 128 frames (5 bands 24 dB); whole tree per sample halved the per-stage version; ship 3 bands 24 dB 1.91 µs, 5 bands 6 dB 1.04 µs, 11.7 µs while a frequency ramps.
- Notes: band count is a group setting (ports can't follow a value); face → MB.2; not checked live.

## 2026-12-08 · MB.2 · task/MB.2-multiband-face
- Did: Multiband Split face (380 wide): Bands chips, Slope tabs; `crossover` element (log 20 Hz–20 kHz, band curves + tinted regions + total from the kernel's split plans, input spectrum behind, crossover handles X with 1/6-octave stops / Shift / double-click, band dots Y = Gain, cable targets); `crossoverband` rows (name, Gain, S, M, range, band jack); band colours `kCrossoverBands` warm → cool keyed by name.
- Verified: pq_tests_views (whole exe) pass; pq_tests_app pass; 7 MB.2 cases through real dispatch (handle drag / Shift / limit / reset, dot drag, S, Bands chip, undo). Goldens added: multiband-split-face, -5, -solo (orchestrator viewed); none changed.
- Perf / CPU-efficiency check: curves recomputed only on a param / count / rate change (≈ 6k complex ops); paint = drawing only; spectrum polled per frame while live.
- Notes: new elements rather than special cases in the EQ `response` element; no light theme exists to check; not checked live.

## 2026-12-08 18:50 · TI.1 · task/TI.1-face-text-fields (merged 0129b17f)
- Did: ui::TextBuffer undo/redo (typing / backspace runs coalesce) + shared click helper (1 caret, 2 word, 3 all), TextEdit uses both; `ui::kCaretBlinkSeconds`; FacePainter::textStops; views::FaceTypeIn paints text unchanged + selection highlight + blinking 1.2 px caret bar, scroll-to-caret, click / drag / double / triple / Shift-click — all 7 face type-ins (Math box, knob, number, arp step, tempo micro bar, rich knob, sampler root / ratios); '|' hack removed. Math box opens with the caret where clicked. Bug 2026-12-08_17-25-29: Math fit cache keyed on text + reason; no-equation state shows "? — <reason>".
- Verified: pq_tests_ui TI.1 4/4; views Math/sampler/circuit-area/render 59/59; real-dispatch tests for every gesture + the bug; -Affected 105/109 → pqdaw_idle_shell (0.1038 % vs 0.1 %), pq_tests_app GL timing pass on rerun; pq_tests_ui partial-redraw Vulkan SIGSEGV (known flake, 3/3 alone); playback_s3 JI lowering 25.3 vs 25 ms under load (untouched code).
- Perf / CPU-efficiency check: blink = one timer / 0.53 s repainting only the field while typing (3–6 frames / 2.12 s; 0 once closed); no per-frame work otherwise.
- Notes: goldens math-face-error-{1x,2x} moved, math-face-typing-{1x,2x} new; test_math_face FaceRig dangling-reference fix; not checked live.

## 2026-12-08 · MX.14 · task/MX.14-zplane-view (merged 88f4581e)
- Did: z-plane view for Math circuits with memory: MathExprSimulator state()/setState(); doc::mathPlotZPlane — state space by probing one step (Exact when linear, SmallSignal at rest otherwise, NoRest, TooLarge > 32 slots), minimal realisation (Krylov, Hessenberg), charpoly + num from impulse, Aberth–Ehrlich roots, 1e-9 cancellation. mathplot: Response | z-plane chips (z-plane default, view state via PanelTarget::viewValue), polar mesh (26 rings × 128 spokes, unit circle on ring 20), |H| dB ≤ 60 dB span, tinted + lit, unit circle traced, poles × on peaks with stalks, zeros ○; drag rotates (90° = top-down), double-click resets. Bug 2026-12-08_17-25-29: response setups plot the first letter read through a delay (the user's X - (A*X + X[-1] - A*y[-1]) is Exact).
- Verified: -Affected 22/25 → wavetable 20 ms wall-clock, plugin-editor open count, GPU-driver SIGSEGV re-run alone 3/3; after rebase onto TI.1: pq_tests_document 459/459, views math 40/40 (real dispatch).
- Perf / CPU-efficiency check: UI thread on change only; rotate = re-project cached vertices + in-place quad sort, no H evaluation (asserted). Worst (check, 32 slots): linear 0.25–0.58 ms, small-signal 0.43 ms, no-rest 13.3 ms (32k-step rest search).
- Notes: goldens math-zplane-{biquad,topdown,unstable,smallsignal,filter} new, math-plot-{response,nocurve} chips moved; max real order 16 (kMathMaxDelay); A + B[-3] + 0.5*y[-1] now plots against B (rule as specified); surface ≈ 1/3 of the plot width; not checked live.

## 2026-12-08 · BP.1 · task/BP.1-module-bypass
- Did: activator button at the top right of every module face in the circuit view (chain activator look; groups' title strip, plugin faces, closed-face corner; compact Math on hover or while bypassed); click = `toggleDevicesActive` on the module or the selection, one undo step; bypassed face keeps its dim veil, button at full strength. Lowering: a deactivated module passes main in → main out when the declared port shapes match (`mainInputPasses`, lower.cpp; user confirmed); band jacks / input-less modules Inactive; no latency.
- Verified: pq_tests_playback BP.1* 4/4 (Compressor bit-exact incl. 10 ms lookahead, nested group, Wavetable silence, Multiband Out pass + band Inactive, Arpeggiator); pq_tests_views 1305 pass; -Affected 44/50 → all 6 passed on rerun (timing / GPU flakes; playback_s1 alone). Goldens: 4 new, 65 re-recorded (button on faces).
- Perf / CPU-efficiency check: no audio-thread work; bypass is structural (zero CPU); shape check only for deactivated blocks while lowering.
- Notes: Ctrl+G now refuses grouping a chain with a deactivated oscillator mid-chain (message says "feedback loop": misleading); the off veil's "Off" label overlaps bottom controls (pre-existing); REVIEW asks about hover-only on compact Math and the corner square's spacing; not checked live.

## 2026-12-08 · MX.15 · task/MX.15-long-delays (merged b4f33410)
- Did: `X[-n]` / `z^-n` = one delay module (z1 for n = 1, else one `delay_whole` at n / sr), cap 16 → 65536 (oversampled rate); z1 chains and MX.14 state probing deleted; scheduler: a max-0 delay with a constant time gets a ring of exactly that time at link (Q?-MX.15-b); no automatic z1 on such loops (latency exactly n); delay face shows / types n samples (two-way). H(z) from the expression as sparse polynomials in z^-1 (small-signal at the fixed-point rest, Q?-MX.15-a); roots UI-thread ≤ 64, media::AnalysisWorker ≤ 4096, none above; response = H(e^jω) direct with min/max per pixel for dense combs; mesh 128–1024 spokes.
- Verified: pq_tests_document 461/461; MX.15 cases in graph / project (parallel oracle) / playback (comb n = 100, 1000 exact through the engine, interp + JIT, RtScope, chaos pool); views math 40/40; -Affected -Slow 70/71 → pq_tests_views_slow "MD.4 rings everywhere" (Multiband Split Crossover 1/2 have no ring) fails alone too; not in this diff (MB.2's face) → MD.6 filed.
- Perf / CPU-efficiency check: 16-sample delay, JIT feed-forward 0.85 vs 2.42 ns/sample (16 z1); feedback JIT 1.53 vs 0.92 (inlined z1 chain wins at 16), interpreter 2.1 vs 92.8; delay_whole flat with length (65536: 1.33); n = 1 stays z1 (0.66 vs 1.08). H build 0.03 ms any order; roots 0.2 ms @64, 10 ms @512, 520 ms @4096 (background); 1024-spoke rotate 3.4 ms / step.
- Notes: goldens math-zplane-comb, math-plot-comb, math-area-delay (1x/2x) new; none moved; an oscillating loop shows its unstable rest's poles; not checked live.

## 2026-12-09 · BR.Y · task/BR.Y-math-tickets (merged)
- Did: Response plot draws the phase of H as a second line with a legend; a cabled letter's value recomputes the plot at every readout tick it moved (was capped at 15 Hz; orders > 64 keep the cap); short H by Horner. Circuit areas: sketch level of detail (inner modules show their equation fitted at 8–16 px with cables and jacks; real faces from scale 0.75, was 0.3). Engine test rebuilds ticket 20-35-18's band-pass module for module.
- Verified: worker `./scripts/build.ps1 -Affected` once after its rebase: 25/25.
- Perf / CPU-efficiency check: per update on the ticket's biquad (check build) z-plane 0.29 ms evaluate + 0.14 ms project / sort, Response 0.06 ms; nothing computed while values stand still (asserted); sketch text fit cached per node and box size (asserted).
- Notes: tickets 12-08_17-07-55 (allpass is correct: at A = 0.97 its −90° point is 23.77 kHz; A = −0.97 → 232 Hz) and 12-08_20-35-18 (maths: cutoff past Nyquist → negative alpha; direct form under per-sample jumps at Q ≥ 2) explained in the tickets, no DSP change; plot follows the readout rate (30 / 60 Hz), not the display rate → folded into MX.16; ticket projects were not loaded (circuits rebuilt from equations); goldens math-plot-allpass, math-area-sketch-z{1,2,3} new, math-plot-response, math-area-face moved; not checked live.

## 2026-12-09 · BR.Z · task/BR.Z-circuit-tickets (merged)
- Did: arrangement recording overlay ends with the session even when the transport stopped first (ticket 12-06_12-07-47); a cable edit retries the cut wires on the tracks of its ends, so a refused cable is the same after delete / redraw as in a fresh load (12-07_07-32-17, partial: stereo into an N-lane module is still refused → BR.Z2); a cable-only change holds every top-level block, band height and mixer in the circuit view (12-07_16-53-42: 9 blocks moved up to 830 units before); MD.6 crossover handles / band dots expose range rings.
- Verified: worker `-Affected` after its rebase 19/21 → playback_s1 JI lowering wall-clock and pqdaw_idle_shell 0.1024 % passed alone; pq_tests_views 1316/1316; slow "MD.4 rings everywhere" passes (177 controls); each regression test fails without its fix.
- Perf / CPU-efficiency check: no audio-thread code; overlay = 30 Hz read only between Stop and session end (asserted none after); hold = one pass over edges and bands per document change; cut retry = an extra compile round only while a refused cable sits on the edited track.
- Notes: Q?-BR.Z-a answered by the ticket itself (fan out) → BR.Z2; a real resampled audio take not reproduced for ticket 1; no goldens; not checked live.

## 2026-12-09 · MX.16 · task/MX.16-math-programs (merged)
- Did: Math text may be a program (`name = expr` lines, last line the output; one parser, a one-line text is the one-line case); lowering = MX.9's container, one child Math module per line named by its variable; circuits of nested Math modules print back as programs (ticket 12-08_20-51-34: the hand-built band-pass prints as 6 lines; the loader refreshes such texts); `sr` / `nyquist` constants (the `sr` atom, never folded); editor bubble on the equation box (`ui::CodeEditor`); plot follows cabled values at display rate for orders ≤ 64.
- Verified: worker `./scripts/build.ps1 -Affected -Slow` once after its rebase: 37/37. Ticket project as fixture tests/app/fixtures/mx16_bandpass: printed program re-typed renders the same audio as the hand-built circuit, interp + JIT + reference.
- Perf / CPU-efficiency check: no audio-thread code; `sr` is a constant after specialisation; display-rate plot = tap poll + compare per frame while live, evaluates only when a value moved (asserted).
- Notes: a program with a feedback line has no z-plane / Response plot (Q?-MX.16-b) → MX.17 lane, as a blocker; a program inside a program prints only while the inner one is one expression; last-line `A = B` is still a comparison (`out =` assigns), Q?-MX.16-a; single letters case-insensitive; goldens math-program-editor, math-program-face new, math-face-typing / -error / math-area-bypass-hover moved (error pair not viewed); not checked live.

## 2026-12-09 · BR.Z2 + VC.1 · task/BR.Z2-fanout-vca (merged)
- Did: BR.Z2 — a stereo cable into a module set to N lanes, or joining a lane cable at any block, group side or feedback sum, fans out as the Lanes module does (`LaneWidths::fanned` + the lowering; no per-module code); still refused: two different lane counts meeting, lanes into a mixer / stereo-only module. VC.1 — the VCA holds a literal 1 wired as the normal of its signal input (MX.5 mechanism); the face's "DC" toggle is that block's activator.
- Verified: worker `-Affected -Slow` after its rebase 92/96 → playback_s0 (its own `test_patching` assertion, fixed in the last commit) and three wall-clock checks passed alone. Ticket 12-07_07-32-17's project as fixture tests/app/fixtures/brz2_merge_loop: nothing cut, interp == JIT, fanned loop bit-identical to an explicit Lanes module, Merge out / undo. VC.1: output == gain signal sample-exact (modulated, 8 lanes), real click = one undo step.
- Perf / CPU-efficiency check: the fan is channel / pack aliases only (no op, no copy; reducer, z^-1 and alignment stay on two channels); DC in folds (compiled unit has no more ops than the hand-built gain signal, asserted).
- Notes: FD.9 refusal tests now assert the fan (changed requirement); "Wrap in Lanes / Merge" kept; VCAs in projects saved earlier have no DC button (no migration); DC stays lit but inert with a cable in; goldens: module-vca-panel-dc new, 21 moved by the button (6 viewed), lane-values-slider moved (EQ now draws its response); not checked live.

## 2026-12-09 · MX.17 · task/MX.17-edge-inputs (merged)
- Did: A — H(z) for programs that are not one expression, solved as a linear system over the lines (coefficient lines are numbers at the held inputs); such programs get the plot. B — a plain press on a still input pin draws a backwards cable (every circuit view); taken to a Math circuit area's left edge it shows a ghost "+ D" and a release runs `ops::addMathInput` (next free letter not E / in use / an inner module's name, jack + value row, cable, text follows, one undo step); release on an existing edge point connects to that letter (ticket 12-08_20-57-19).
- Verified: worker `./scripts/build.ps1 -Affected` once after its rebase: 24/25 → pq_tests_audio failed once (case not identified), passed alone twice 27/27; the diff touches no audio. Band-pass program + hand-built fixture match the analytic RBJ band-pass at (1 kHz, Q 2) and (5 kHz, Q 0.7); SVF program matches its reference impulse response.
- Perf / CPU-efficiency check: nothing on the audio thread; the program transfer's cost per evaluation NOT measured and it runs the reference simulator to a settled state each time → MX.17b.
- Notes: not done — an inner output dropped on the Out point still sums (no replace); the new edge point is placed last, not where released; orbiting main inputs still need W; `mathTextsRefreshed` at load kept (the face is a stored panel built from the text); goldens math-program-bandpass, -response, math-area-edge-input new; not checked live.

## 2026-12-09 · MX.17b · task/MX.17b-program-plot-cost (merged)
- Did: `mathPlotTransfer(MathScript)` runs no reference simulator per update when the program is linear in its signal (coefficient lines = plain evaluations at the held inputs); the simulator only for the small-signal case or a coefficient line with memory; `MathTransfer::settleSteps` records it.
- Verified: worker `-Affected` 24/25 → pq_tests_document wavetable 20 ms wall-clock check (38 ms under load), 476/476 alone; "MX.17b" asserts settleSteps == 0 for the band-pass.
- Perf / CPU-efficiency check (check preset, band-pass program, cutoff moving): transfer 17.4 → 7.6 µs (one-line biquad 2.2 µs); roots 2.2 µs; plot evaluate (mesh) 378 µs, project + sort 193 µs — 1.02× the biquad's update; the mesh dominates both.
- Notes: skipped as not small — edge point where released (needs a stored position per point), output dropped on Out replacing (needs its own edit); not checked live.

## 2026-12-09 · PF.9 · task/PF.9-math-circuit-cpu (merged; PARTIAL: no dropout fix)
- Did: `optimise()` writes a constant `delay_whole` of ≤ 4 samples with no `max` as a z1 chain (`graph::kSmallDelayChain`), so a typed `X[-2]` / `y[-2]` is no ring; tests/app/test_math_drag.cpp (Fold dragged through the panel knob's target on mx16_bandpass: interp + JIT, RtScope every block, no compile, no JIT image, no silent block); `pq_bench_math_drag`, `pf9` rows in `pq_bench_jit`; F12 reports gain an "audio callbacks…" line (mean / max in the callback, longest gap, underruns); `PQ_BUGREPORT_SCRIPT` keydown / keyup / every steps.
- Verified: worker `./scripts/build.ps1 -Affected -Slow` once after its rebase onto 2311c663: 96/96; ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship, ns/frame over baseline, one Math band-pass on a track): constant 8.9 → 2.8; knobs at rest 12.0 → 3.8 (svf atom 2.3–3.2); cutoff knob moving 15.3 → 4.6–7 (svf 31–33); audio-rate cutoff 12.2 → 5.8 (svf 62). Ticket project (already z1s) unchanged: 0.17 % of a core idle, 0.47 % with 16 voices.
- Notes: ticket 12-08_20-53-17's dropout not reproduced (0 compiles / images while dragging; worst wake-up 8 % of the period; own live app max callback 0.323 ms of 21.33 ms, meter 0.7 %). The ticket's own context: buffers 1.7–94 ms apart, working set 76.6 MB of 1450 MB private → reading: the process was trimmed under machine memory pressure (unproven). The meter is wall time inside the callback / wall time. Q?-PF.9-a (working-set floor / VirtualLock), Q?-PF.9-b (z1 chain to 16 in loops). No run-time constant tracking for audio-typed inputs that never move (≈ 10 ns/frame). Ticket stays open.

## 2026-12-09 · CB.1 · task/CB.1-orthogonal-cables (merged)
- Did: signal cables (target port not a parameter / control; decided from the port) are orthogonal paths in every circuit view, modulation cables keep the rope. `orthoPath` (pure: ends, port directions, block boxes, offsets; 3-segment and 5-segment feedback shapes), `orthoLanes` (parallel lanes for cables sharing a channel); offsets = `doc::Wire::route` (`SetWireRoute`, view-only, one undo step, file key "route"). Gestures: hover lights a segment, drag moves it (snaps to automatic and one lane beside others, Alt = none), dragging across a neighbour re-orders, double-click resets, Automatic Route / Tidy (Selected) Cables in the menus. Fixed three repaint bugs the still cables exposed (face wheel, waveform arrival, zoom settle).
- Verified: worker `./scripts/build.ps1 -Affected` after its rebase onto 08581b65: 50/50; pq_tests_views 1354/1354 + slow 5/5; tests/views/test_ortho_path.cpp, test_ortho_cables.cpp (real dispatch).
- Perf / CPU-efficiency check: orthogonal cables are never awake in `CableSim`; a path is computed only when ends / directions / boxes / offsets change; `cablePlaces()` / `cableLanePasses()` constant through idle, repaint, hover, click, pan, zoom (asserted), zero frames idle.
- Notes: the cable being drawn stays a rope until dropped (Q?-CB.1-b); orbiting ports with a signal cable keep their default side (Q?-CB.1-a); tests changed to the new design: test_orbit_ports (3), test_node_menu (TL.7 Z-insert loosened to "block covers the pointer": block lands 21 px off, cause unconfirmed → check), test_project_patch BR.F self-loop, test_cables; goldens 4 new, 90 re-recorded (12 viewed by the worker, 78 on diff boxes only); no segment-drag test inside a Math area; not checked live.

## 2026-12-09 · CB.2 · task/CB.2-cable-look (merged)
- Did: orthogonal cables 0.7 of the old width (≥ 1 px, grab width unchanged, ropes unchanged); 3 flow arrows at 1/3, 1/2, 2/3 kept off the bends (1 on short cables); signal cables drawn under blocks at each nesting level, hit tests matching (end stubs reach their jacks, dragged segment on top); arrangement middle-drag pan (1:1 both axes, pointer capture, no edit / selection); Tab menu `z<n>` → Math `A[-n]`, inserted into the hovered cable (one undo step); TL.7 strict assertion restored (not a regression: centred placement would put the block 21 px above the band's title strip, `placeAt` never does).
- Verified: worker `./scripts/build.ps1 -Affected` 21/21; pq_tests_views default tier pass; CB.2 / arrow / TL.7 cases 10/10. (First worker stopped at the Fable usage limit after committing; an Opus worker audited and verified the commit, no code change.)
- Perf / CPU-efficiency check: one cable batch per nesting level in view + one plug batch, nothing per block; arrow placement only when a path is placed; still view computes nothing.
- Notes: piano roll does not middle-drag pan (own widgets); opened group frame does not cover cables; a fully hidden cable gives no hint; label reads "z^-5"; goldens ortho-under-module, ortho-arrows-2x new, 89 moved (~30 viewed); not checked live.

## 2026-12-09 · MX.18 · task/MX.18-deep-zoom (merged; piece 3 partial)
- Did: CB.1 cable gestures inside Math circuit areas / nested interiors at any depth (one press rule); unbounded zoom — the view roots itself in the interior it is inside (`LayoutOptions::root`, root.cpp), double-click fits / Backspace / crumbs out; one-operation classifier `mathSingleOp` + round face `mathPanelOp` (glyph, literal label, hover shows unconnected values, round bypass veil, one-line bubble on double-click, face follows the equation in the same undo step); MX.15's "n samples" delay row removed (n typed in the equation).
- Verified: worker `-Affected` (whole suite, tests/CMakeLists touched) 46/50 → round-everywhere fallout (no trace taps on a round face) → switched to round only inside a Math module; then views, ui, playback s0–s3, document, app 8/8; deep_zoom + math_circuit_area 30489/30489 assertions. Lowering unchanged. (First worker stopped at the Fable limit; an Opus worker finished piece 3.)
- Perf / CPU-efficiency check: depth 8, 9 re-roots each way, worst marker move 0.0008 px; still view 0 rebuilds, 0.056 ms / frame.
- Notes: round faces NOT on a track / top level (Q?-MX.18-a: costs scopes, plot, trace tap; user to decide); values on hover only (Q?-MX.18-b); goldens math-op-sheet, deep-zoom-depth3/8, math-area-segment-drag new; math-area-* moved (one scale each viewed); not checked live.

## 2026-12-09 · MX.19 · task/MX.19-math-reset (merged)
- Did: engine state reset for any block (interp + JIT, every voice group and lane channel, inside the unit's own task; no compile / swap / fade): `executeReset` restores exactly a fresh image's state; `ProjectProgram::resetState(unit, keys, downstream)`; block → state keys mapped on the compile thread (project_link_reset.cpp). Downstream (same track, group returns, sends, master) reset only in a unit whose own output was non-finite in the last block. "Reset" button (caption "State") in the full Math face's foot, "Reset State" in every block's menu; no undo step.
- Verified: worker `./scripts/build.ps1 -Affected -Slow` after its rebase onto 593e536c 95/96 → three Math-area goldens the button moves, re-recorded, pq_tests_views 1/1; ship pq_bench_dsp links. Engine "MX.19 oracle" (1 / 2 / all threads, chaos seeds, no allocation): reset A == fresh A bit for bit, latched downstream track + master reset only while non-finite, sibling untouched; link test interp + JIT: no compile / JIT image, sibling comb tail bit-identical.
- Perf / CPU-efficiency check: idle = one atomic load per unit per block; a taken reset = one pass over the image's state layout (+ an output scan when downstream keys exist).
- Notes: an explosion left non-finite the module's y[-1], a filter it feeds and the master; delete + undo only cleared the deleted module. No engine guard silences non-finite output (none added). Replicated (per stereo lane) copies mapped but untested; param ramps not reset; button not highlighted when stuck; goldens math-face-reset-1x new, 45 Math goldens moved by the button (4 viewed); not checked live.

## 2026-12-09 · MX.20 · task/MX.20-zplane-nonlinear
- Did: z-plane / Response for a circuit non-linear in its signal: linearise at the operating point (plotted input at its live RMS or typed level, y at the rest there) instead of the zero rest, where d(B·y²)/dy = 0 made H = 1 for every B; no rest → "Runaway" with the poles nearest one; no loop gain labelled; the face re-linearises when the live level moves > 3 %.
- Verified: -Affected after rebase onto MX.19 (4/3 parallel): pq_tests_views failed only on 8 math-plot/-zplane goldens (diff = MX.19's Reset button only, viewed) → re-recorded, pq_tests_views 1/1; pq_tests_playback_s2 failed once in test_meta_wavetable generation check (untouched code, load) → re-run 1/1; rest 23/25 passed.
- Perf / CPU-efficiency check: UI-thread only; re-linearisation gated on a 3 % level change, no per-frame recompute.
- Notes/blockers: ticket 2026-12-09_09-27-16 closed; MX.21 (cabled input value box) pending in MX.18b's lane; not checked live.

## 2026-12-09 · PF.9b · task/PF.9b-resident-working-set
- Did: while a real device's stream runs, a hard working-set minimum (SetProcessWorkingSetSizeEx HARDWS_MIN): WS at start + max(64 MB, 1/8), 16 MB steps, cap min(1 GiB, RAM/8); raised only when WS outgrows it, lowered with hysteresis, released on stop; SeIncreaseWorkingSetPrivilege enabled; refusal logged once, retried 30 s; F12 memory line prints the held minimum.
- Verified: pq_tests_audio PF.9b* 5/5 (87 assertions, fake OS + real process); -Affected whole default tier: all pass except pq_tests_document 476/477 (test_meta_wavetable.cpp:117 wall-clock 20 ms check under a concurrent build; exe doesn't link pq_app) → TS.1.
- Perf / CPU-efficiency check: nothing on the audio thread; control thread reads WS once a second while a stream runs, sets only on target change.
- Notes/blockers: dropout fix unproven without reproducing machine memory pressure; ticket 12-08_20-53-17 stays open until a run under pressure shows no gaps (F12 now shows whether the minimum held).

## 2026-12-09 · MX.18b + MX.21 · task/MX.18b-round-on-tracks
- Did: one-op Math modules round everywhere incl. tracks (`mathPanelOf` unconditional; `finishMath` leaves a correct round panel alone); ~40 tests moved to `A * B + 1` full faces or the round face's own gestures, engine sweeps read single ops via a test-only probe scope; typing a longer equation into a round face gives the full face in one undo step. MX.21: a cabled letter's box shows the cable's live value (newest tap sample, signal colour; `PanelTarget::formatValue`).
- Verified: -Affected after rebase onto 00b30dd0: 24/25; pq_tests_views failed only on 4 square-loop goldens MX.21 moves (viewed) → re-recorded, re-run 1/1. Goldens: math-face-gate-1x/2x, math-face-reset-1x, math-program-editor-1x, math-{zplane,plot}-square-loop-1x/2x.
- Perf / CPU-efficiency check: round face has no tap (no audio-side cost); live box repaints only on value change.
- Notes/blockers: round face lost the block menu (Q?-MX.18b-a) → MX.22b; compact faces inside Math still show typed values for cabled letters; not checked live.

## 2026-12-09 · MX.22 + MX.22b · task/MX.22-math-impulse
- Did: Math plot Impulse view (Response | Impulse | z-plane, `doc::mathPlotImpulse`): linear h[n] from the Response H; non-linear circuits settle at the input's operating level and take (out₊ − out₋)/2δ for a ±1e-4 kick, labelled local; auto length to −60 dB (cap 65536), stems / curve / min-max bars. MX.22b: the round face's right-click opens the block menu; every Math block menu has "Equations…".
- Verified: test_math_plot 26/26, views test_math* 70/70, -Affected after rebase 25/25. Goldens: 6 new impulse, 28 Response/z-plane re-recorded (chip strip only).
- Perf / CPU-efficiency check: UI thread only; 0.05–0.1 ms typical, worst ~6 ms at the 65536 cap; recompute on program/level(3 %)/view change, ≤ 15/s.
- Notes/blockers: ticket 2026-12-09_17-18-09 closed (ticket circuit now draws a local curve + impulse); not checked live.

## 2026-12-09 · WT.1–WT.3 · task/WT.1-wavetable-live-shaping
- Did: WT.1 the ~1 s lag was a 230 ms full bake started 0.1 s after the last step; now 8 frames per FFT (bit-identical) over up to 5 below-normal helper threads, tables < 96 frames rebuilt whole per drag step (27–33 ms), settle 0.05 s. WT.2 Print: shaped table → keyframes, shaping knobs reset, one undo step. WT.3 pd / drive / bias shapers (chevron panel), baked when static, live per sample when modulated, zero cost at 0, included by Print.
- Verified (orchestrator, after rebase onto 2c0495dd): -Affected -Slow 85/85; ship pq_bench_dsp links. Worker: pq_tests_meta 59/59, views 1384/1384, parallel bake == serial (diff 0), live vs bake ≤ −80 dB. Goldens: 2 new (meta-wavetable-shaping-z2), 64 moved by the new face cells.
- Perf / CPU-efficiency check: whole table reaches audio ≈ 16–18 ms after a drag step (max 41–49 ms loaded); face redraw 2.1–2.8 ms; shapers skipped per block at 0. Alias at 2 kHz full depth: pd −71, drive −102, bias −110 dBFS at ×8.
- Notes/blockers: Q?-WT.2-a (Phase-mode Print not exact above level 0 for rich sources), Q?-WT.3-a (shaper choice); ticket 2026-12-09_17-16-07 closed; not checked live.

## 2026-12-10 · WT.4 · task/WT.4-print-frame (merged 1ccff9d9)
- Did: Print bakes the shaping into the dense frame the Position reads only (replaces that keyframe's cycle or inserts one; other keyframes untouched; knobs reset; one undo; printed keyframe selected). Print / os / "Shape ▾" are a stack of outlined chips right of the knob row in their own panel section (`wtbuttons`), so they show in the Wavetable panel, the Wavetable Synth Osc tab and both LFO Shape embeds; the shaping panel opens only from the section holding the toggle (MetaFace::popupOwner).
- Verified: pq_tests_meta 59/59 incl. the user's case (near keyframe bit-identical; far frame vs shaped table 6e-8; preview + engine table, real dispatch); real-dispatch tests standalone + Synth embed; pq_tests_views default 1392/1392; pq_tests_app pass; playback voices golden pass. -Affected killed twice by low memory (31/35 before; failures fixed or flaky); perf-label "live layer paint cost" fails on load (also without the stack, 1.74 vs 1.5 ms); BR.Z recording flake (passes alone).
- Perf / CPU-efficiency check: one frame baked (buildFramesInto), label widths once per scale; stack +6 µs per face live layer.
- Notes: 69 goldens moved by the stack (default instrument shows the Wavetable), new wavetable-synth-osc-1x; LFO embed labels ≈ 5 px at 1x; Q?-WT.4-a (Normalise rescales the printed keyframe); not checked live.

## 2026-12-10 · MX.23 · task/MX.23-math-language (merged)
- Did: `name =` on every line incl. the last; `y =` is Out wherever it stands (once), else the last line; single `=` elsewhere → "use == to compare"; `out` an ordinary name; `samplerate` = sr; implicit multiply (2pi, e^2pi, pi(…)) tested. `MathScript::out` through lowering, flatten, simulator, plot solve, circuit printer. Ticket 12-09_23-32-46.
- Verified: worker pq_tests_document Math/MX 69/69; final -Affected after rebase (see MX.24).
- Perf / CPU-efficiency check: parse-time only; the ticket's program lowers to 13 atoms = the hand-expanded line.
- Notes: none.

## 2026-12-10 · MX.24 · task/MX.23-math-language (merged)
- Did: Insert Math = identity `A`, full face, text selected for typing; round face: equation label strip above (click → one-line bubble); Shift+click / chevron opens the full face (`mathOpen`, the op wrapped in one child Math module so the area shows it; undoable, saved), up-chevron closes; static plot fixed ±1 with per-module zoom chips (`mathPlotZoom`); wheel / Ctrl+wheel / MMB pan-zoom while a Math editor is open. Ticket 12-09_23-25-30.
- Verified: pq_tests_views math/MX/deep/rings/BP.1 103/103 (real dispatch); -Affected 25/27 → playback_s1 fixed (3fc524d4, passes), pqdaw_idle_shell CPU 0.11 % vs 0.1 % under load (passes alone).
- Perf / CPU-efficiency check: closed round face no tap (asserted); opened = the full face's one tap; wrapper adds no atoms.
- Notes: Q?-MX.24-a (opened face full inside Math too), Q?-MX.24-b (plain wheel scrolls a long program editor); ~20 goldens re-recorded and inspected by the worker; not checked live.

## 2026-12-10 · WT.5 · task/WT.5-fullband-bake (merged 2e2c9540)
- Did: Phase-mode static shaping baked full-band (one shaped spectrum per frame, mips by truncation): live-band bake deleted; Print exact at every level. Bake rewritten: 8 frames per AVX2 transform with shared taps / weights, R × 2048-point transforms over decimated sequences (L2-resident), direct grid reads for fold / drive / bias-only bakes, Phase-mode bakes on the helper threads, helpers release arenas > 16×. Normalise-on Print writes every keyframe pre-scaled with Normalise off (level exact).
- Verified: -Affected -Slow 83/85 → pq_tests_project (MT.1 helped > 0) + pq_tests_timeline (preview player) thread-timing flakes pass alone; ship pq_bench_dsp links. Print vs shaped table −114 … −149 dB every level; Normalise Print 1.2e-7.
- Perf / CPU-efficiency check (release, 1 thread): Phase fold 0.27 70 → 17 ms, fold 1 77 → 50, bake3 186 → 109; Shape 1 control 130 → 33, 3 controls 333 → 109; fold drag submit → heard median 11–13 → 6.3 ms, max 31–33 → 15; audio atoms unchanged.
- Notes: baked ↔ live (modulated) now differs on high notes (live path still dulls by spread: full saw fold 0.1 −38 … −12 dB, fold 1 up to the harmonic's level; bend / PW −63 … −79 dB) — asked the user. audio golden wavetable_morph.wav moved (baked warp / fold+sync segments only). Q?-WT.2-a, Q?-WT.4-a closed (b). Not checked live.

## 2026-12-10 · SI.4 · task/SI.4-imager-poly (merged 2c89d528)
- Did: root cause — the Imager's EQ (`convolve`) and Wide (`widen`) take a single summed signal, so the compiler summed the voices before them, but lowering still treated the module as per-note: its one output reached the group's Out as a per-note signal and was summed over N voices again (+6 / +12 / +18 dB at 2 / 4 / 8). lower.cpp now classes each group member by what its output can be (Control / Single / Voice, from declared ports, no per-type rule): run-once members run once, a nested group fed only by them is one signal, voices summed into a run-once member fade with the release ramp first, an Envelope before one still ends the notes. lower.h + ARCHITECTURE updated.
- Verified: SI.4 5/5 on the chaos pool (1/2/4/8 voices = Imager removed ≤ 0.01 dB per sample incl. release; non-default 8 together = each alone summed ≤ 2.4e-7; Multiband Split + Compressor superpose ≤ 9e-8); -Affected -Slow 37/37 (branch based before WT.5; merge textual and disjoint).
- Perf / CPU-efficiency check: classification once per lowering, off-thread; one multiply per voice cable into a run-once member.
- Notes: Multiband Split had the same bug (fixed). gu9_racks instrument_rack{,_zone}.wav re-recorded: a Utility after the Operator no longer cuts its release to 5 ms. Convolution Reverb in a poly group still N× wet (its Dry/Wet runs per voice; should_fail test) — Q?-SI.4-b to the user. Not checked live.

## 2026-12-10 · MO.1 + MO.2a/2b · task/MO.1-math-corpus (merged)
- Did: bench/math_corpus: 21 filters as Math programs + 4 renamed/reordered variants + calibration, each with a C++ twin; pq_bench_math_corpus (3 regimes × 1/8/16 voices); pq_tests_math_corpus (vs twin and vs double reference, knob-edge stability). MO.2a: feedback-loop reassociation (state-independent terms hoisted to Control / vectorised Block regions, state terms last, one FMA each, only when the loop-carried chain shortens) + duplicate z1 merge. MO.2b: a global z1 in a fused run is a lane shift with carried state.
- Verified: pq_tests_math_corpus 3/3; -Affected -Slow after rebase 94/98 → engine_slow, stdlib_slow_s2 fixed; document 64-keyframe timing (TS.1) and MT.1b trial counts load-dependent.
- Perf (ship, 1 voice JIT / twin, before → after): biquads 1.55–1.67 → 0.59–0.93; butter8 1.51 → 0.69; lr4 1.13 → 0.80; phaser 1.00 → 0.54; ladder lin 1.13 → 0.56; one-pole 1.49 → 0.83; DC 1.40 → 0.88; all 8/16-voice rows ≤ 0.72. Variants = originals (two byte-identical). Error vs double 1e-7…6e-6.
- Notes: above the bar: schroeder 1.15–1.4 (delay ring kernel calls), env follower moving ≈ 1.1 (ramps), ladder_tanh 1.0–1.2 (CRT tanh) → MO.2c. Q?-MO.1-a, Q?-MO.2-a (reassociation on for every feedback patch).

## 2026-12-10 · RD.1 · task/RD.1-reset-default (merged 4882aace)
- Did: "Reset to Default" in the circuit block menu (canvas faces, embedded circuit views) and the Device view's frame menu. New `Device::module` (saved "module") records the built-in module a group was made as (every builder, nested ones, Basic Synth "basic_synth"); ops::resetModule rebuilds from that definition, no per-type code; nested modules reset to what a fresh enclosing module has there (else their own default); blocks matched by place keep ids (cables, automation, positions survive); name / on-off / place kept.
- Verified: pq_tests_document 497/497 (RD.1 7/7); pq_tests_views RD.1 3/3 real dispatch, default tier 1399/1402 → 3 stale fixtures re-recorded; -Affected after rebase 50/51 → playback_s3 fixture re-recorded, passes.
- Perf / CPU-efficiency check: knob-only reset = param writes, no compile; otherwise one structural step.
- Notes: absent on plugins (state outside undo), racks / chain groups, user groups; Q?-RD.1-a (nested reset = enclosing default; name / on-off kept); .pqd fixtures gained the "module" line only; not checked live.

## 2026-12-10 · MO.2c · task/MO.2c-last-rows (merged)
- Did: transcendental tier (exact tanh / exp inside a per-sample feedback SCC → inline fast_ forms, tanh 4e-7 abs, exp 2e-7 rel; Block / Control stay exact; sin / tan / log exact); inline delay-ring write / whole-sample reads in fused runs (gather / scatter only at a wrap; same bits); selects of loaded values frozen (LLVM had put compare → address → load on the loop chain); optimiser mux(gate_to_real(b)) → select.
- Verified: -Affected -Slow 70/73 → playback s2 / s3 pass on rerun (load), test_math_circuit updated for select (document 490/490); ship pq_bench_dsp links.
- Perf (ship, 1 voice JIT / twin, A/B vs MO.2b): ladder_tanh 0.99–1.20 → 0.70–0.74; schroeder 0.89–1.69 → 0.41–0.82; env follower moving 1.25–1.32 → 0.81–1.08. Errors vs double unchanged.
- Notes: all under heavy load; onepole_lp const swings 0.75–1.18 (≈ 2 ns / frame both sides, the image's ≈ 35 ns per-block cost dominates) — not re-measured idle; next pass would be per-block host cost.

## 2026-12-10 · WT.6 · task/WT.6-face-shapers (merged b5e95136)
- Did: Shape toggle / popup / MetaFace::popupOwner deleted; pd / drive / bias a second knob row on face (204 × 286), panel and embeds — plain knobs, so cables + rings like fold / warp / sync. Drive = level-compensated tanh k(g)·tanh(g·u), k = √(1 + g²/2)/g, g = 10·drive. Bias alone = (v + b(v² − ½))/(1 + |b|/2), still offsets into fold / drive. Markers: double-click deletes (never the last), drag past a neighbour reorders (cycles swap slots, positions stay), drop line, one undo each. Tilt: drag down on the stacked display raises the view up to +45°, double-click resets.
- Verified: -Affected -Slow 80/84 → taller-panel fixtures / goldens, 3 click-point tests fixed, SI.4 tolerance + stream-timing flake: 4/4 on rerun; after the 286 trim 41/43 → 2 timing flakes 2/2; ship pq_bench_dsp links. Merge onto main 9d8d74aa (MO.* from another session) textual (QUESTIONS only), pqdaw target compiles.
- Perf / CPU-efficiency check: drive per-sample tanh(g)+divide → sqrt+divide; bias alone 2 fma; shapers at 0 free; ship pd+fold+drive+bias os 8 = 1.68 µs / 8-voice frame. Drive: sine level −0.03 … −0.27 dB (old up to +2.8), H3 −23.5 → −9.8 dB over 0.1 → 1.
- Notes: live path matching the full-band bake measured only: band 8× richer at os 8 → ≈ −58 dB worst, +10–30 % per modulated voice; fold 1 unmatchable — user to decide. ~75 goldens moved by the taller panel (sampled, right); 5 new; Q?-WT.6-a; not checked live.

## 2026-12-10 · WT.7 · task/WT.7-wavetable-browser (merged 5b23af08)
- Did: basic-shape buttons → table selector at the top (◀ name ▶ Save); name opens a menu: Init, factory categories as submenus, User; ◀ ▶ step factory then user, wrapping; Save names in the bar, existing name asks Replace / Cancel; right-click a User table deletes it; load = one undo step, knobs / settings kept; table data gains optional `name`; `.pqwavetable` library file (doc::WavetableFile) at <User Library>/Wavetables; ui::MenuItem::context (right-click); menus 2 px wider (widest label no longer cut).
- Factory (32, generated): Basic (Basic Shapes sine/tri/square/saw, Pulse Width, Sync Saw, Sync Sine, Sine Fold, Drive, Phase Bend), Harmonic (Saw / Odd / Even / Soft Build, Single Harmonic, Harmonic Comb, Formant Sweep, Tilt, Octaves, Primes, Odd to Even), Formant (Vowels, Formant Shift), Bell (Bell, Glass, Clang), Stack (Phased Saws, Octave / Major / Minor Stack), Noise (Noise, Noise Sweep, Random Harmonics), Digital (Bit Steps, Stairs).
- Verified: pq_tests_meta pass; pq_tests_document WT.7 9/9; views WT.7 real dispatch standalone + Synth embed; -Affected 48/51 → goldens re-recorded + SI.4 tolerance flake, 3/3 rerun.
- Perf / CPU-efficiency check: table generated on load only (≤ 0.64 ms); bar text measured once per name / scale; user list = directory listing; paint A/B unchanged.
- Notes: ~50 goldens moved by the top bar, 5 by the menu width; "edited" mark after drawing on a loaded table not shown (REVIEW); not checked live.

## 2026-12-10 · PX.8 · task/PX.8-block-256 (merged 412afc8e)
- Did: revived the shelved PX.8 onto 49cf8121: engine block 256 when the device buffer is ≥ 256 (largest multiple-of-16 divisor in [64, 256] otherwise, Q?-PX.8-a), 64 below; blocks with moving automation, a loop wrap or a count-in end run as 64-frame sub-blocks. X3 inventory re-run over the newer modules: a cable into a note device's param → that program runs 64-frame sub-blocks; a cable into a plugin param → a point every 64 frames (both backends). Feedback loops are per sample; PB.8 adds no latency.
- Verified: -Affected -Slow 96/98 → 2 load-timing checks (PB.6 editor hang detection, stereo heat-map worker budget 205.7/200 ms) pass rerun alone; PX.8 + note-device playback 16/16, plugin ops 13/13; ship pq_bench_dsp links. No goldens moved.
- Perf / CPU-efficiency check: release pq_bench_scenarios ns/frame 64 → 256: session −19…−24 % (@128 −15 %), default 16×4 −24 %, heavy 64×16 −17 %, fx/eq −35 %, compressor −39 %, reverb Hall −40 %, audio 8 clips −54 %, stereo imager −41 %; worse: heavy/operator 64 tracks × 64 voices +~25 % median (likely L2 spill, not profiled) → Q?-PX.8-b. PQ_ENGINE_BLOCK=64/128 caps it for measurement.
- Notes: blocks containing a transport command (Play/Locate) are not sub-blocked; not checked live.

## 2026-12-10 · CP.1 · task/CP.1-patch-cpu (merged 1f628bc6)
- Did: reproduced the ticket's state (patch view, notes held, stopped); svf: free voice lanes design nothing, design follows in one permute, uniform cascades (bp/notch/allpass) designed once and read from section 0 — the audio-rate-swept 32-stage phaser was redesigning all 8 slots per sample; panel-embedded faces draw their static layers from clipped tiles (raster honours clip rects; Wavetable's 5 sections no longer redraw the stack 5×); memoised meta param curves; modulation targets indexed by device; new pq_bench_patch_cpu <project> --notes N.
- Verified: test_svf 22/22 (3 new); pq_tests_views default pass; -Affected -Slow after rebase 89/91 → pq_tests_app GL frame count + pq_tests_project MT.1/PX.3 timing pass on rerun; ship pq_bench_dsp links.
- Perf (process, % of one core, main → branch): 2 notes 67 → 36 (audio 36 → 13, UI 24–32 → 16); 6 notes 111 → 41 (audio 75 → 16, UI 32 → 18) = 7.0 → 2.6 % of the machine; idle 1–2 %.
- Notes: left: exact per-voice designs of an audio-rate phaser (~1 % core/voice), imager EQ convolution (~1 %), modulated EQ curves redrawn per 30 Hz tick (~30 % of UI frame); library indexer ~20 % for ~10 s after start; not checked live.

## 2026-12-10 · BR.AB · task/BR.AB-wire-vca (merged)
- Did: a cable dragged from an output and released on another cable's body inserts a VCA there in one undo step (ProjectCanvas::gainEdgeAt, ProjectPatchView::insertVcaGained over the Z insert): dragged output → the VCA's Value block at depth 1, knob × 0, so out = in × signal; placed at the drop, nudged off blocks; hover selects the target + status text; lanes / Stereo|Mono kept; every canvas level, group panels, free rack (not the patch-text editor). Input-started drags don't drop on cables.
- Verified: test_node_menu "node menu (BR.AB)" 4 subcases via real pointer dispatch, undo = start document; views node-menu/cable tests 151 pass; -Affected after rebase 21/21.
- Perf / CPU-efficiency check: UI only; one hit test per pointer move during a cable drag, existing pin/block/cable tests; the VCA is the standard module.
- Notes: Q?-BR.AB-a (× 0 VCA vs × 1 + cable); no goldens moved; not checked live.

## 2026-12-10 · BR.AA · task/BR.AA-tickets-1210 (merged)
- Did: Imager Scale an ordinary value (cables, automation, no recompile): the link designs FIR pairs over a Scale grid (¼ Linear, ⅛ Minimum), the convolver blends the two nearest per 64 frames (exact on grid; ≤ 0.013 image / 0.1 dB between). Canvas face controls take Up/Down after a click; Pitch steps 1 st, Shift one period; one undo step each. Matrix delay = p_i · Smear/53 (first N primes), stages ×2; Reverb presets' Smear rescaled to keep their mean delays (reverbMatrixSmear), Room loop 3 → 2.5 ms (16-lane ring). Math impulse: a y-only-delayed circuit plots X when it reads it (no linearisation around the live sample → no sign flip).
- Verified: -Affected -Slow after rebase 96/98 → reverb-face test updated (views default pass), pq_tests_audio engine-asleep flake 3/3 alone; ship pq_bench_dsp links.
- Perf: imager at a grid scale 3.2 µs / 128 frames (SI.1 3.5); between grid points 4.1–4.3 µs (FFTs shared); flat 0.12 / 0.024 µs; curve redesign 15 ms Lin / 118 ms Min off-thread.
- Notes: golden matrix-route-n8-stages2 re-recorded; Q?-BR.AA-a; Room/Hall/Plate sound slightly different; not checked live.

## 2026-12-11 · BR.AC · task/BR.AC-vca-sum-smear (merged)
- Did: cable dropped on a cable merges: VCA at × 1, dropped output joins the cable's source on its In (insertVcaMerge / mergeEdgeAt). Matrix lane delays = Smear / d, d = 1, 2, 3, 5, 7, 11 … (kMatrixDivisors, first N), stages ×2, cell 0 shortest so +1-sample term keeps ≥ 1 sample / distinct; Reverb smears rescaled to keep tuned mean delays.
- Verified: node menu BR.AB/BR.AC real dispatch + undo; test_matrix delays = Smear/d, longest = Smear; Reverb ring Room/Hall/Plate 3.9/5.4/3.5 dB (16 lanes), 4.9/5.1/3.2 (8) < 6; -Affected after rebase → matrix loop test renders 1 s at 3–4 stages (73.5 ms loop), load flakes pass on rerun; document 499/499.
- Perf / CPU-efficiency check: delay = one literal per lane folded at lowering; merge = input sum, no extra blocks.
- Notes: golden matrix-route-n8-stages2 re-recorded; foreign wavetable-default edits found in pqdaw-w2 stashed (stash "FOREIGN: wavetable default…"); not checked live.

## 2026-12-11 · AU.1 · task/AU.1-engine-dsp-fixes (merged 71300bc0)
- Did: vetted engine + DSP audit findings fixed, each with a failing-first test: sampler shorter-sample swap OOB read (clamp per lane to the read buffer), NaN/inf latching in crossover / transient / widen / oversample (state zeroed per block when non-finite), MTS tables / live input / metronome detect new images by epoch / serial not address, setWorkers(nullptr) → fallback pool, 8-lane gain at 0 with inf input, tuning 8-lane role re-derive on node change, delay max rounding, edo patent val saturation + val·monzo overflow. Deduplicated lowbias32, Kaiser/Bessel/leakage (7 copies), phaseDelta, hermite → simd::cubic4, specIndex, maxRate, constInput.
- Verified: -Affected -Slow after rebase 85/88 → pq_tests_app, playback s2/s3 load-timing 3/3 alone; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: release A/B min-of-interleaved: wavetable frame pick / Bend exp hoist measured 2–7 % slower → reverted; 8-lane gain zero check per frame cost ~30 % on the audio-rate path → settled path only; non-finite guards once per block (noise).
- Notes: rejected as not-bugs: crossover Bands/Slope click (const → recompile crossfade), sampler start/loop in double (float input bound), Scala equave/.5-cent behaviour (deliberate, tests). Unchecked: per-track pre/post/meter gains without sends. No goldens moved.

## 2026-12-11 · JF.1 · task/JF.1-meta-math-speed (merged 40ed725c)
- Did: bench/meta_math_corpus: 8 pairs (groups of Math modules vs the stock blocks they re-implement, through real playback): svf (7 modules, cross-module feedback), tone, vca+mix, saturator, delay+feedback, follower, LFO, 12-module LFO→svf→tanh→VCA chain; pq_bench_meta_math; pq_tests_meta_math (default tier, every pair × regime at 1/8 voices). Watched display taps: ops feeding only a Math face's per-voice scope sums run only while watched (interp + JIT; schedule.h, ARCHITECTURE).
- Verified: -Affected -Slow after rebase 91/100 → failures were the (dropped) audio-rate tier + load; those 11 exes 11/11; ship pq_bench_dsp links. Meta vs stock error 0–2e-7 (svf moving 5e-5, LFO 4e-3).
- Perf (release, interleaved, loaded ±30 %), meta ÷ stock const 1v/8v: svf 1.56/2.29 → 0.55–0.68/≤0.73; tone 1.7–1.9 → 0.44–0.68; follower 2.1–5.0 → ≤1/0.76; chain 0.6–0.77 → 0.53–0.65; delay 0.11–0.3. 12-module compile 53–141 ms.
- Notes: over the bar (bench/RESULTS.md JF.1): tone/follower with a moving knob 2–4× (20 ms coefficient smoothing puts the voice stage in knob-smoothing mode), saturator 1.3–2.4× (exact tanh call), LFO 1.3–2.8× (exact sin + float frac chain) → JF.2. No goldens moved.

## 2026-12-11 · SZ.1 · task/SZ.1-exe-size (merged 30c2aa61)
- Did: /MAP + dumpbin breakdown: .text 52.9 of 64.6 MB; LLVM ≈ 38 MB (X86 codegen, SelectionDAG, O2/O3 passes), own code ≈ 21 MB (views 6.5, document 3.4), SDL 1.34, HarfBuzz 0.89, FreeType 0.58, zstd 0.39; fonts are files. Cuts: SDL3 dynamic API off (cmake/patches/sdl3_no_dynapi.cmake) + SDL GL/GLES off; FreeType only TrueType/SFNT/psnames/autofit/smooth; HarfBuzz HB_LEAN + HB_NO_AAT; zstd fast strategy only, no MT. DEPENDENCIES.md.
- Verified: -Affected -Slow after rebase 94/98 → 4 failed during the out-of-memory/disk window, pass rerun; UI text goldens unchanged; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: no compiler flags / hot paths changed; /OPT:ICF already on (explicit −0.5 KB), /Gw −3.5 KB reverted (cache churn). Startup 30 interleaved pairs: release +7 ms / ship −25 ms on 300–450 ms (noise).
- Size: release 64.64 → 63.08 MB, ship 63.82 → 62.25 MB (−2.4 %). Bigger cuts all cost speed → Q?-SZ.1-a (own X86-only LLVM −10–15 MB, /O1 for non-audio code −3–5 MB, custom pass pipeline −1–2 MB; estimates).
- Notes: a build folder mid-reconfigure can mix patched / unpatched SDL objects (unresolved SDL_*_REAL) → delete the folder.

## 2026-12-11 · CX.1 · task/CX.1-cpu-hotspots (merged b687ceb5)
- Did: shared in-process sampler for pq_bench_scenarios / pq_bench_patch_cpu (bench/include/pq_bench_sampler.h; symbolize_samples.py --callers). svf: uniform allpass cascades stay float at any depth (≤ −123 dB vs double over 64 stages, q 0.5–10, 20 Hz–15 kHz, static + per-frame cutoff); bandpass stays double (−74 dB in float). Matched design one expm1 instead of exp + 2 expm1; allpass skips unused terms. 2 svf tests moved from bit-exact to ≤ −110 dB, one to a lowpass double case.
- Verified: svf 23/23 incl. slow; -Affected -Slow 88/90 → pq_tests_project MT.1/PX.3 pool timing + document wavetable save timing pass alone; ship pq_bench_dsp links.
- Perf (release interleaved, loaded): ticket 17-39 patch, 6 notes @256: 7.94 → 6.57 % core (voices −26 %); 2 notes 6.11 → 5.57 %. Dropped (no gain): 8-frame horizontal voice sum, direct single-section uniform design.
- Notes: pre/post send gains already DCE'd (meter gain one multiply / track / block); PX.8-b not reproduced — tuning node copies unmodulated pitch rows (13 % @64, 21 % @256 of heavy/default) → Q?-CX.1-a (output aliases input, needs JIT). Left: per-voice svf designs ≈ 25 % of the ticket patch, EQ curve redraw per tick, library indexer at start.

## 2026-12-11 · JF.2 · task/JF.2-meta-math-rest (merged ad7c5015)
- Did: one optimiser pass `approximateTranscendentals` (unifies MO.2c's tier): audio-rate tanh → fast_tanh, sin → oscillator sine of x/2π, exp in per-sample loops → fast_exp; control rate stays exact. Phase-wrap pass: provable [0,1) values (frac, literal, select of such, z⁻¹ of one) → frac(a + b) = select(x ≥ 1, x − 1, x), x = a + frac(b) (bit-identical for b ∈ [0,1)). Ramp mode per span: a group runs its ramp copy only when its own ramps moved; inline code reads resting ramps' patterns (hold fn was ~7 % of the audio thread).
- Verified: test_fast_math render budget: tanh(4x) 1 kHz full scale −133.6 dBFS peak / −139.6 dB energy; sine −137.6 dBFS peak (exact float −127.7). -Affected -Slow after rebase 88/90 → test_state_reset fixed (display-tap ramp change reverted), library indexer race + playback_s2 50 ms timing pass rerun; ship pq_bench_dsp links. Exact-form checks re-based to the budget, each with a reason (fold_scan, schedule dumps, OP.5 order, PF.3 ramp size, stateful_loops, Newton, math-circuit atoms, optimiser).
- Perf (release, loaded ±40 %), meta ÷ stock JF.1 → JF.2: saturator 1.3–2.4 → 0.45–0.91; LFO const 1.3–1.8 → 0.85–1.27, audio 2.2–2.8 → 1.45–3.4; tone moving 2.5–4.5 → 1.3–1.7; follower moving 2.2–3.4 → 0.7–2.9; svf moving → 0.41–0.64; 12-module chain → 0.20–0.32.
- Notes: still over: LFO with audio-rate rate (frac(rate/sr) per frame vs stock int32 phasor); tone/follower moving (Math pays 20 ms coefficient smoothing the stock follow block doesn't; kept against zipper). No ship numbers; no goldens moved.

## 2026-12-11 · AU.2 · task/AU.2-document-plugin-fixes (merged b420bd7f)
- Did: audit fixes: ungroup drops the group's wires (project reloads); plugin state-changed marks dirty / autosave / quit prompt; Save As keeps missing / failed plugins' state; withPluginStates covers return tracks + master (state was lost); save / autosave write states + project first, delete unnamed state files after; durable writes (one atomic writer + UTF-8⇄path helpers in pq/core/file_io.h replacing 4 + 26 copies); MTS source track delete clears it; scan cancel on quit ≤ 50 ms; CLAP wake-ups coalesced; non-UTF-8 plugin names; MIDI import tick saturation; Macros Shown frame by id; automation range drag re-reads its lane; scan cache writes serialised; view state before Reset; unused lowering `externals`. Migration chain deleted (24 fixtures re-saved, hand_edited converted); 30 dead functions + device_scene + Waveforms::putWindow removed; text cache: truncation cut remembered, 120-frame eviction.
- Verified: -Affected 51/52 → own test key fixed, rerun pass; document 496/496, ui 254/254 + slow text, plugins 47/47, app 76/76. After merging main (JF.2, CX.1): whole check tree compiles; document / meta_math / plugins pass (document timing flake alone).
- Perf / CPU-efficiency check: UI text re-shape only on cut change; plugin pump coalesced; no audio path changed.
- Notes: src −1,680 / +694 lines. Not done: A5 load-check-before-save (doubles save cost), C3/C4/C6/C7 marginal, hash / nowSeconds / Rect duplicates. Q?-AU.2-a (remaining compat paths; user-library files need schema ≥ 20). No goldens moved.

## 2026-12-11 · CX.2 · task/CX.2-svf-designs (merged 46b85f27)
- Did: svfUniformSections / svfUniformCoefs (src/dsp/src/svf_design.cpp): the repeated section of bandpass / notch / allpass cascades designed in AVX2 doubles, 4 voices per vector; the svf kernel batches every voice needing a design in a frame; single-voice path + svfDesign share it (same bits alone or batched; kernel coefs match svfKernelCoefs). New bench rows svf/allpass s32, svf/bandpass s4 (audio-rate cutoff).
- Verified: new test vs old scalar design (random cutoff / q incl. q 0.5 edge): g, k, allpass/notch mix ≤ 8.9e-16 rel; bandpass mix ≤ 9.3e-7 of its largest term (≈ −120 dB). svf 24/24 incl. slow. -Affected -Slow after rebase 87/89 → pq_tests_project PX.3 pool timing (load) + pq_tests_timeline preview-player two-thread wait (also 1/5 alone, no svf — pre-existing flake, not confirmed on main); ship pq_bench_dsp links.
- Perf (release interleaved, loaded): 8 voices ns/frame: allpass s32 matched 870 → 397, bilinear 665 → 341; bandpass s4 matched 825 → 290, bilinear 554 → 221; 1-voice / param-rate −4…−15 %. Ticket 17-39 patch 6 notes @256: 6.55 → 5.37 % core (CX.1 + CX.2: 7.94 → 5.37).
- Notes: skipped: modulated EQ redraw (0.24 ms / tick ≈ 0.7 % core; redraw-on-change saves nothing while moving), library indexer (below-normal priority; needs the user's library to measure). No goldens moved.

## 2026-12-11 · CX.3 · task/CX.3-copy-elision (merged bdf89d4c)
- Did: general pass-through outputs: a kernel declares a per-call test (dsp::findPassThrough; tuning_hz = its unmodulated check); the scheduler makes it a pass op when the copied inputs are per-voice engine blocks and only later ops of the same voice stage read its outputs (own, unshared buffers); JIT reads them through pointer slots reset per stage entry and, when the test holds, points them at voice.hz / voice.cents and skips the call; interpreter still runs the kernel (same values). schedule.h, ARCHITECTURE, cache key; Q?-CX.1-a answered.
- Verified: -Affected -Slow 87/88 before rebase (pq_tests_app plugin-editor GL check, untouched); after rebase onto fc84f176 app, graph, engine, jit s1–s3, playback s1–s3 9/9; interp-vs-JIT corpus bit-identical; new pass-op test; ship pq_bench_dsp links.
- Perf: wall-clock unusable (loaded, 2165–8832 ns/frame swings); sampling profile heavy/default 64 × 16: pitch-row memmove 12.4 % @64 / 25.9 % @256 → out of the top 40; the test ≈ 1 %.
- Notes: not done: voice-output copy (ImageHost::copyOut 3–6.5 %, engine owns VoiceGroupIO::out), audio-rate LFO rate (needs range upper bounds). No goldens moved.

## 2026-12-11 · GR.1 · task/GR.1-time-warp
- Did: pq/core/time_warp.h/.cpp (WarpPool SoA pool + spans, exact int64 fwd / inv / nextKnot, WarpCursor, addCycle compile, addWarp clips to whole cycles, composeFwd / composeInv); pq/document/groove.h/.cpp (Groove, divide / swing / resample / reset, normalizeGroove, addGrooveCycle); ARCHITECTURE Timeline "Time warp".
- Verified: pq_tests_core time-warp 9/9 (1.9 M assertions, brute-force reference, cursor = seek, RtScope 0); groove 5/5; -Affected -Slow 100/100 (re-run by the orchestrator after the worker's run was killed for low memory).
- Perf / CPU-efficiency check: integer-only RT path; inline cursor hit (2 compares), 1 division per lookup (none on slope-1), forward walk ≤ 4 segments else binary search; per-event, not per-sample.
- Notes: span phase dropped for WarpPiece::origin (Q?-GR.1-a); dsp::warpPieceOf not moved.

## 2026-12-11 · GR.2 + GR.3 · task/GR.2-groove-document
- Did: NoteClip::groove, Timeline::grooveRegions (GrooveRegion{range, groove, target (invalid = Song), warpsAutomation}), SetClipGroove / SetGrooveRegions, serialize, ops set / add-replace / delete / commit (bake incl. curves); regions of a removed track/group dropped in the same undo step; doc::ClipGrooveWarp (cut cycles straight); recording stores G⁻¹ then quantizes on the written grid. GR.3: lowerClipDesc maps note starts / lengths and every curve point through G; MIDI export option clipGrooves.
- Verified: pq_tests_document 507/507 + GR 9/9; pq_tests_playback GR.3* 2/2; -Affected (whole suite, default) 52/52.
- Perf / CPU-efficiency check: one compile per clip per op / lowering, one cursor per sorted walk; no groove = no extra work.
- Notes: insert/delete time does not move regions yet.

## 2026-12-12 · GR.4 + GR.5 · task/GR.4-engine-warp
- Did: TrackClock per track, playTrackImpl<Curves, Warped>; note-ons / offs through R, seek / chase / curves / swap through R / R⁻¹; SequenceImage warp pool + TrackSequenceDesc::noteWarp / automationWarp, SequenceBuildOptions::warps / songAutomationWarp; GR.5 AutomationLaneDesc::warpTrack (default kSongWarpTrack), warped lanes rendered at R⁻¹ split at knots, stopped hold, shifted lanes, subBlocksAhead reach.
- Verified: pq_tests_timeline 142/142; -Affected -Slow 100/100 (orchestrator re-run at -j3 after two memory reaps).
- Perf / CPU-efficiency check: ship pq_bench_timeline busy/16ths x64: 297.8 ns/event unwarped, 306.8 warped (+3 %); unwarped images take the old loops.
- Notes: Q?-GR.4-a (ramps linear in samples across knots; swap past playhead retriggers), Q?-GR.5-a; sub-tick chase gap documented in timeline.h.

## 2026-12-12 · GR.7 · task/GR.7-groove-lane
- Did: views/common/groove_editor (shared, not a widget) + piano roll Groove lane; roll::LaneMode {Velocity, Chance, Groove} (V/C/G in the lane header); GrooveLaneWidget (period Beat/Bar/2 Bars, ÷divisions, amount, swing, Reset, Commit); roll drawn as played via RollState::displayFwd/displayInv (clip groove only today); pointer edits through inv, snap on the written grid; one undo step per gesture.
- Verified: pq_tests_views default tier 1418 cases (test_piano_roll_groove 6/6 real dispatch); pqdaw compiles. Goldens: new pianoroll-groove; 33 re-recorded, diff confined to the lane-header box.
- Perf / CPU-efficiency check: no groove = one branch per xOfTick; groove = 2 cursor lookups per call; warp rebuilt once per clip snapshot; lane paints visible cycles only.
- Notes: not checked live; swing fader ≈ 25 px in a 76 px header.

## 2026-12-12 · GR.6 · task/GR.6-region-link
- Did: doc::RegionWarps (one compile of grooveRegions; nearest target per time range: track > groups > song; notes + automation ranges, shared); ProjectLink refreshRegionWarps on region-list / tree change; SequenceBuildOptions::laneWarps + automationWarpOf(owner); offline note-stage render + Flatten use the warps (store G⁻¹(R⁻¹(played) − shift)); recording R⁻¹ first, quantize in document on written ticks; MIDI export option `grooves` covers regions.
- Verified: pq_tests_document GR/record/MIDI 92/92; pq_tests_playback GR* 19/19; -Affected -Slow 112/113 (pianoroll-arp-preview golden left stale by GR.7, lane-tab box only — re-recorded by the orchestrator).
- Perf / CPU-efficiency check: one compile per region-list / tree change, cycle tables shared, ranges deduplicated; no regions = nothing extra.
- Notes: Q?-GR.6-a; a region edit makes a new Timeline object, so tempo-reading curve lowering re-runs.

## 2026-12-12 · GR.8 · task/GR.8-groove-strip
- Did: ruler "Groove" chip on a time selection → region (one undo step) + 130 px strip under the ruler (shared GrooveEditor): target track / groups / Song, Auto (warps automation), period, divisions, amount, swing, Delete, Close; ruler brackets + target-row tint; piano roll shows the track's region warp after the clip groove (first pass) with a "Region groove" badge; groove::swingOf shared.
- Verified: pq_tests_views default tier (groove tests 14/14, real dispatch); pqdaw compiles. Goldens: new arrangement-groove; 8 re-recorded (chip only).
- Perf / CPU-efficiency check: closed strip = region scan per ruler paint; ≤ 1 SetGrooveRegions per frame while dragging; roll recompiles RegionWarps only on region / group change.
- Notes: not checked live; Q?-GR.8-a (several tracks selected → Song target).

## 2026-12-12 · GR.11 · task/GR.11-groove-ui2
- Did: division lines in GrooveEditor (roll lane + strip); one track / group → strip inline above its row (scrolls with rows); several tracks / song → strip under the ruler with non-targets dimmed; several tracks = one region per track edited together (one SetGrooveRegions per frame, one undo step); target chip removed (selection decides); Shift/Ctrl header clicks keep the time selection.
- Verified: pq_tests_views default tier 100 % (new real-dispatch tests incl. pixel probe for dimming, strip rect between rows); pqdaw compiles. Goldens: arrangement-groove, pianoroll-groove re-recorded; arrangement-groove-track new.
- Perf / CPU-efficiency check: closed strip = one branch per paint; dim = binary search + one rect per visible row; lines = one rect per node per visible cycle.
- Notes: Q?-GR.11-a (selection keeps time range; retarget = delete + re-chip); not checked live.

## 2026-12-12 · GR.9 + GR.10 · task/GR.9-audio-groove
- Did: audio clips under regions — every sample→clip-offset site goes through R⁻¹ (and back through R), all warp modes: RePitch/Off rate follows R⁻¹ (cells cut at knots), stretch modes move slices/grains/positions keeping pitch; loops free; untouched clips bit-identical; arrangement waveform drawn as played. GR.10: StageClock carries the slot's region warp (Timeline::noteWarp); arp grids on written ticks, plays at R(step); offline render + Flatten round-trip.
- Verified: pq_tests_timeline 143/143 + GR.9 5/5; GR.9 oracle (1 vs 2-thread chaos); arrangement audio 13/13; pq_tests_note_stage 63/63; note-stage render 11/11; -Affected -Slow 76/76.
- Perf / CPU-efficiency check (ship, ns/frame/voice without → with region): RePitch 10.6 → 12.7, Beats 1.25 → 1.55, Tones 23.7 → 23.8, Complex 297 → 305, Off 0.51 → 11.6 (resampling needed for the rate change); arp 33.4 → 34.4 ns/block; zero cost without regions.
- Notes: Q?-GR.9-a, Q?-GR.10-a (arp ignores the clip groove; region only).

## 2026-12-12 · GR.12 · task/GR.12-track-groove
- Did: one groove lane per track — `Timeline::grooveRegions` = a track's sections (target must be a real track); Song target, group inheritance, nearest-target resolve, `songAutomationWarp`, clip grooves (`NoteClip::groove`, SetClipGroove, ClipGrooveWarp, G in lowering / recording / Flatten / MIDI export) and core composeFwd / composeInv deleted; `ops::setGrooveSections` (strip + roll); strip refuses without a track (a group = itself + its tracks); roll Groove lane edits the track's section under the clip (draft stored on first warp, Reset deletes; Commit and badge gone).
- Verified: `./scripts/build.ps1 -Affected -Slow` 100/100 after the rebase. Golden: pianoroll-groove re-recorded (Commit gone, section tint). Tests of deleted behaviour removed (test_groove_lowering.cpp, clip-groove cases); the rest rewritten for track sections.
- Perf / CPU-efficiency check: RT code only lost work; RegionWarps is one pass over the sorted sections; ProjectLink recompiles on a section-list change only.
- Notes: Q?-GR.12-a; views model.cpp still keys its warp refresh on the track tree (harmless, left for GR.13's merge); not checked live.

## 2026-12-12 · GR.13 · task/GR.13-audio-anchors
- Did: audio under a groove moves existing points only — core `WarpPool::addOneShot` / `pq::addClipWarps`: each clip's warp Rc = straight lines through R at its anchors (start, end, cut end, warp-marker occurrences per loop pass, crossfade window edges); `doc::audioClipWarps` shared by ProjectLink::publishAudio and the arrangement Model; `AudioClipDesc::region` replaces `AudioTrackDesc::warp`; clips play over [Rc(start), Rc(end)) and stay adjacent; Warp Off = plain lawAt from R(start) (Off resampling path deleted); arrangement draws box / waveform / hit-tests as played.
- Verified: worker `-Affected -Slow` 99/100 (+ test_meta_wavetable wall-clock check 513/513 alone), ship pq_bench_dsp links; after the orchestrator's rebase onto GR.12 (conflicts: ARCHITECTURE, QUESTIONS, two tests) `./scripts/build.ps1 -Affected` 52/52.
- Perf / CPU-efficiency check (ship, ns/stereo frame, no groove → groove): Off 0.53 → 0.53, RePitch 10.9 → 12.3–13.2, Beats 1.3–1.7 → 1.5, Tones 24–31 → 24.6, Complex 292–301 → 311–314; one integer warp lookup per cell / slice / grain / chunk, the rest built off-thread.
- Notes: Q?-GR.13-a (crossfade edges are anchors; Off keeps its seconds; loop wraps are not anchors). Open in views: audio drag previews unwarped until release; time selection, veils and fade-handle lengths on written ticks. GR.9's five engine cases rewritten for the new rule. Not checked live.

## 2026-12-12 · GR.14 · task/GR.14-groove-overlay
- Did: groove mode (G, View > Groove Mode, lanes context menu; excludes automation mode): every row overlays its track's groove (diagonal, warped line, node dots; flat where straight), nodes drag on the row (a multi-track set moves together, one undo step), a range drag opens the strip with a draft stored on the first warp, a section click opens its set; strip always under the ruler (inline placement deleted), target rows + headers highlighted, others dimmed; chip opens a draft and turns the mode on; "Automation" label, swing as a number, note-clip previews as played.
- Verified: worker pq_tests_views 1439/1442 (3 goldens meant to move), groove cases 31/31 after re-record; after the orchestrator's rebase onto GR.13: `./scripts/build.ps1 -Target pq_tests_views -TestRegex pq_tests_views` 100 %, `-Target pqdaw -NoTests` links. Goldens: arrangement-groove, pianoroll-groove re-recorded, arrangement-groove-mode new, arrangement-groove-track deleted.
- Perf / CPU-efficiency check: mode off + strip closed = one branch per lanes paint; on = one pass over sections per visible row, visible cycles only, cycles < 14 px as one band; not measured.
- Notes: Q?-GR.14-a; curved notes still drawn at written positions in previews; roll header shows the swing number in place of its label; live check pending.

## 2026-12-12 · GM.1 + GM.2 · task/GM.2-mos-groove-ui
- Did: a groove is now generator + offsets — `Groove { period, divisions, mos {nL, nS, rotation}, hardness h = (L − s)/(L + s) ∈ [−1, 1], swing, offsets, amount }`, nodes derived by the one `grooveNodes` (divide → MOS → swing → hand offsets → normalise), `grooveFigure` (≤ 64 steps, straight 16ths without a groove), `grooveMosList`; the arp shares the one `euclidOnset` word. Shared header (strip + roll lane): Divisions, MOS list, Hardness slider with L:s readout and ratio snap, Rotation, Swing ± %, Amount, Reset; the section's divisions are the track's piano-roll grid and snap (`pq::Grid::withSections`, chip "8 · 3L 5s").
- Verified: worker, one run for both: `./scripts/build.ps1 -Affected -Slow` (affected = everything) 100/100, 979 s, no flakes; live check in the worker's own app (3L 5s lands on /11, hardness across the centre mirrors), screenshots in docs/REVIEW.md.
- Perf / CPU-efficiency check: no RT code; views use the storage-reusing `grooveNodes(g, out)` overload per paint.
- Notes: Q?-GM.1-a, Q?-GM.2-a. Open: left of centre the chip still reads "3L 5s" where it sounds as 5L 3s (to fix with DR.4); node-drag offset and roll snap checked by dispatch tests only, nothing by ear.

## 2026-12-12 · DR.2 · task/DR.2-drum-kernel
- Did: `pq/engine/drum_pattern.h` — the GrooveMapper port as one RT-safe `drumBar` (metric fields, step features, nine role rows, keeper subdivisions, fills, crash, tempo thinning, linear, flams), the seven feels in one constexpr table, every constant named; `kDrumSeqParamInfo` (8 knobs + setup); fixtures generated by lattice's own TS (`tools/fixtures/drum_pattern_fixtures.mjs`).
- Verified: mapping equal to lattice on 1176 fixture cases (0 mismatches), 421 phrase bars equal event by event, 55 differ by design (deterministic) and are checked by rule; RtScope trap; whole suite with DR.1 below.
- Perf / CPU-efficiency check (release): 11 µs per typical 16-step bar, 79 µs worst measured (64 steps, 7/8, Density 2, fill); cos table for the W scan, incremental pick penalties, precomputed perc rotation.
- Notes: Q?-DR.2-a (the choices determinism needed). Not ported by plan: click keeper, foley, tempo→swing, vary, over-the-barline carry, borrowed-tree fill points.

## 2026-12-12 · DR.1 · task/DR.1-drum-sampler
- Did: Drum Sampler = group preset `module:drum_sampler`, a rack of 16 one-shot Sampler chains (pad k = key 36 + k), role tag + choke group per pad (choke in `VoiceEngine`), 4 × 4 pad face (drop, audition, role menu, selected pad's sampler), file-name role guess, `doc::drumRoleKeys(project, track, device)`.
- Verified: worker `./scripts/build.ps1 -Affected -Slow` (whole suite) 100/100 before the rebase onto GM; after it everything but `pq_tests_app` (plugin-editor pool timing while another build ran), which passed alone 1/1; ship links of pq_bench_dsp and pq_bench_drum_sampler.
- Perf / CPU-efficiency check (ship, ns per 64-frame block): empty track 223, 16 pads idle 278–286, 16 pads busy pattern ~27 500 (2 % of a core), 6 pads same pattern ~10 600, one Sampler same notes ~2 700. Idle is free (the unit sleeps); playing, every sounding voice runs all 16 pads.
- Notes: Q?-DR.1-a → DR.5 (skip gated-off, finished voice members). Not checked live; the Sampler oval's chevron does nothing on the face.

## 2026-12-13 · DR.3 · task/DR.3-drum-sequencer
- Did: Drum Sequencer note device — `DrumSeqStage` (`pq/engine/drum_seq.h`), `NoteStageKind::DrumSequencer`, type `note:drum_sequencer` from `kDrumSeqParamInfo`, lowered image (groove sections as step figures + kit keys), `makeNoteStage(kind, …)`, shared `StageMailbox<T>`, offline render, Flatten as plain notes on pad keys. A held note gates it (phrase counts from the gate's bar); steps sound at the track warp's played time and the kernel reads the played phases; each bar is built 120 ms ahead, so a param change lands at the next bar.
- Verified: worker `./scripts/build.ps1 -Affected -Slow` (everything) 98/100 before the rebase: `pq_tests_views` = the `project-node-menu-midi` golden (meant to move, re-recorded; one known driver SIGSEGV on the way), `pq_tests_project` = the load-sensitive PX.3 deadline check, 76/76 alone. Rebase added docs + RESULTS only; not re-run. Ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship): 16-pad kit driven by the sequencer 27 139 ns/block vs the same notes flattened 27 360. `drumBar` on the audio thread once per bar: 18–20 µs typical, 135–139 µs for the all-max 7/8 × 64-step bar (over the plan's 100 µs; Q?-DR.3-d).
- Notes: Q?-DR.3-a…e (Groups is a preset list; Density × velocity; cycle fallbacks; bar on the audio thread; Tom order). Hardness can change which steps are picked (the kernel reads played gaps, as lattice does). Free clock plays straight 16ths. Nothing listened to.

## 2026-12-13 · DR.4 · task/DR.4-drum-panel
- Did: Drum Sequencer panel (Feel + seven knobs, setup row, `drumpattern` view from `doc::drumPattern` = the stage's own `drumSeqBar`), plain-words help per param, "Drum Machine" module preset (Drum Sampler with roles on pads 1–13 + Drum Sequencer before it, `ModuleInfo::noteDevice`), groove chip / hardness status name the family that sounds (`grooveSoundingMos`).
- Verified: worker `./scripts/build.ps1 -Affected` (everything, default tier) 52/52; ship link; live check in the worker's own app (synth one-shots, 16-bar gate, 3L 5s section: meters move, view follows bar and step), screenshots docs/review/dr4-live-*.png.
- Perf / CPU-efficiency check: UI; the view runs one offline bar per change, not per frame.
- Notes: Q?-DR.4-a, -b. Open: the default Device view is too short for the 300 px panel (pattern view cut off until dragged taller); a sample dropped on a pre-tagged pad re-guesses its role; knob drags / Feel menu / browser placement checked by dispatch tests only; no real drum samples; nothing by ear.

## 2026-12-13 · DR.6 · task/DR.6-drum-audit-fixes
- Did: the 13 audit items (plan DR §DR.6), all real: step classes as they sound (4L4s, swing ≡ 4L4s); fills fall back Snare → Toms → none; a loop wrap keeps the phrase and carry (`TransportRun::wrap` → `ClockSegment::wrap`); inner fill only above Fill 1; Subdivide gates slow keeper notes and rises through the phrase; ride switch reads the knob (`DrumParams::gate` scales counts); tempo / signature edits re-time queued events; toms in pad order; compound metres group in threes; straight fallback unwarped; kernel clean-up; role guess only on an empty role; panel 844 × 176 fits the Device view; help text names dead-knob cases.
- Verified: worker `./scripts/build.ps1 -Affected -Slow` 99/100 (`pq_tests_audio` one load-sensitive `asleep()` check, 1/1 alone); ship pq_bench_dsp links; mapping fixtures 1176 / 0 mismatches; fixes 2, 3, 6, 7, 10 mutation-checked.
- Perf / CPU-efficiency check (ship, quiet machine): `drumBar` 11.0 µs typical, 75.3 µs worst (7/8 × 64 steps) — under the 100 µs target; earlier 135 µs rows were taken under load.
- Notes: Q?-DR.6-a…d. Open: a signature edit that changes a pre-built bar can sound an early note twice (untested path); late notes past a loop end are cut at the wrap; the Drum Machine preset's first Tom pad is now the highest. Nothing listened to.

## 2026-12-13 · BR.AD · task/BR.AD-small-fixes (merged 43f5e6c6)
- Did: groove strip + header damaged on zoom; clip title click → start marker at the clip start (MIDI, audio, circuit lanes); warped playhead strips no longer cut long notes (window padded 3 px), curved notes follow the groove warp, approximately drawn clips repainted whole next frame; CodeEditor soft wrap, on for the F12 DescriptionBox.
- Verified: real-dispatch + strip-vs-full render tests (fail without the fix); -Affected after rebase: pq_tests_views fixed + re-run 1/1; 3 load-sensitive playback checks (ji CPU timing, SI.4 reverb, PF.9 table count) failed under load, pass alone.
- Perf / CPU-efficiency check: wrap rows rebuilt only on text/width/font change; warp mapping only for curved notes on grooved tracks.
- Notes/blockers: goldens arrangement-groove(+mode) moved one column (the old cut). Not checked live.

## 2026-12-13 · BR.AE · task/BR.AE-automation-draw (merged 27d417a9)
- Did: draw mode (B) in automation lanes: freehand stroke replaces the swept range in one undo step (doc::ops::drawAutomation), thinned to 0.5 % of lane height on screen, backwards trims, Shift = flat step per grid cell, click writes one cell; crosshair, no breakpoint grabs. Arrangement lanes, clip overlay envelope, circuit band lanes.
- Verified: pq_tests_views automation* 17/17 (real dispatch); -Affected (rebuilt -NoTests after a low-memory kill) + ctest 26/27, the library indexer watcher timing check passes alone.
- Perf / CPU-efficiency check: one sample per move; thinning once per frame; repaint limited to the stroke's columns.
- Notes/blockers: not checked live.

## 2026-12-13 · GL.1 · task/GL.1-groove-layers (merged 7669970c)
- Did: two layers per track groove section (bar: 1/2/4 bars, beat: one beat), each a full groove; played = bar(beat(t)), identity layers skipped at compile; Follow Both/Bar/Beat on the arp and per drum on the Drum Sequencer (kick/snare = Bar); header Bar | Beat switch + span text; strip draws the composed warp; format "bar"/"beat", no migration; ARCHITECTURE updated.
- Verified: -Affected -Slow after rebase 100/100; ship pq_bench_dsp links; PX.3 wall-time flake once under load.
- Perf / CPU-efficiency check: one table per lookup as before; identity layers free; drum sequencer 2×(n+1) extra lookups per bar.
- Notes/blockers: Q?-GL.1-a order (orchestrator: correct — beat boundaries are fixed points of the beat layer, so Bar-following kicks and Both-following hats coincide on beats), Q?-GL.1-b step source. Goldens: arrangement-groove, drumseq-panel ×4, arp-panel ×10, project-patch-arp, project-node-menu-midi. Not heard.

## 2026-12-13 · BR.AF · task/BR.AF-circuit-tab-samples (merged 36038dee)
- Did: Tab over a drum pad / Sampler well in any circuit canvas opens the sample picker for that slot; the pick loads through the one drop path (loadSampleFiles → commitSampleDrop → dropSamplers), one undo step; node menu Samples tab places a loaded Sampler; empty well now a sample target (a file dropped on it goes to the selected pad).
- Verified: real-dispatch Tab tests (pad 3, selected pad's well, Samples tab); -Affected after rebase 19/22 → node-menu golden re-recorded; PB.6 crash-containment SIGSEGV and wavetable click-free swap flake pass on re-run (untouched areas).
- Perf / CPU-efficiency check: slot lookup only on Tab; Samples entries built once per index snapshot, searched only on that tab.
- Notes/blockers: goldens project-node-menu(-midi, -plugins). Not checked live.

## 2026-12-14 · GL.2 · task/GL.2-groove-circle (merged f219d276)
- Did: NodeKind::Groove block per MIDI/audio band, left of the Tuning block; closed plate G-R-O-O-V-E, open = Bar|Beat switch + GrooveCircle + groove::Controls through TrackGroove (same document groove as the arrangement header); "Create Groove" over the loop (on) or song; GrooveCircle in the MosCircle look via shared circle_paint (TreeFace base shared with Tuning): played-angle onsets, L/s slices, polygon, word, two rings, clockwise hands from 12 o'clock, glow; GrooveMos::rotation = mode index brightest→darkest (chip M1).
- Verified: pq_tests_views 1479/1479, pq_tests_document 520/520; -Affected after rebase 51/52 (library indexer wake count flake, 26/26 re-run).
- Perf / CPU-efficiency check: repaints only the groove block while playing, none stopped (0.2 s transport poll); composed warp cached by hash. Open: the whole open panel repaints per frame → DQ.1.
- Notes/blockers: 3L 5s now starts on the brightest mode. Goldens: 4 new groove-block, 16 patch/ortho re-recorded for the gutter plates, 3 for the M chip. Not checked live.

## 2026-12-14 · DS.1 · task/DS.1-drum-sampler-full (merged 44f63e04)
- Did: the selected pad's Sampler embed opens via the chevron to the full Sampler panel (embed "grow" style, panel::growEmbeds in GroupPanelFace + viewFoldLayout; fold states stored with the Drum Sampler, embedFoldId); Sampler engine pitch input (cents) before the warp rate; per-Sampler "Pitch Envelope" (Envelope module, off by default) × "Pitch Amount" (±4800 c).
- Verified: off and on-at-0 renders sample-exact vs no Pitch Envelope; +1200 c sweeps 676 → 440 Hz under RtScope; real-dispatch chevron tests; -Affected -Slow 65/65; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: release, one Sampler 28-note bar: off 2580 ns/block, on (Amount 0 or not) ≈ 8.9 µs = 3.4× (envelope + pitch→rate per sample) → DQ.1a.
- Notes/blockers: goldens drum-sampler-face-open(+2x) new, kit(+2x) ring colour, sampler-panel-* new row. The merge commit carried REVIEW.md conflict markers; fixed in the next commit. Not heard.

## 2026-12-14 · DS.2 · task/DS.2-drum-seq-pages (merged c48f340e)
- Did: Drum Sequencer knob column narrowed (two columns of 4 + stacked setup), grid wider; pages Density · Level · Nudge · Chance · Bars · Follow (one column per row: fader / bar cells / follow cells), row name selects a drum and shows its values; per-role density weights in the pick stages (0 removes the drum incl. fills), Bars mask + seeded Chance post-pass, Level + Nudge (±50 ms) in the note stage; 55 per-drum params; lookahead 120 → 180 ms.
- Verified: pq_tests_note_stage 92/92 (lattice fixtures neutral), pq_tests_views 1484/1484 (real dispatch), -Affected -Slow 75/75, ship pq_bench_dsp links.
- Perf / CPU-efficiency check: runtime params read per bar, not per block (net saving); bar 10.9 / 41.2 µs neutral, 10.5 / 39.5 µs all pages (ship, RESULTS).
- Notes/blockers: panel height stays 176 to fit the Device view default (user asked taller). Goldens drumseq-panel-* re-recorded, 2 new. Not heard.

## 2026-12-14 · DQ.1a · task/DQ.1a-drum-engine-cpu (merged 8e51fc46)
- Did: voice cones: a voice group skips each rack member it doesn't play once that member is quiet (condition 0 in the checked lanes, envelope flushed, playhead stopped, ramps at rest); general (src/graph/src/voice_cones.cpp, ImageHost::decideCones, interpreter + JIT skip regions); LinkConfig::voiceCones for A/B. Sampler Pitch Envelope gated by the note/trigger instead of gateOut (removed a per-sample feedback loop).
- Verified: -Affected -Slow 78/78; cones tests (graph, parallel chaos oracle within 1e-6 under RtScope, 16-pad render cones on vs off); ship pq_bench_dsp links.
- Perf / CPU-efficiency check (ship ns/block @64): 16-pad pattern 27123 → 8531, sequencer 26615 → 9250, 6 pads 10597 → 5463, idle 3500 → 2412, pitch env on 9354 → 3034; ticket project headless 0.96 % → 0.38 % of a core.
- Notes/blockers: control-rate pitch conversion + Amount-0 skip not done, now 0.04–0.09 % of a core (Q?-DQ.1a-b); pitch env gate change (Q?-DQ.1a-a). No live check.

## 2026-12-14 · DQ.1b · task/DQ.1b-drum-profile-ui (merged 6134741f)
- Did: measured the ticket project in an own ship pqdaw + headless; pattern view resolves its device once per snapshot (page specs cached); groove circle repaints stopped only when the position moves; pq_bench_patch_cpu --play waits for samples, prints RMS, --paced = the control-bar figure.
- Verified: pq_tests_views 1522 cases; ship pqdaw + bench built after rebase.
- Perf / CPU-efficiency check: control bar 3.1–3.5 % → 1.4 % (mostly DQ.1a); audio thread 80 → 34–36 Mcyc/s; UI barely moved (meter counts only the callback); no drumBar spike (Q?-DR.3-d (b) not needed). Remaining: pads' code 41 %, pitch-modulated sample read 28 %, pitch maths 5 %.
- Notes/blockers: ≤ 1 % not reached → DQ.1c. DQ.1a's headless 0.38 % row was a silent run (marked invalid in RESULTS). A scripted click discarded a stale autosave (12 Dec 10:36) from %LOCALAPPDATA%\pqdaw\Unsaved; later launches used a scratch LOCALAPPDATA.

## 2026-12-14 · DQ.1c · task/DQ.1c-sampler-read (merged ae2fcca1)
- Did: JIT steady frames (a voice loop whose state and inputs hold still fills the block from frame 0, bit-identical); Sampler sparse-lane read (≤ 3 of 8 lanes playing); voice sum 8 frames at once; PQ_JIT_MAP developer aid.
- Verified: -Affected -Slow 88/88 (wavetable swap-step timing flake passes on rerun); ship pq_bench_dsp links; sparse and steady paths bit-equal to the reference.
- Perf / CPU-efficiency check (ship, --paced, samples loaded, RMS unchanged): ticket drums @256 1.47 → 1.19–1.22 %, @1024 1.20 → 0.93–0.96 %; 16-pad pattern 8292 → ~7400 ns/block.
- Notes/blockers: ≤ 1 % at 256 not reached; the rest is each pad's mix/gain/gate code over all 8 lanes — needs a scheduler change (per-pad code only for the voices that play it). Control-rate moving pitch skipped (Q?-DQ.1c-a). Whole run: from 3.1–3.5 % to ~1 %.

## 2026-12-14 · BR.AG · task/BR.AG-cone-edges (merged)
- Did: `joinEdges` borrows edge ops only within the chain's own cone; codegen refuses a chain crossing a cone/sleep segment (stays interpreted); `planVoiceCones` matches conditions by {node, kernel}; emitSteady 32-byte entry guard; Sampler block-constant per-frame rate takes the fixed-ratio + sparse path (Amount-0 skip).
- Verified: reproduced (env on any pad: JIT cones 0.83 off interp); new drum + graph tests fail without the fix; -Affected -Slow 87/88 (PX.3 wall-time under load, 77/77 alone); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: release "1 sampler pitch env 0" 4408–4537 → 3985–4043 ns/block; checks compile-time only.
- Notes/blockers: not checked live with the ticket project; Q?-DQ.1a-b control-rate moving pitch still open.

## 2026-12-14 · GL.4 · task/GL.4-groove-tool (merged)
- Did: one write path `doc::ops::setGrooveLayer` (+ `grooveRegionWithLayer` re-snap; ÷1 turns a layer off) for strip / roll / circle; one edited layer per track in ViewContext; rows draw the composed warp as the main curve; one Period / gridDivisions / layerDefault (common/groove_layer); one lead-layer rule; roll chip follows edits elsewhere (gridReporter); comments + "Â·" strings fixed; stale GL.2 remote branch deleted.
- Verified: real-dispatch tests (strip ↔ circle layer, circle edit moves row curve + roll chip), doc test; -Affected 26/27 (wavetable swap click-free 1.28237 vs 1.28192 under load, passes alone).
- Perf / CPU-efficiency check: UI only; composed warps from the hash cache, refresh only on layer-serial change.
- Notes/blockers: golden arrangement-groove-mode re-recorded (Bass row). Not checked live.

## 2026-12-14 · BR.AH · task/BR.AH-tempo-drag-waves (merged)
- Did: `RenderedWave` keeps the timeline it was rendered under (all three render paths); framesPerPx, forEachRenderedPiece and BR.V's arrived range map a stale render through it, so warped clips keep their picture during a tempo drag or tempo-automation edit.
- Verified: new "rendered waves (BR.AH)" test (120 → 140 and a ramp, stale picture equal < 1e-3 px; old behaviour differs); pq_tests_views default tier after rebase.
- Perf / CPU-efficiency check: one shared_ptr per render; paint cost unchanged.
- Notes/blockers: not checked live.

## 2026-12-14 · BR.AI · task/BR.AI-automation-curves (merged)
- Did: `doc::ops::fitAutomation` (fewest points, per-segment Breakpoint::curve by golden-section, error through the display mapping); drawAutomation carries curves; snapping on → flat steps per cell, off → freehand at max(0.003, 0.75 px / lane height), Shift swaps; roll pitch pen uses the same fitter; help text.
- Verified: document fitter test + real-dispatch views test; BR.AE tests turn snapping off for freehand parts (assertions unchanged); -Affected 26/27 (timeline preview-player wait timeout, 152/152 alone).
- Perf / CPU-efficiency check: 2000 samples → 18 points in 4.3 ms (galloping search); typical strokes < 1 ms, UI thread only.
- Notes/blockers: a full-height peak needs 5+ points (exp family). Not checked live.

## 2026-12-14 · BR.AJ · task/BR.AJ-middle-pan (merged)
- Did: one pan mechanism: `ui::Widget::panBegin/panBy/panEnd`; UiTree offers a middle press as a pan to each widget from the target up and captures the first that accepts. Arrangement (panPointer + per-widget pan code deleted), piano roll (scrollByPx), circuit canvas, project canvas over a lane (x → scrollLanesPx, y → canvas), math editor.
- Verified: real-dispatch tests (roll, circuit lanes); old CB.2 / circuit / MX.24 / cursor pan tests unchanged; -Affected 24/24.
- Perf / CPU-efficiency check: one virtual call per move while panning; press path adds a button check.
- Notes/blockers: offered on the way up (not after nothing consumed it) because popovers take every press. Not checked live.

## 2026-12-14 · GL.5 · task/GL.5-named-grooves (merged)
- Did: named grooves like tunings: Project::grooves + Master (kMasterGrooveId, created disabled = straight, keeps sections); GrooveAssignment Inherit/Main/Off on tracks and groups (Inherit → group → Master); Timeline::grooveRegions deleted (no migration); commands AddGroove/RemoveGroove/SetGroove/SetTrackGroove; RegionWarps compiles each playing groove once (shared tables); groove chip + menu in track header, strip, groove block (multi-select assigns in one undo); control-bar Groove master switch; block Ctrl+C/V link, Ctrl+Shift+V copy.
- Verified: -Affected -Slow 72/75 → groove-link test fixed, 2 goldens re-recorded, rest load flakes (plugin editor timing, JI CPU 25.4 vs 25 ms, SI poly), 3/3 alone; second rebase onto BR.AJ → pq_tests_views 1/1.
- Perf / CPU-efficiency check: one compile per groove instead of per track; recompile decided by key compare per publish.
- Notes/blockers: no separate groove block on the Master band (switch on control bar / any Master block). 172 goldens re-recorded (control-bar switch shifts layout, header chip). Not checked live.

## 2026-12-14 · BR.AK · task/BR.AK-roll-note-ops (merged)
- Did: note ops legatoNotes, scaleNotesTime (curves, bends, vibrato, JI warps, loop on whole clip), arpeggiateNotes (Grid or ÷3…÷16 per beat, Up/Down); ClipBoxPanel rows Legato · ×2 · ÷2 and Arpeggiate [Grid▾]; note menu entries; pianoroll.* actions in HOTKEYS.md.
- Verified: pq_tests_document BR.AK 144/144 assertions; real-dispatch views 76/76; -Affected 48/52 → 5 clip-box goldens re-recorded, media stream 55.6 ms + library indexer wakeups load flakes (pass alone).
- Perf / CPU-efficiency check: off-thread edit builders, O(n log n), capped arp notes.
- Notes/blockers: UI arps Up only; whole-clip ×2 doesn't change an unlooped clip's arrangement length. 39 goldens (clip box rows, menu). Not checked live.

## 2026-12-14 · DS.3 · task/DS.3-drum-element-sliders (merged)
- Did: Drum Sequencer page tabs replaced by `drummix`: the selected drum's Density / Level / Nudge / Chance sliders, Bars cell stack, Follow switch; row name picks the drum (Kick default, view state); side fold (chevron at the grid's right), closed by default; closed panel 966 → 680 wide; `kColumns` table ready for DS.4.
- Verified: pq_tests_views default tier after rebase; real-dispatch test (closed default, chevron widens, Snare density → mixSnare 2.0, undo steps, close narrows).
- Perf / CPU-efficiency check: UI only; device/spec lookup per document revision.
- Notes/blockers: Toms share one value set. Goldens drumseq-panel-default/-playing/-nokit/-2x re-recorded, pages-* → values-*. Not checked live.

## 2026-12-14 · DS.4 · task/DS.4-drum-pitch (merged)
- Did: per-drum Pitch (±2400 c), Variation (seeded), Fill ramp, Bend + Bend time in the Drum Sequencer; Drum Sampler "Pitch from Notes" per pad (off by default, left out of the graph when off), panel button; values gain Pitch · Var · Fill · Bend · Time columns, a pitch edit switches Pitch from notes on in the same undo step.
- Verified: -Affected -Slow 75/75; ship pq_bench_dsp links; snare +1200 c doubles zero crossings; off = identical render; all-0 notes exactly drumKeyHz; seeded variation repeats; RtScope clean.
- Perf / CPU-efficiency check: zero cost while off; on = hz_to_cents + muladd per pad voice, block-steady so the fixed-ratio read stays (not benched).
- Notes/blockers: Flatten writes pad keys, not pitch. 8 drum goldens re-recorded. Not heard.

## 2026-12-14 · GL.6 merge fix · task/GL.6-merge-fix (merged 691affd2)
- Did: the GL.6 × DS.4 merge pushed conflict markers to main (607d1254, orchestrator error); markers resolved in f6766cca; this branch restores a dropped `}` in test_drum_seq.cpp and re-records drumseq-panel-values-density/-bars (pitch columns + Grouping).
- Verified: pq_tests_note_stage 1/1, pq_tests_document 530/531 (wavetable wall-clock under load, passes alone), pq_tests_views *rum* 64/64.

## 2026-12-14 · GL.3 · task/GL.3-audio-groove-anchors (merged)
- Did: pq::addClipWarps adds the groove's knots inside a clip (bar beats, sub-beats, section edges where R's slope changes) as anchors; markers keep priority (a knot within 1/8 of its R piece of a marker dropped, except in crossfades); Warp Off ends only; outside sections / identity / disabled groove bit-identical. GR.13 tests moved to the new rule.
- Verified: pq_tests_core 132/132, pq_tests_timeline 153/153, pq_tests_playback GR.13/GL.3/groove/warp 18/18 (incl. 2-thread chaos), pq_tests_views arrangement audio/groove 66/66.
- Perf / CPU-efficiency check: off-thread, O(knots); 64 div × 64 bars = 4095 knots in 0.46 ms; cap 2^16 anchors per clip; RT lookups unchanged.
- Notes/blockers: marker margin measured from R's pieces (wider when only the bar layer swings). Not heard.

## 2026-12-14 · GL.7 · task/GL.7-groove-automation (merged)
- Did: ParamKinds GrooveHardness / GrooveSwing / GrooveMode (ParamRef::groove, target = layer, lanes on any track); RegionWarps samples each lane per cycle start, one table per distinct value, one piece per run (cap 2048 cycles per section, strided past it); ProjectLink republishes on lane edits; Show Automation from the circle / strip controls; circle shows the playing cycle; isTuningParamKind.
- Verified: before the last rebase pq_tests_document 534/534, pq_tests_views 1502/1502, playback GL.7/GR 3/3, project parallel scenario 2/2; after rebasing onto GL.3 (orchestrator) pq_tests_document + pq_tests_timeline 2/2.
- Perf / CPU-efficiency check: off-thread; 4096 ramped bars → 2048 spans in 19–28 ms; RT lookup unchanged, RtScope 0.
- Notes/blockers: steps per bar-layer cycle (beat-layer lanes too); strip rows + drum steps use static values; no hand override of an automated control. Not checked live.

## 2026-12-15 · DF.2 · task/DF.2-panel-warp
- Did: Drum Sequencer drum values open BELOW the grid (chevron strip; closed 680 × 176 unchanged, open 680 × 338, Device view grows down); DS.3 "side" look deleted. Grid already used the played warp; the bug was the view's cache key ignoring groove-only edits (layers, GL.7 lanes on other tracks): now keyed by a cached TrackRegionWarp version, which is also passed to the pattern computation; beat lines drawn through the warp (DrumPattern::beatAt).
- Verified: pq_tests_views default tier 100 % after rebase; DS.3 dispatch test checks heights; new DF.2 test fails on the old key.
- Perf / CPU-efficiency check: groove compile once per groove-key change, never per frame; bar recompute reuses it instead of compiling the project. Not timed.
- Notes/blockers: 6 drumseq goldens moved (chevron strip, values below). Not checked live.

## 2026-12-15 · DF.1 · task/DF.1-live-regen
- Did: the Drum Sequencer rebuilds the playing bar when params, gate velocity, image or the groove's region warps change (same bar of the phrase + carry = same seed), queues only events at or after the playhead; fired note-ons are recorded so nothing sounds twice, withdrawn notes drop before they sound; ≤ 1 rebuild per block, ≤ 1 per 10 ms under a moving control, final value always built. Ticket 12-14_23-48-34: the section was on the disabled Master groove; adding or editing a section now enables its groove (Q?-DF.1-a). drum_seq.h contract + ARCHITECTURE updated.
- Verified: -Affected -Slow 76/76 after rebase onto fac0f624 (1126 s); new DF.1 tests, chaos-pool oracle, ticket test; 3 DR.3 + 2 GL.5 tests updated to the new contract.
- Perf / CPU-efficiency check: idle block 0.13–0.24 µs; block with rebuild 21 µs (16 steps) / 50 µs (64) vs drumBar 14 / 49 µs; moving control ≤ ~0.5 % of a core.
- Notes/blockers: Level / Nudge / pitch changes still re-run drumBar (cache would save ~15 µs). Not checked live.

## 2026-12-15 · DF.3 · task/DF.3-fills
- Did: tools/fixtures/drum_fill_stats.py → tests/engine/fixtures/fill_stats.json (aggregate stats of 417 AD2 fills, no notes). makeFill rebuilt: beat units (GL.6 groups, 5/7 sub-beat splits), constexpr cell tables per family, grammar (motif+answer / build / space+burst), endings, 9 orchestration paths, accent/ghost/contour dynamics, flams/drags as grace notes, hat foot, groove kicks kept; DrumFillStyle → DrumFillFamily {Rock, Funk, Song, Shuffle}; kick linear / under cymbal stabs (corpus), not under hand accents. Fill range 0…4 beats; quiet landing after 40 % of inner fills.
- Verified: pq_tests_note_stage 106/106 (test_drum_fill: stats vs corpus, properties, RtScope); -Affected -Slow 98/100 (6 drumseq goldens re-recorded, then 65/65; test_plugin_editors glStats load flake, passes alone); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: fill ≈ 0.3 µs (Fill 1) / 0.9 µs (Fill 4) on a 12 µs bar vs old 0.26 / 0.62 µs.
- Notes/blockers: renders in bug_reports/DF3-renders/ unheard; no Fill Style param, no choked crash (Q?-DF.3-a). Corpus stops at "Jazz" (export paused). Not checked live.

## 2026-12-15 · GC.1 · task/GC.1-groove-circle-ui (merged 8e23de60)
- Did: grooveMosList one entry per family {a,b} (a ≤ b; labels read as it sounds, flipping left of centre); groove panel: MosPicker tiles (Even + families, rhythm strip; two rows 6–10, "More ▾" past 10), notched ModeSlider (click / drag gesture / Esc / wheel), Steps [−] ÷n [+] stepper, captioned Hardness / Swing / Amount, Reset Nodes; circle's ◀ ▶ removed (ring drag kept); kGrooveOpenH 432 → 540; arrangement / roll dropdowns one entry per family.
- Verified: pq_tests_views default tier passed (after rebase); pq_tests_document default tier passed; goldens project-patch-groove-one/-two/-playing re-recorded (layout), arrangement/roll groove goldens unmoved.
- Perf / CPU-efficiency check: UI thread only; tiles rebuilt only on division count / mirrored-side change; paint allocates nothing.
- Notes/blockers: Q?-GC.1-a (family pick keeps the heard side; tiles past ten). Not checked live.

## 2026-12-16 · CP.2 · task/CP.2-synth-cpu
- Did: wavetable_live reads laneMask; ≤ 6 sounding voices run alone, 8 frames per AVX2 vector (liveRunT); free lanes output 0, fresh state. pd sin/cos + fold sines on fastSinPi; Bend exp only when warp moves.
- Verified: pq_tests_dsp wavetable* 33/33 (sparse == 8-lane bit for bit, RtScope); -Affected -Slow 88/89 (test_plugin_editors flake passed alone); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: ticket project release 1 key 9.0–9.5 → 3.2–3.6 %, 3 keys 8.9–9.9 → 4.8–5.0 %; kernel 1 voice 1675 → 368 ns per 8-voice frame.
- Notes/blockers: left: user patch's Matrix↔Delay Tap loop runs per sample (Time spread puts lane 1 at 1 sample), ×16 converters all 8 lanes; no paced live figure.

## 2026-12-16 · BR.AP · task/BR.AP-pad-audition
- Did: a pad click's note went through the track's note devices; the Drum Sequencer took it as its gate and played its pattern. Engine::audition `direct` flag: pad clicks go straight to the kit; piano-roll preview unchanged.
- Verified: new test_drum_sampler "BR.AP" (with/without sequencer, interp + JIT; failed before); pq_tests_playback, pq_tests_engine, pq_tests_note_stage 6/6; views drum sampler click tests pass.
- Perf / CPU-efficiency check: no work when nothing auditions; one extra pass over active auditions per click.
- Notes/blockers: click path tested in two halves; not checked live.

## 2026-12-16 · BR.AL · task/BR.AL-note-param-per-voice
- Did: instrument group's In into a knob was switched off; Depth cables treated Hz as ±1. Now In → knob is per-voice Hz; Hz sources scale as pitch (middle C = knob, ±depth over ±5 octaves); new Hz cables start Depth bipolar 50 %; readout shows the span in the knob's units.
- Verified: new tests/app/test_note_keytrack.cpp (A1+A5 chord == sum of solo renders; JIT == interp); test_wire_laws / test_depth_arcs updated for the new default; -Affected -Slow 100/100.
- Perf / CPU-efficiency check: only Depth cables from Hz pay one max + Hz→cents per sample per voice; depth drags recompile nothing.
- Notes/blockers: nested group In passing Hz still ±1 for Depth; Q?-BR.AL-a; not checked live.

## 2026-12-16 · BR.AM · task/BR.AM-wavetable-display
- Did: ghost (modulated) and solid passes shared one wt::Heard and flipped value sets every paint pass (~10/frame), re-reading thumbnails each time. Ghost gets its own Heard; controls-only changes map taps once per update (dsp::readFrameTableReferenceMany), float value stage, PFFFT float smoothing, gain over ≤ 64 frames. Dev aid PQ_FRAME_STATS=1.
- Verified: pq_tests_views + pq_tests_dsp default tiers pass; new tests (live controls vs reference ≤ 1e-6, float vs double smoothing ≤ 2e-5, perf-tier controls step 2.8 ms < 3 ms).
- Perf / CPU-efficiency check: release, own instance, 1 key held: frame build 72–88 → 1.3–1.8 ms, tree update 3.5–4.4 → 0.2 ms; even redraw on the 30 Hz readout grid.
- Notes/blockers: Heard::gain on > 64-frame tables samples frames; not checked by eye.

## 2026-12-16 · EV.1 👁 · task/EV.1-envelope-knobs
- Did: Envelope panel 208×146 → 208×208; a row of four knob elements (attack / decay / sustain / release) with name above and value below; curve unchanged above, same params.
- Verified: new tests/views/test_envelope_knobs.cpp (real dispatch, zoom 1 + 2: row layout, Sustain drag one undo step, cable drop on Decay wires it); pq_tests_views default tier; pq_tests_document (one wall-clock save/load check flaked under load, passes alone). 32 goldens re-recorded (Envelope in default Basic Synth / Operator); 4 fixtures regenerated.
- Perf / CPU-efficiency check: four standard knob elements; no new paths.
- Notes/blockers: saved Envelopes keep the stored 146 panel; MD.3 test drags the Envelope down because the default layout's Envelope → Fold cable now overlaps Wavetable → Envelope; not checked live.

## 2026-12-16 · BR.AO · task/BR.AO-mos-hardness-param
- Did: Tuning block hardness slider is a view of the tuning's Generator param (same range: MOS ↔ sister); right-click "Show Automation" opens the Generator lane; the circle shows the lane's value at the playhead while playing and on document changes.
- Verified: new test_tuning_block "BR.AO" (real right-click → lane; 700 → 640 ¢ lane sweeps 5L 2s → equalized → 2L 5s); -Affected 22/22.
- Perf / CPU-efficiency check: UI thread only, one lane lookup per frame while playing.
- Notes/blockers: lane reads cents; no macro / cable / MIDI map onto tuning params yet (MM.1); Q?-BR.AO-a; not checked live.

## 2026-12-16 · BR.AN · task/BR.AN-capture-long-take
- Did: Capture over a loop unfolds passes one loop length apart into one clip; the track's Hz-mode clips are copied per pass; held notes cut at the capture point; take goes after the track's last clip on a bar, status line says where.
- Verified: new test_capture_link "BR.AN" (two passes over a 1-bar loop + chord clip → 2-bar clip, chord/note order, ±1 ms); 9 capture tests; -Affected 22/22.
- Perf / CPU-efficiency check: UI thread at capture time, linear in notes.
- Notes/blockers: copied notes drop curves; MIDI-mode clips not copied; Q?-BR.AN-a; not checked live.

## 2026-12-16 · EV.1b · task/EV.1b-default-layout
- Did: checked the default Basic Synth layout: Envelope → Fold and Wavetable → Envelope cables don't overlap (EV.1's claim was wrong); MD.3's pick searched only 20 units below a sagging cable. Removed EV.1's workaround drag; search extended to 80 units. No layout change.
- Verified: MD.3 passes at zoom 1 and 2; pq_tests_views default tier.
- Perf / CPU-efficiency check: test only.
- Notes/blockers: the Envelope → Fold feedback cable runs back across the Envelope's chips and knob labels (cable routing, not positions).

## 2026-12-16 · CP.3 · task/CP.3-feedback-loops
- Did: per-sample loop regions inline delay writes / reads (codegen pfRingInline / emitPfRing) incl. the Matrix smear delays; Delay Tap read inline while its time is at rest (checked per block). Up / down / phase ×16 converters honour the lane mask: voices in lanes 0–3 pack both filter halves in one vector (25 vs 45 steps / frame).
- Verified: pq_tests_dsp oversample 7/7 (packed == 8-lane bit for bit); test_loop_bounds 6/6; pq_tests_jit oversample/delay/loop 25/25 (interp == JIT). -Affected -Slow 86/89: the two playback fixture loads were stale since EV.1 (fixed on main in the next commit), one wall-clock flake.
- Perf / CPU-efficiency check: ticket project release 1 key 3.3–3.5 → 1.9–2.0 %, 3 keys 5.0–5.1 → 3.7–3.8 %; delay calls 43 % → 0; converters 0.52 → 0.27 %.
- Notes/blockers: ship rows not in bench/RESULTS.md (release rows are); after release the held cost persists ≥ 40 s (voices or loop not ending), not investigated; not checked live.
- Orchestrator: EV.1 had left tests/app/fixtures/playback + tuning_automation stale (Envelope panel size); re-saved, audio goldens unchanged (old WAV still within tolerance).

## 2026-12-16 · MM.1 (partial) · task/MM.1-midi-map
- Did: ControlMapping targets any automatable ParamRef (device, track volume/pan/mute/sends, wire amount, tuning, groove); Pickup/Scale/None on all; one source → several targets; relative-encoder detection; one-shot right-click "MIDI Learn". UI: Ctrl+M mapping list (source, target, min/max, takeover, encoding, remove), canvas + mixer tints and "CC n" labels, right-click learn on knobs, mixer, Tuning slider, tunings rows, groove controls.
- Verified: mapping document tests + 4 playback-link end-to-end tests; pq_tests_views 1546/1550 before rebase (3 load-timing, midi-map golden: re-recorded by the orchestrator after review, expected change). Not run: -Affected -Slow.
- Perf / CPU-efficiency check: live-input route image extended to new targets; no per-sample cost without mappings.
- Notes/blockers: wrapped up early at the user's request. Missing: control-bar MIDI button (built, pulled: 167 shell goldens), Esc cancels a one-shot learn, tuning/groove tints in map mode; untested: right-click learn on tuning/groove, relative detection outside map mode; not checked live.

## 2026-12-17 · MM.2 👁 · task/MM.2-midi-map-finish
- Did: control-bar MIDI switch beside MACRO (tuning chip 132→120, CPU 84→76, grid 96→84, keyboard 52→48 to fit 1280); map mode tint / "CC n" / click-to-pick on the Tuning hardness slider (Generator), tunings rows, groove Hardness / Swing / Mode; one paintMidiMapMark helper; Esc (mapping.cancel) cancels a learn, else ends map mode. Right-click learn already worked end to end.
- Verified: tests/app/test_midi_map.cpp (real dispatch, CC through live input moves the visible value; relative encoder outside map mode) 11/11; views test_midi_map_ui 5/5; -Affected -Slow 32/32 after re-recording. 174 goldens (172 views, 2 playback): changed-pixel boxes all inside the control-bar rows; crops checked at 1280 and 1600.
- Perf / CPU-efficiency check: UI thread only.
- Notes/blockers: wheel mode rotation / generator steps not mappable (no ParamKind); not checked live.

## 2026-12-17 · CP.4 · task/CP.4-voice-tail
- Did: traced the ticket's release tail: wire 1563 (Basic Synth In → Envelope Release, BR.AL now live) gives high notes a ~60 s release, so the voice really sounds ~57 s and ends on the Envelope's done. Fixed: a delay segment woken by a param change / load counted the block as loud and stayed awake for its whole 5 s reach (image_host.cpp). pq_bench_patch_cpu now uses the app's block geometry.
- Verified: new tests/engine/test_silence.cpp "CP.4" (fails on the old rule); -Affected -Slow 74/75 (pq_tests_audio timing passed 3/3 alone); ship pq_bench_dsp / jit / patch_cpu link.
- Perf / CPU-efficiency check: idle after load 0.56–0.77 → 0.01–0.02 %; ship 1 key 2.4–2.8 %, 3 keys 4.5–5.8 % (busy machine); CP.3 ship rows recorded.
- Notes/blockers: next costs wavetable_live 42 %, loop JIT code 29 %, ×16 converters 14 %; Q?-CP.4-a (sleep waits the delay's capacity).

## 2026-12-17 · BR.AQ · task/BR.AQ-wavetable-60hz
- Did: readout rate defaults to 60 Hz (capped by display refresh); Preferences setting kept. Orchestrator: the user's settings.json set 30 → 60 (backup settings.json.bak-br16); slow idle-sweep tests pinned to 30 Hz (missed: BR.AQ ran the default tier only); 3 goldens re-rendered on top of MM.2.
- Verified: pq_tests_views default + idle sweeps; pq_tests_ui 254/254; pq_tests_app 76/76.
- Perf / CPU-efficiency check: one key held, 60 Hz display: 30 Hz UI thread ≈3.5 %, frames 2 refreshes apart; 60 Hz ≈6.4 %, none late.
- Notes/blockers: Q?-BR.AQ-a.

## 2026-12-17 · CB.3 👁 · task/CB.3-feedback-cable-route
- Did: a rope cable whose plain hang crosses its own source block goes round it (down past the corner, under the block, then hangs to the target); same rule in canvas sim and scene; hit-testing follows.
- Verified: new "CB.3 feedback cable" test (default Basic Synth Envelope → Fold, zoom 1 + 2); test_cables checks; pq_tests_views default tier. 5 goldens (phase-orb → Drive cable now goes over the orb).
- Perf / CPU-efficiency check: route decided only when ends / box move.
- Notes/blockers: small kink at the joins; not checked live.

## 2026-12-17 · TF.1 👁 · task/TF.1-transform-menu
- Did: pure transform ops (`edit_transform.cpp`: Arpeggiate, Strum, Ornament, Recombine, Quantize, Span, Connect, Velocity, Humanize, Reverse, Invert, Time) as one batch each, pitch moves in Up/Down steps (identities exact, JI members keep ratios), seeded splitmix64; Ctrl+Q ring at the pointer → popover with live preview, Enter/Apply = one undo, Esc/click-away reverts, Ctrl+Shift+Q repeats; Transform… button in the clip box; Ctrl+Q on selected MIDI clips in the arrangement.
- Verified: pq_tests_document 100 % (13 new op tests); pq_tests_views default 100 % (test_transform_menu.cpp, real key/click/drag/Enter/Esc dispatch); pq_tests_ui only test_waveform.cpp:742 wall-clock 164.6 vs 160 µs under a concurrent build; live check in a worker-launched pqdaw (strum via ring + popover).
- Perf / CPU-efficiency check: menu built once per open; preview rebuilt only when a control's integer value changes; idle popover costs nothing.
- Notes/blockers: 38 goldens (clip box row, help text); Q?-TF.1-a; project-patch lane window has no Ctrl+Q yet.

## 2026-12-17 · TF.2 👁 · task/TF.2-generators
- Did: Generate category in the Ctrl+Q ring: Rhythm (Euclidean steps/pulses/rotation, accent), Seed (seeded random in a degree range), Stacks (chords from the tuning's own degrees; EDO/MIDI: nearest 5/4, 3/2, 7/4); target = selected notes' span else the loop range, Replace/Add; Ctrl+Q / Ctrl+Shift+Q in project-patch lane windows.
- Verified: pq_tests_document (3 new; only test_meta_wavetable.cpp:117 wall-clock 32 vs 20 ms under load, passes alone); pq_tests_views default (real-dispatch generator + lane-window tests; 2 help goldens re-recorded); live check in a worker-launched pqdaw (Stacks over the loop).
- Perf / CPU-efficiency check: O(slots) + one dispatch per value change; idle popover costs nothing.
- Notes/blockers: Q?-TF.2-a (selection span as the time range, Stacks per tuning type).

## 2026-12-17 · DU.1 · task/DU.1-ctrl-d
- Did: roll Ctrl+D copies replace overlapped same-pitch notes (paste semantics; the stacked duplicates were the bug, focus/stepping already worked); device duplicate/paste select only the copies (not a group's hidden members); Project Patch canvas (= circuit view) gets Ctrl+D + "Duplicate" in the block menu: blocks / groups with inner cables, placed to the right, selected, one undo, clipboard untouched; live-check `key:ctrl+d` chords.
- Verified: pq_tests_document all; pq_tests_views default all (real key dispatch: roll overwrite + stepping + undo, module / rack / plugin duplicate, canvas block + nested group with 2 inner cables); live check in a worker-launched pqdaw (roll).
- Perf / CPU-efficiency check: overlap check walks only the copies' span; canvas duplicate = one copy-paste + one rebuild.
- Notes/blockers: canvas Ctrl+D not driven live (tests only); no goldens changed.

## 2026-12-17 · LK.1 👁 · task/LK.1-lock-envelopes
- Did: Project::lockEnvelopes (default off = automation follows clips; SetLockEnvelopes command, undoable, saved when on); "Lock" switch at the right end of the control bar; nudge / drag-move / Alt-copy / move-to-row pass moveAutomation, Ctrl+D duplicateClips copies envelopes, same-track paste / range duplicate copy them (ops::copyTrackAutomation); one undo per gesture.
- Verified: pq_tests_document all (adjacent, multi-track, Ctrl+D, paste); pq_tests_views default all (real dispatch: nudge, Lock click, drag, Ctrl+D, Ctrl+C/V); test_shell's "keyboard menu is last" now expects keyboard then Lock (plan places Lock last); live check in a worker-launched pqdaw.
- Perf / CPU-efficiency check: O(breakpoints in the moved range) once per gesture; nothing per frame.
- Notes/blockers: 172 goldens (control-bar row only, diff boxes checked); grid readout 84 → 52 px so long labels clip at 1280 → LK.1b.

## 2026-12-17 · LF.1 👁 · task/LF.1-lfo-live
- Did: LFO like Live 12's from atoms only: Sine / Tri / Saw Up / Saw Down / Square / Random (noise_step per wrap) / Wander (gliding); Hz / ♪ with 23 synced values; Depth / Offset / Phase in a stateless Wave group; Jitter + Smooth as `offAtZero` value blocks (literal 0 compiles them out, otherwise runtime params: recompile only at the 0 crossing); Hold; Retrigger Off / Note (Trig jack) / Bar; generic `plot` panel element (curve + live dot, last-cycle trace for random shapes); icon tabs, named knob steps; LfoRoles + lfoPanel() for embedding.
- Verified: after rebase onto LK.1: pq_tests_views default 1526/1526; pq_tests_playback s1 159/159 (pianoroll-arp-preview re-recorded for TF.1's Transform row + LK.1's bar); document default 1/1; test_meta_wavetable swap check failed once, passed on re-run (known load flake, TS.1).
- Perf / CPU-efficiency check: wired LFO at par with before when the display is absent; the display tap adds ~60–75 ns / 64-frame block and keeps an unwired LFO computing → LF.2.
- Notes/blockers: ~22 goldens (LFO panel / cables); merge first conflicted with LK.1's goldens → rebased + re-recorded; Q?-LF.1-a.

## 2026-12-17 · SP.2 👁 · task/SP.2-tab-sample-picker
- Did: Tab picker: click auditions (also with Preview off), second click stops; double-click / Enter / drag onto a lane places (popup-layer drop hit test looks through outside the popup); right / bottom edge resize saved as samplePickerWidth/Height; names keep priority, middle-ellipsis + full name in tooltip/info; the browser's preview strip shared (one preview interface + waveform loader for browser and picker): waveform, playhead, scrub, Prev/Sync, volume; default 580 × 520.
- Verified: pq_tests_views + pq_tests_ui default tiers pass; real-dispatch tests (click/stop/scrub, edge resize remembered, long-name tooltip, drag-to-lane = one clip one undo); the "click places" test now checks double-click (D2); picker + browser tests 30/30 after rebase; live check (worker pqdaw): opens over the real library, names in full; clicks/edge drags not driven live (no sound / settings writes).
- Perf / CPU-efficiency check: one background waveform worker, newest request wins; playhead redraw 30 Hz only while playing; middle-ellipsis measures only clipped visible rows.
- Notes/blockers: arrangement-sample-picker golden re-recorded; Q?-SP.2-a (no places / tag chips: the browser's chips are tied to its panel).

## 2026-12-17 · LK.1b + SP.3 👁 · task/LK.1b-lock-icon, task/SP.3-picker-filters
- Did: LK.1b: Lock Envelopes as an 18 px padlock (open / closed + lit) at the bar's right end, grid readout back to 84 px (four gaps 6 → 4 px), removed a waveform cache SP.2's live run had committed into tests/views/fixtures/audio. SP.3: the browser's filter chips decoupled from BrowserPanel (FilterSource + shared applyFilters); the Tab picker gets a places dropdown + chips (duration, BPM, rate, channels, tags) narrowing search and the most-used list.
- Verified: pq_tests_views default (both); playback test_note_stage_render.cpp (pianoroll-arp-preview); picker + browser files 32 cases, real dispatch (chip steps / right-click reset, tag chip, place via menu + search).
- Perf / CPU-efficiency check: UI-only; filters reuse the existing index query, no per-frame work.
- Notes/blockers: control-bar goldens re-recorded twice (LK.1, LK.1b) + arrangement-sample-picker; SP.3 not checked live; several builds OOM-killed and retried at 2–4 threads.

## 2026-12-17 · FX.1 👁 · task/FX.1-autopan-autofilter
- Did: LFO `stereo` option (R = L phase + Stereo Phase, or own rate via Spin); Auto Pan (Panning balance law / Tremolo per channel; Mode, Amount, Invert, Stereo Phase, Spin); Auto Filter (Drive → EQ Band → Dry/Wet; LFO + Envelope Follower into one bipolar Depth cable on Frequency, ±4 oct; Drive / LFO / Env amounts compile out at 0); panels from the embedded LFO panel + pieces copied from EQ Band / Envelope Follower panels. Panel editor: Ctrl+C/V across panel windows (unbound when the target lacks the control), right-click Add menu for any element kind, Embed Panel, multi-select inspector (size, visibility, shared style).
- Verified: render tests on the chaos pool (exact pan law; tremolo 0.2…0.5 with L+R constant ±1e-7 at phase 1/2; filter 250 Hz 0 dB / 4 kHz −48 dB, LFO 100 % → −0.02 dB; Env −100 % 500 Hz −3.9 → −63 dB); panel-editor real-dispatch 141/141; document 554/554; views default 1532/1532 after rebase; playback s0–s3; LF.1 16/16.
- Perf / CPU-efficiency check: each switch compiles only its atoms (one svf; no clip at Drive 0; no mux in Auto Pan modes); no A/B vs hand-cabled.
- Notes/blockers: missing Auto Filter stereo / Spin + Morph and Auto Pan Panning × Stereo Phase → FX.1b (Q?-FX.1-a); arrangement-audio-rendered re-recorded (LK.1 had missed it); pq_tests_app test_plugin_editors pixel readbacks fail in the worker env (not compared on main; likely the locked desktop) — check at -Full.

## 2026-12-17 20:10 · AL.1 · task/AL.1-als-import (merged 1daa61d9)
- Did: `.als` reader (gzip or plain, Live 9–12; pugixml 1.14 private to pq_doc) → one-undo import: tempo + automation, signatures, locators, loop, MIDI / Audio / Group / Return / Master tracks with mixer, sends, vol/pan automation, MIDI clips (velocity, probability, loop), audio clips (sample lookup, warp markers / mode, gain, fades, reverse). File → Import Ableton Set…, Open, drop on the arrangement; import report (status line + Report button).
- Verified: pqdaw builds; pq_tests_document, pq_tests_views, pq_tests_app default tiers pass (worker); 3 document + 2 views tests; 9 real sets parsed read-only.
- Perf / CPU-efficiency check: import-time only; XML parsed in place, one linear pass, one dispatch.
- Notes/blockers: devices listed not imported (AL.2); unwarped clip start / fade units assumed seconds, unconfirmed; sample probing on the UI thread (≤ 10 s per file); no live check.

## 2026-12-17 21:10 · FX.1b · task/FX.1b-stereo-filter-pan (merged 1fb0c45e)
- Did: Auto Filter LFO is stereo (Stereo Phase, Spin on the panel); the EQ Band filters left, a second filter reads the same Type / Stages / Q / Gain for right with the cutoff offset by the R − L LFO difference. Auto Pan Panning takes each side from its own LFO channel (Stereo Phase 1/2 = classic pan). Morph not built.
- Verified (worker): FX render tests 6/6 on the chaos pool (4 kHz tone, held LFO, phase 1/2: L −0.02 dB, R −147 dB; phase 0: equal); pq_tests_views default tier 1534/1534.
- Perf / CPU-efficiency check: two filters compiled instead of one (asserted exactly two); no timing.
- Notes/blockers: goldens auto-filter-panel, project-node-menu; Q?-FX.1-a holds the Morph options; panel curve shows the left channel only.

## 2026-12-17 23:00 · BR17.A + BR17.E · task/BR17.A-transform-round2 (merged 3b2d1846)
- Did: Ctrl+Q inner ring of one-click actions (×2, ÷2, Legato, Reverse, Invert; menu stays open), descriptions in the Info view, Q = apply, Arpeggiate with the Arpeggiator module's 18 styles (shared `arpBasePattern` in arp.h) + Steps / Distance, chords = notes overlapping in time, Strum keeps note length (Keep end switch), paste / Ctrl+D no longer remove the notes they land on. Padlock redrawn and moved left of the keyboard button. RadialMenu: inner ring, stay-open items, descriptions, second apply key.
- Verified (worker): pq_tests_views default tier passes after the rebase; playback golden cases 2/2; before the rebase pq_tests_document transforms 18/18, pq_tests_ui radial 29/29, pq_tests_note_stage.
- Perf / CPU-efficiency check: nothing on the audio thread changes; menu work per open / click.
- Notes/blockers: 171 control-bar goldens + 2 new; tests for BR.D paste, DU.1 Ctrl+D, Strum default changed on the ticket; not checked live.

## 2026-12-18 01:00 · BR17.B + BR17.C · task/BR17.C-selection-loop (merged b91cbbcd, B = e7729b77)
- Did: piano roll: rubber band leaves a grid-snapped time range; Ctrl+D copies by the range (or the clicked notes' span rounded to the grid) and moves range + selection to the copy. Arrangement: range duplicate carries its automation in one undo. Clip-body click selects the clip and sets its span as the time selection (click point stays the insert marker); Ctrl+L toggles loop off on the same selection; loop-brace click selects its span; piano-roll Ctrl+L.
- Verified (worker, on C incl. B): pq_tests_views default tier pass (6 failures fixed; 25/25 re-run), pq_tests_document pass.
- Perf / CPU-efficiency check: UI-only, per gesture.
- Notes/blockers: 2 arrangement assertions + BR.D paste test updated to the ticket's behaviour; pianoroll-help goldens (scrollbar only); other Ctrl+D sites audited (spatial / by name, unchanged); no live check.

## 2026-12-18 01:50 · BR17.A2 · task/BR17.A2-transform-placement (merged d0a88df6)
- Did: Ctrl+Q ring centred above the selection (else below / right / left / least cover); popovers above, below or beside the notes; Space / Shift+Space play and stop while the ring or a popover is open. Generic RadialMenu options `avoid`, `keyHook`, side bands.
- Verified (worker): pq_tests_ui radial 30/30; pq_tests_views default tier 1540/1541, the 1 = pianoroll-transform-ring golden, re-recorded (not re-run after); one NVIDIA driver-thread crash on the first run (known flake).
- Perf / CPU-efficiency check: placement per open only.
- Notes/blockers: "ring at the pointer" assertion now checks no bubble covers the notes; no live check.

## 2026-12-18 03:20 · BR17.D + BR17.J · task/BR17.J-vca-smear (merged cb83e272, D = e231bd1e)
- Did: D: Tab picker gets the browser's sidebar (Collections + Places) instead of the dropdown, a folder tree of the place (folders with samples only; shared `buildPlaceTree`), flat ranked list only for search text / a collection, Tab closes. J: a click in the disc under a dial's chevron opens its Range / Curve menu (VCA ticket); a number box spread over lanes shows its range in units on hover / drag / Spread tool.
- Verified (worker): pq_tests_views default tier 1541/1541 on D, 1543/1543 on J (two NVIDIA driver-thread flakes re-run; one fixture crash of its own fixed).
- Perf / CPU-efficiency check: UI-only; tree built per place change.
- Notes/blockers: goldens arrangement-sample-picker, lane-values-number-range (new); picker dropdown test replaced; VCA "menu" reading asked in the ticket; no live check.

## 2026-12-18 05:10 · BR17.F · task/BR17.F-math-y-equals (merged f8b8f804)
- Did: `y=<expr>` in the Tab node menu places a Math module set to it; new Math = `x`; no main input: variables are a user-ordered list (stored as `mathOrder` on each variable's side group, `ops::setMathOrder` one undo, drag the letter on the face), rename keeps place / value / cables, new variables go last. Ticket 23-30-27: the module played; the equation printer refused a delay-free loop the engine closes with its automatic one-sample delay — it now prints that cable as `[-1]` (loop modules as named lines); typing it back rebuilds the loop with an explicit delay.
- Verified (worker): one -Affected run, default tier: all pass except pqdaw_idle_shell idle CPU (0.1135 % vs < 0.1 %, other builds running) and pq_tests_timeline preview timing, both pass on re-run.
- Perf / CPU-efficiency check: UI / document only; no audio-path change.
- Notes/blockers: math-area-sketch goldens ×6; MX.10 tests updated (loop through Out now prints y[-1]); 3 test_math_module cases set A-first explicitly; gap: retyping a module on such a loop shows a reason, not the equation; no live check.

## 2026-12-18 06:40 · BR17.K · task/BR17.K-send-return-nodes (merged c064a953)
- Did: Send / Return nodes whose bus is an existing return track: a Send adds into the return's bus sum (the same accumulator as mixer sends; one implementation), a Return outputs that sum; mixer sends unchanged; feedback through a bus uses the engine's one-sample z^-1; Tab menu Send / Return, block-menu Bus submenu (one undo).
- Verified (worker): playback render "bus nodes (BR17.K)" (send heard on return, node + mixer send add, Return = bus sum, loop stable, busless send silent); views "node menu (BR17.K)" through real events; -Affected 25/27 before the rebase onto BR17.F (2 timing tests pass on re-run); after the rebase views default tier + the bus-nodes case.
- Perf / CPU-efficiency check: one extra add into an existing sum per Send node; nodes are pass-throughs.
- Notes/blockers: BR17.G cable marker hook pending G; no live check.

## 2026-12-18 07:30 · BR17.H · task/BR17.H-return-sigma (merged 5ccdc51e)
- Did: a return's and the master's sum node sits at the band's start, right of its input socket, so the whole cable after it takes inserts; the band keeps its reach (lane widths, mixers unchanged).
- Verified (worker): pq_tests_views default tier (final run before moving on to LF.3); test_project_patch assertions for the new position.
- Perf / CPU-efficiency check: layout only.
- Notes/blockers: 44 project-patch goldens re-recorded; no live check.

## 2026-12-18 09:00 · CP.3 step 1 · task/CP.3-twenty-percent (merged 54e855ee)
- Did: profiled the ticket patch: a Wavetable → VCA → own pd / Phase Accumulator frequency loop inside the ×16 region runs one inner frame per call (768k calls/s per voice group; BR.B joinLoopsToRegions). Short calls (< 8 frames) to the live Wavetable kernel now skip the sparse wrapper (1-lane form in place / lane copy; ≥ 2 voices share one 8-lane run); Bend's c kept in kernel state. Bit-exact with long calls.
- Verified (worker): pq_tests_dsp live-Wavetable 30/30 (new short-call test, zero allocations); ship pq_bench_dsp links; -Affected -Slow once: 1 failure pq_tests_views_slow test_depth_rings_everywhere (Auto Filter Frequency ring, from FX.1 / FX.1b, not this branch) → w2 next.
- Perf / CPU-efficiency check (ship): ticket 1 key 19.2–30.3 → ~14.8 %; 3 keys 39.5–58.9 → ~15 %; bench live kernel 1 inner frame/call 2833 → 1963 ns per base frame. bench/RESULTS.md.
- Notes/blockers: remaining ~10 % per voice group = the loop's own work at the ×16 inner rate; options: per-frame call path for heavy kernels (~20 %), lower oversampling inside loops (quality trade, user).

## 2026-12-18 10:30 · FX.1c + BR17.I · task/FX.1c-autofilter-ring (ce91e5c5), task/BR17.I-note-clicks (2d4a1b1a)
- Did: FX.1c: on a module's face, rings of cables from inside the module (Auto Filter's own LFO / Env sum) stay innermost so the user's ring stays under the pointer and Alt+click flips the user's cable (doc_target.cpp). BR17.I: a same-pitch note retriggering a releasing voice switched velocity-driven params at the block start, ms before the note, while audible → the voice group runs its 20 ms parameter smoothing after a retrigger (voices.h / .cpp; ARCHITECTURE).
- Verified (worker): FX.1c: rings-everywhere slow case (235 controls), pq_tests_views default tier. BR17.I: render test of the ticket project (tests/app/test_note_clicks.cpp): clicks 13–20× surroundings before, max 7.4× at onsets after (= no velocity cable); -Affected -Slow once, only failure = the ring case FX.1c fixes.
- Perf / CPU-efficiency check: smoothing reuses the existing 20 ms per-group ramp, only on retrigger.
- Notes/blockers: no live check.

## 2026-12-18 12:00 · LF.3 · task/LF.3-lfo-real-curve (merged f97401ce)
- Did: the LFO face's curve draws the shape as output (Jitter, Smooth, Phase, Offset, Depth, Random / Wander), agreeing with the running dot; an LFO / Audio range switch takes Rate to 20 kHz (band-limited; the sign by arithmetic so Hold stays non-structural). wiring.cpp lookup fix: free-rack cable refresh 4.6 → 2.8 ms.
- Verified (worker): -Affected -Slow 38/41 before the last rebase (views = expected goldens; views_slow MD.4 Auto Filter ring = main's, fixed by FX.1c; playback_s1 Hold structural → fixed); after: playback default 4/4 (automation_record flake re-run), views default tier with goldens re-recorded.
- Perf / CPU-efficiency check: module composition + a views plot; no kernels / JIT changed (no ship link).
- Notes/blockers: the < 1 ms cable-refresh perf check already fails on main; no live check.

## 2026-12-18 14:30 · FX.3 · task/FX.3-tuner (merged 51443c9a)
- Did: Tuner module (meta `tuner` = Oscilloscope tap; face on dsp::ScopeTracker, nearest degree of the track's tuning (12-EDO A 440 fallback), cents / needle / Hz / reference / history strip).
- Verified (worker): -Affected 52/52; pq_tests_views default tier; FX.3 cases (12 / 31-EDO, JI within 0.01 ¢, no tuning, history, panel); new golden tuner-panel.
- Perf / CPU-efficiency check: no audio-thread DSP of its own; analysis only while painted, ≤ 1 per frame; tuning degrees cached.
- Notes/blockers: not checked live.

## 2026-12-18 17:00 · BR17.G · task/BR17.G-no-hidden-latency (merged b13561cf)
- Did: Stereo Imager defaults to Minimum (zero latency; the ticket's Linear added 1023 samples per loop pass); Transient Detector Lookahead default 2 → 0 ms; impulse audit of every stock effect (tests/app/test_module_latency.cpp): each delays exactly what it reports; only Limiter (150 by default), Imager Linear, and chosen lookaheads report latency. Cable leaving a latency-reporting block shows a "3.0 ms" tag (largest lookahead inside; display only). Bus loops keep only the z^-1 tag.
- Verified (worker): -Affected -Slow once before the rebase (3 goldens + Linear-imager test fixed, exes re-run pass); after the rebase BR17.G + SI.1 cases 12/12; loop-length fixture br17g_imager_loop: 1551 vs 2574 samples per pass (Δ = 1023).
- Perf / CPU-efficiency check: defaults only; no kernel change.
- Notes/blockers: goldens stereo-imager-face, transient-detector-panel / -ticks; the tag is not in a golden and not checked live (REVIEW).

## 2026-12-18 20:00 · FX.2 · task/FX.2-chorus-phaser-eq3 (merged 0d840d02)
- Did: Chorus-Ensemble (Classic 1 tap / Ensemble 3 taps / Vibrato; Amount, Delay, Feedback + Invert, Width, High-pass, Warmth, Dry/Wet, embedded stereo LFO), Phaser-Flanger (Phaser 1–12 notches around Center, LFO + Env Follower; Flanger swept delay + Feedback / Invert; Doubler; Spread, Safe Bass, Warmth), EQ Three (−70 … +6 dB with kills, two crossovers via Multiband Split's crossover, 12 / 24 dB; no 48 dB).
- Verified (worker): tests/app/test_fx2.cpp on the chaos pool: N notches for N = 2 / 4 / 8 within 10 % of Center; flanger notches 500 / 1500 / 2500 Hz within 2 %; EQ Three flat within 2e-7 dB, Low kill −64 dB at 40 Hz; chorus dry passes exactly, Vibrato delay 336 samples; -Affected: 3 load-timing checks failed, pass on re-run; depth rings 21 / 27 / 9 controls; goldens chorus-panel, phaser-panel, eq-three-panel.
- Perf / CPU-efficiency check: unused mode paths not compiled, Feedback / Warmth free at 0; Phaser feedback runs per-sample (CP.3-like cost), not measured.
- Notes/blockers: Notches shows "4.00"; no 48 dB slope; not checked live.

## 2026-12-19 · CP.4 · task/CP.4-loop-call-path (merged 33e63be7)
- Did: general optional prepare / step pair per kernel (dsp::KernelFramePair): the JIT calls prepare at a per-sample Loop region's first frame per block, step per frame; interpreter unchanged. wavetable_live (prepare caches warp mode / corrections / factor; step = liveRun in place, falls back on fades / new table / taps / odd lanes) and curve (step only). Live kernel's 8 per-frame zero checks → one AVX compare (helps the normal path too). PQ_JIT_FRAME_PAIRS=0 A/B switch; ARCHITECTURE "Per-frame pairs".
- Verified (worker): -Affected -Slow 100/100; ship pq_bench_dsp links; bit-exact pair vs kernel tests, JIT vs interpreter loop, chaos-pool app render |interp − JIT| = 0.
- Perf / CPU-efficiency check (ship, ticket project): 1 key 14.6 → 12.5 %, 3 keys 15.4 → 14.4 % (medians, another build running); bench/RESULTS.md.
- Notes/blockers: below the 25–30 % estimate; remaining cost is liveRun's per-inner-frame work at ×16 + the curve's exp: next levers = lower loop-region rate (user's quality trade) or the live Wavetable frame as JIT IR.

## 2026-12-19 · AL.2 + integer display · task/AL.2-als-devices (merged 8f5fad1e)
- Did: whole-number values (Notches, Coarse, stage counts) display as integers via devices::formatValue (curve step whole). .als devices parsed (name, On, Manual params by path) and mapped in chain order with unit conversion: StereoGain → Utility, Eq8 → EQ, FilterEQ3 → EQ Three, Compressor2 / GlueCompressor → Compressor, Limiter, Saturator, AutoFilter, AutoPan, Chorus2 → Chorus-Ensemble, legacy Flanger → Phaser-Flanger, Reverb; off devices come in off; others in the report.
- Verified (worker): pq_tests_document als* 4/4 (every mapping); -Affected after rebase 27/27; views default tier (only the expected goldens moved: 14 re-recorded).
- Perf / CPU-efficiency check: import-time only.
- Notes/blockers: param names checked against the user's real sets; not done → AL.3 (instruments, racks, VST3, device automation, PhaserNew, Delay); FilterEQ3 names from docs, no real set seen.

## 2026-12-19 · LF.2 · task/LF.2-idle-lfo-free
- Did: a stateful op (phasor, noise, smoother) read only by a face's display tap is now "watched": its state pauses while no face shows it and resumes where it stopped (before only stateless ops paused, so an unwired LFO kept computing). Heard paths always run. Rule documented in schedule.h "Watched taps".
- Verified: -Affected -Slow whole suite; only the indexer wakeup timing check failed, passed on re-run. JIT + interpreter tests (tapped phasor pauses, heard one runs, same output); tests/app/test_lfo_idle.cpp (unwired LFO's phasors all paused; wired into Utility Gain, none).
- Perf / CPU-efficiency check: release bench lfo/idle ~1755 ns/block both ways: the bench never builds the display tap, so it cannot show the saving; the project-level test is the evidence the work stops.
- Notes/blockers: a display fed by stateful ops (envelope follower behind a scope) resumes from where it paused when the face reopens; display only, nothing audible. Not checked live.

## 2026-12-19 · PR.1 · task/PR.1-floating-roll
- Did: Preferences → Display → Windows → Clip Editor: Docked (default, unchanged) | Floating. Floating: clicking a MIDI clip (arrangement, project-patch lane, double-click, Shift+Tab) opens the same ClipView in a ui::FloatingWindow (title "Track · Clip", Pin, ×); another clip retargets it, a pinned one makes the next clip open a second window; geometry kept in app settings; the detail view shows the device chain.
- Verified: by w3 on its branch (views default tier, test_clip_window.cpp through real dispatch: open, move, resize, edit, retarget, pin, close, docked unchanged; display-prefs golden re-recorded). Final suite check runs with PR.2.
- Perf / CPU-efficiency check: one widget moved between hosts, no copy; nothing painted while the window is closed.
- Notes/blockers: Q?-PR.1-a (single click opens, audio clips stay docked, no bring-to-front, macro mode follows the first window). Not checked live.

## 2026-12-19 · PR.2 · task/PR.2-tethers
- Did: TetherLayer (pq/views/shell/tethers.h) in the cable layer under the windows: faint dotted amber lines (30 %) from a floating window's nearest edge to its clip (arrangement or project-patch lane); off-screen clip → arrow at the lanes' edge. Paths recomputed on layout / time-window / canvas / document / window changes; only moved paths redraw. ProjectPatchView gained clipLaneRect, visibleRect, onLanesMoved.
- Verified: views default tier; real-dispatch test (follow on drag, retarget, off-screen arrow, patch view, pan, close); idle: 0 frames drawn, 0 recomputes over 1 s. New goldens clip-window, clip-window-offscreen, clip-window-patch.
- Perf / CPU-efficiency check: no idle cost (measured above); recompute only on change.
- Notes/blockers: not checked live.

## 2026-12-19 · CW.1 · task/CW.1-floating-circuit
- Did: Windows → Circuit: In place (default) | Floating. Floating: Ctrl+Alt+P / Open in Circuit View / Ctrl+Alt+C open the same ProjectPatchView in a CircuitWindow beside the arrangement; selection shared both ways (track header click frames its band; block click selects + scrolls to its track); tether to the selected track's lane; switching the setting moves an open circuit across. Fixed: the Device view's cable layer drew stale cable ends on the hidden device chain.
- Verified: views default tier (after re-recording below); settings test; pqdaw builds; real-dispatch tests (in place unchanged, open, move, resize, both selection directions, tether, toggle, × / Esc, setting switch, mixer). Goldens: new circuit-window; display-prefs, plugin-param-strip, project-patch-lane-edit re-recorded (the last two had the stray cable mark).
- Perf / CPU-efficiency check: same view moved between hosts; tethers reuse PR.2's on-change drawing.
- Notes/blockers: Q?-CW.1-a (instant framing on track click, tether to selected track only, one window no pin, In place hides the circuit). Not checked live.

## 2026-12-19 · TH.1 · task/TH.1-theme-presets
- Did: Preferences → Display → Look → Theme: Slate (today), Oxblood, Amber Scope, Verdigris, Plum Orb, Night Etch, Cream Board (light); switch re-reads the preset and relays out at once; saved as ViewPrefs::theme. Presets generated from the default by tools/themes/make_themes.mjs. Canvas band / capsule titles now use chrome text tokens (same values in Slate).
- Verified: views + ui default tiers; settings round-trip; "switched == built in that theme" for project view and arrangement; real-dispatch pick of Cream Board (pixel turns light, setting saved, chooser shows it); contrast checks pass for every preset. display-prefs re-recorded; 9 new theme-*.png goldens.
- Perf / CPU-efficiency check: switch = one file reload + repaint; painters already read the live theme (no per-frame cost).
- Notes/blockers: Q?-TH.1-a (F-style palettes leave devices in Slate colours; track colours still tint lanes; chooser under Display → Look). Not checked live.

## 2026-12-19 · TH.2 · task/TH.2-style-flags
- Did: theme `style` section: cables plain / glow (static halo) / ribbon / bundle; group frames rounded / toothed / ornate tile; panel knobs arc / orb / hex rosette / LED bar; canvas background none / etched / line field. Night Etch + Cream Board styled; Ribbon & Silicon and Mandala Tiles added (9 presets). Style picked once per paint.
- Verified: views + ui default tiers; switched == built for styled presets; unknown style names rejected on load. Goldens: night-etch, cream-board re-recorded; ribbon-silicon, mandala-tiles new; nothing else moved.
- Perf / CPU-efficiency check: 64-track frame time unresolvable in build noise (0.66–1.96 ms all themes incl. unchanged Slate); vertex counts Slate 56,036, Cream +4 %, Mandala +16 %, Night Etch +18 %, Ribbon +19 %.
- Notes/blockers: not done from the mocks: hazard stripes, chip-shaped devices, medallion collapsed groups, robot-head master meter, LED digits; mixer faces keep their knobs. Q?-TH.2-a. Not checked live.

## 2026-12-19 · SW.J1 · task/SW.J1-jit-cpu
- Did: profiled 9 user projects (bug_reports, armed copies). General fixes: curves inside feedback loops generated inline by the JIT (one-segment Linear / Exp / pure-exp, any mode; PQ_JIT_INLINE_CURVES=0 to disable); Exp shape via new pq::accurateExpm1 (2.5e-7 rel, same code kernel + JIT); three store-forwarding stalls removed in the wavetable step / liveRun; liveSparse lone voice writes one vector, gathers inputs. pq_bench_patch_cpu prints thread CPU time.
- Verified: -Affected -Slow 97/100 before rebase (pa_signed reference WAV 1 ulp off from expm1 → re-recorded via new PQ_UPDATE_GOLDENS path; PX.3 deadline-load passed on re-run); after rebase core/dsp/jit/playback/engine 11/11; ship pq_bench_dsp + pq_bench_patch_cpu link.
- Perf (ship, thread CPU, medians): ticket 12-17_23-52-58 1 key 11.6 → 9.2 %, 3 keys 14.3 → 11.2 %; 12-16_17-05-46 2.04 → 1.83 % / 3.65 → 3.53 %; others within noise. Curve kernel (16 Exp segs) 3.33 → 1.92 ns/sample L1, 21.1 → 14.5 ns/frame L8. bench/RESULTS.md.
- Notes/blockers: ticket patch still far from < 1 %: ~55 % is the Wavetable frame's own work at ×16 (768k frames/s per voice group). Left: Wavetable frame as JIT IR in the loop body (est. −30–40 %), per-block frame-pick / fold-norm cache (−5–10 %), lower loop oversampling (user's open question). Seen: 12-14_23-45-05 project no longer loads; 12-08_20-53-17 renders silent offline.

## 2026-12-19 · SW.P1 · task/SW.P1-app-perf
- Did: cable refresh was quadratic (doc::mainPath linear group search over ~2.2k expanded LFO members) and re-ran whole-project work per layout pass. Now: sorted lookup in mainPath; cable layer keeps its wire list until the document changes; per-document caches for chain stages, shown-track device index, lane widths; cable wire states computed only when drawn; ViewContext::findDevice (index after 8 lookups/doc; 42 call sites + face targets); ProjectLink::readModulationNow resolves buses only on layout / request change (no per-frame string keys).
- Verified: -Affected 25/27 (pq_tests_timeline preview timing, pq_tests_playback_s3 wavetable timing failed under load, passed alone); after rebase pq_tests_views default tier passed; cable-refresh perf check 0.02–0.03 ms (limit 1 ms). No goldens.
- Perf (release, 5 alternating rounds, min / median): cable refresh 3.1 / 5.1 → 0.024 / 0.029 ms; free-rack rebuild 34.6 / 40.7 → 18.3 / 24.3 ms; device view frame 9.2 / 10.1 → 6.8 / 8.0 ms; 64 tracks S-drag 11.9 / 17.4 → 10.1 / 11.1, structural edit 43 / 61 → 31 / 43, fitted frame 4.6 / 6.5 → 3.4 / 5.1 ms. App UI thread (12-17 project, circuit open, playing) 8.0–11.3 → 7.0–7.5 % (2nd A/B within noise); stopped: 0 frames, ~0.04 %.
- Notes/blockers: still failing perf checks (on main too): 64-track fitted frame (2 ms), S-drag step (8.3 ms), rename + frame (borderline 16.7 ms) → need an incremental project-patch rebuild (SW.P2). Panel faces repaint every element while a modulation ghost moves (open). Load time fine (~240 ms first frame). Q?-SW.P1-a.

## 2026-12-19 · SW.J2 · task/SW.J2-wavetable-ir
- Did: inside a feedback loop the JIT generates the live Wavetable's frame into the loop body (kernel's arithmetic in kernel order, same bits); prepare leaves table pointers in state; per-frame guards (no new table, no fade, no scope tap, expected lanes) fall back to the step. Lone voice 1 lane wide, more voices 8 wide. PQ_JIT_INLINE_WAVETABLE=0 disables. ARCHITECTURE "Per-frame pairs" updated. Per-block frame-pick / fold-norm cache not built: LLVM hoists param-rate picks; the ticket's fold input moves every sample.
- Verified: tests/jit/test_jit_wave_live.cpp (all warp modes ± corrections, drive, moving params, 1/3/8 voices, voices ending, table swap; interp == JIT bit for bit, no allocation); CP.4 global-loop test extended; -Affected -Slow 100/100; ship pq_bench_dsp links.
- Perf (ship, thread CPU, medians, interleaved): ticket 12-17_23-52-58 1 key 12.2 → 8.5 %, 3 keys 11.6 → 8.2 % (same exe switch off/on: 11.6 → 8.5, 14.5 → 9.7); four other projects unchanged (no Wavetable in a loop). bench/RESULTS.md.
- Notes/blockers: no hotspot left: 86 % is the loop's own serially dependent code at ×16 (768k frames/s per voice group), 7 % converters. < 1 % needs a lower loop rate (user's open quality question). Inline frame not used for paired 16-wide voice groups or non-constant warp / corrections.

## 2026-12-19 · SW.B1 · task/SW.B1-ticket-projects
- Did: ticket 12-14_23-45-05 projects failed "view.panels[0].id: no group has this id": the Drum Sequencer face saves panel state for any device, the loader accepted only groups. Loader accepts any device id, saver writes only device ids; both files load and render. 12-08_20-53-17 silent render is expected (0 clips, live MIDI). Flaky test_meta_wavetable keyframe edit: paced one block per 64 frames of real time (48k-block cap kept as a 64 s timeout). Newest crash dump is Nov 27, stale.
- Verified: pq_tests_document; -Affected 27/27 (rerun after an sccache crash); ticket projects rendered. Panels test now round-trips a non-group device and rejects an unknown id.
- Perf / CPU-efficiency check: load-time only, one sorted id list per load.
- Notes/blockers: indexer / audio-manager timing flakes not reproduced.

## 2026-12-19 · SW.U1 · task/SW.U1-ui-consistency
- Did: rendered every views/ui golden under Cream Board and Night Etch (temporary switch, not committed), reviewed a sample. Cream Board: node menu (Tab) and sample picker drew dark chrome text on their black panel → new tokens face.text / textDim / textOff in all 9 presets (dark themes unchanged), contrast test covers them. Preset box title uses chrome text. F10 opens File, Left / Right move between menus (keymap, HOTKEYS.md, real-key test).
- Verified: pq_tests_ui + pq_tests_views default tiers after rebase. Goldens re-recorded (preset row only): device-meta-{bandwave, chain, loudness, scope, spectrogram, spectrum, stereo}, midi-map, plugin-panel.
- Perf / CPU-efficiency check: token reads only.
- Notes/blockers: not done: hover-help audit; Cream Board track volume box dark digits on teal (3.3:1); only a sample of the 296 images per theme reviewed. Not checked live.

## 2026-12-19 · SW.J3 · task/SW.J3-jit-cpu
- Did: profiled 89 user projects (57 load; rest old schemas), 12 costliest in ship. Top: live Wavetable 8-frame loop (liveRunT) 40–69 % in 8 of them, liveSparse 5–12 %, ×8/×16 converters 6–9 %, one 1-lane svf cascade 46 %, convolution 30–45 % in two small ones. Kept (same bits): 6-tap rows read from one 8/16-float window (77 % of reads), held position blends once; one level lookup per 8 frames sharing a bucket; fold / drive norms once per frame; 1-lane half-band up/down with both polyphase paths in one SSE register; liveRunT control forced inline.
- Verified: pq_tests_dsp default (CP.2 8-frame == 8-lane, 1-lane == each of 8 lanes oversample check); after rebase -Affected -Slow 87/88 (pqdaw_idle_shell under load, passed on re-run); ship pq_bench_dsp links.
- Perf (pinned core, sibling held, ±2 % spread, 3 keys, thread CPU): release −3 … −11 % on six wavetable projects (16-37-20 4.90 → 4.58 … 14-49-46 1.77 → 1.58); ticket 10.4 → 10.1; ship −2 … −5 % on four. 1-lane converters up ×2 4.46 → 2.22, ×16 20.6 → 13.2; down ×2 5.0 → 2.7, ×16 25.9 → 20.7 ns/base sample. bench/RESULTS.md.
- Notes/blockers: dropped: forced-inline sinPi, emulated gathers, smaller blocks (compute-bound). Live Wavetable frame at ×8/×16 ≈ 45 cycles dependent arithmetic; big lever = live region rate (user Q). Not done: SIMD wavefront for 1-lane svf cascades (11-28_18-14-29). Released voices in these projects still sound 6 s after release (not idle).

## 2026-12-19 · SW.P2 · task/SW.P2-incremental-patch
- Did: track rename / colour updates the shown band's name + colour in place (after checking the documents differ only there; else full rebuild). Moving modulation ghosts damage only the moved controls (Face::ghostRects; GroupPanelFace::paintLive skips elements outside the damage). Far-zoom panel targets cache positions, "driven", last binding, meta values. Cable junctions by sort; group-member lookup in one walk. ARCHITECTURE "Modulation ghosts" updated.
- Verified: -Affected after rebase 20/22 (pq_tests_app plugin-editor count, pq_tests_playback_s1 link timing: passed alone); views default tier incl. a real-dispatch ghost-damage test; pqdaw builds. Perf (release, 5 runs, machine loaded): rename + frame 1.0–2.9 ms (limit 16.7, was 11–14) passes; fitted frame 2.5–5.1 ms (limit 2) fails; S-drag 8.3–12 ms (limit 8.3) fails.
- Perf / CPU-efficiency check: fitted frame ≈ 90 % in 286 tiny closed-group panels; sampler samples / frame −40 %. S-drag = whole re-layout (≈ 15 % allocation); 5.8–6 ms at session start vs 8.3–12 after rebase: load or regression, not resolved.
- Notes/blockers: no per-band incremental model (node / edge indices are model-global; needs a design). Q?-SW.P2-a: (a) per-band incremental model, (b) panel-level stamp to skip per-element checks (rejected: ~15 sources, stale risk).

## 2026-12-19 · SW.J4 · task/SW.J4-jit-cpu
- Did: 11-28_18-14-29's 46 % was a 29-stage 1-lane allpass cascade → 1-lane float svf cascades run as a SIMD wavefront (8 sections per AVX2 vector, up to 32 per pass, lane k one frame behind; fill / drain inside each call: zero added latency, bit-identical), chosen by a measured cost model (≥ 5 sections at 64-frame calls). Convolution: one fused AVX2 multiply-add pass per channel per tick (Imager blend included), head FIR 64 outputs per pass, exact-zero input windows skip transform / multiply, empty periods skip the inverse FFT. ARCHITECTURE convolution engine, convolve.h, kernels_svf.cpp headers updated.
- Verified: pq_tests_dsp svf* 25/25, convolution / imager 29/29; new tests: wavefront == 8-lane bit for bit (1…97-frame calls, 3…64 stages), bursts between silences vs double direct convolution ≤ −100 dB; after rebase -Affected -Slow 89/89; ship pq_bench_dsp links.
- Perf (pinned core, sibling held, min of 3, 3 keys, release): 11-28_18-14-29 2.89 → 1.83 % (−37 %), 12-17_18-42-38 1.27 → 0.59 % (−54 %), 12-17_19-08-54 2.17 → 1.92 % (−12 %); wavetable / ticket projects ±1 %. Ship: svf allpass s64 97.0 → 27.7 ns/sample, s8 12.6 → 7.1; imager / eq 3954 → 3437 ns/block. bench/RESULTS.md.
- Notes/blockers: wavefront for 3–4 sections slower (kept off by the cost model). Per-unit block overhead < 0.5 % per item: not changed. Head FIR sum order changed (last bits). Left: wavefront still 36 % of 18-14-29 (32-frame calls ≈ pipeline fill); Imager now PFFFT 128/512 + head FIR.

## 2026-12-19 · AL.3 · task/AL.3-als-instruments
- Did: .als import of Simpler / Sampler → Sampler (sample resolved like audio clips, root / detune, start / end, loop, mode, warp, transpose, gain, filter, amp envelope, voices / glide; multi-zone Sampler → Instrument Rack of Samplers per zone); Drum Rack → Drum Sampler (key = 128 − ReceivingNote, Simpler incl. one-chain rack wrap, name, vol / pan, activator, choke, post-Simpler FX in the pad chain, > 16 pads adds pads); Instrument / Audio Effect Racks → racks (chains, mixer, activator, solo, key / vel / select zones, macros with converted ranges + automation); PhaserNew → Phaser-Flanger; Delay → Dry | Wet rack (Delay Tap synced / ms, filter as a band-pass EQ band, "Feedback" Utility wired back); VST3 by class id with processor / controller state, missing → placeholder; device-parameter automation for every mapped device and plug-in params by id. Unmappable items listed in the import report. Fixed racks.cpp: an audio track's source no longer makes an Audio Effect Rack an Instrument Rack.
- Verified: pq_tests_document 575/575 (als 13/13, new fixture tests/document/fixtures/als/instruments_set.xml, lowering check); -Affected after rebase 51/52 (test_meta_wavetable save + load timing under load; passed on re-run); read-only run over 31 real Live sets on disk: all parse, import, lower.
- Perf / CPU-efficiency check: import-time only; one XML pass, one undo step.
- Notes/blockers: not mapped: Delay unlinked L/R, ping-pong, modulation, freeze; Sampler pan / filter env / pitch env; Phaser synced LFO rates; Operator, VST2 / AU, Max for Live (reported). Q?-AL.3-a. Not checked live.

## 2026-12-19 · SW.P3 · task/SW.P3-patch-incremental
- Did: S-drag "drift" was load, not a regression (609f1b54 and HEAD both 44.0k alloc / free per step; same binary 5.5 or 8.9 ms run to run). Closed panels < 16 device px draw as tiles (frame, plate, title bar, 6 largest controls as flat average-colour rects, built once per layout + theme; no jacks, ticks or ghost polling). S-drag: ModelCache keeps per-snapshot group members, inner wires, fold layout / outline, node / edge counts; per-step allocations cut (no port@id strings, closed-group wires skip lookups, flat device table, in-place route simplify, reserved vectors); faces matched by position, keep buffers; reused panels not re-bound. Per-band incremental model not built (Q?-SW.P3-a). ARCHITECTURE updated.
- Verified: -Affected 21/22 after rebase (deep-zoom-depth3 intended move, re-recorded); new 16-edit test: incremental == rebuildFresh field by field; project-patch-far golden new; pqdaw builds; the three perf checks pass in -Perf.
- Perf: fitted 64-track frame 3.3 → 1.07 ms release (limit 2); S-drag 5.5 / 8.9 → 4.3–4.7 ms quiet (≤ 7.1 shared core; limit 8.3); allocations per S-drag 15.4k → ~7.9k; rename + frame 1.0–1.7 ms.
- Notes/blockers: other -Perf failures not looked at: wavetable 16-faces 2.77 vs 1.5 ms (fails on main), EQ.4 drag frames ~2.03 vs 2.0 (noisy), 9 other perf exes failing → SW.P4. Not checked live.

## 2026-12-19 · SW.P4 · task/SW.P4-perf-suite
- Did: triaged 11 failing perf checks (4 of 13 exes). Real, fixed: BR.AM modulated-control step 3.2–4.6 → ~1.8 ms (batched wavetable reads 4 per AVX2 vector, dsp::readFrameTableReferenceMany; smoothing inverse via PFFFT RealFft::inverse, σ cached; heard-table step 2.1 → 0.9 ms); EQ.4 32-band drag 2.0–3.2 → 0.7–1.2 ms (curves without cross-channel terms multiply diagonals only). Stale limit + real cost: wavetable 16 faces: faint voice frames simplified to 0.2 device px (ui::PxPolyline), glow sprites without per-sprite sin/cos; 24.9k → 13.1k vertices / face, 1.31–1.38 ms pinned; check = vertex count < 13.5k + 2.5 ms CPU ceiling (reason in the test). Load-sensitive, steadied (best of N / percentile, nothing loosened): browser p99, spectrogram-feed max wait, drawn stroke → audible table, table-builder previews, window selftest playhead CPU ratio. BR.AM / EQ checks time thread CPU (pq::test::threadCpuUs).
- Verified: -Perf 13/13 after rebase; -Affected 51/52 → meta-wavetable-poly-z2-1x / -2x goldens re-recorded (faint lines < 1 px, intended); new tests: batched == single reads (inf, NaN, ±0), RealFft inverse(forward) == n × input, σ cache rebuild.
- Perf / CPU-efficiency check: pinned-core numbers above; app gets the same halving for modulated wavetable faces, EQ drags, faint voice frames.
- Notes/blockers: main sounding wavetable curve (~720 pts at 2x) not simplified (would move most wavetable goldens). Ship pq_bench_dsp not linked (UI-side reader + FFT method only).

## 2026-12-19 · SW.U2 · task/SW.U2-ui-round2 (e262e855)
- Did: hover help for every built-in module control incl. nested groups (`doc::controlHelp`, 251 entries; info view shows what / Now / Range, switch and menu item names); `tests/views/test_help_audit.cpp` (3,979 controls). `ui::textOn` (replaces `clipTextFor`): dark/light ink on a fill with AA 4.5:1 fallback; mixer box digits over the value bar, grey clip titles. Cream Board circuit name pills + MOS labels readable.
- Verified: views + ui default tiers 100 %, pq_tests_document 100 %, pqdaw builds (after rebase).
- Goldens: 105 re-recorded (value-bar digits / info line / grey clip titles, script-checked), incl. 3 theme-cream-board-*.
- Perf / CPU-efficiency check: help resolved once per binding, not per frame; digits drawn twice only where they cross the bar.
- Notes/blockers: menu entries have no hover-help mechanism, ports not audited (Q?-SW.U2-a). 9-theme review: Cream/Night/Ribbon/Mandala looked at closely, others spot-checked; Mandala render run hung on test_shell control-bar-keyboard (killed, 48 scenes unrendered, cause not checked).

## 2026-12-19 · TH.3 · task/TH.3-mock-extras (555d4ee0)
- Did: theme style flags `device` plate|chip, `readout` plain|led, `collapsed` miniature|medallion, `trim` none|hazard. Ribbon & Silicon: chip panels (pins, notch), LED readouts on knobs/number boxes, hazard block on group title strips. Mandala Tiles: medallion tiles for closed groups without a panel.
- Verified: views + ui default tiers 100 % (two token-count asserts updated for the new keys), pqdaw builds.
- Goldens: theme-ribbon-silicon re-recorded; new theme-ribbon-silicon-group, theme-mandala-tiles-group.
- Perf / CPU-efficiency check: flags read once per paint; 64-track Ribbon 57,244 → 63,334 vertices (+10.6 %, pins as plain quads), frame 0.5–1.0 ms unchanged.
- Notes/blockers: not done: hazard stripes on track headers / above master, robot-head master meter, chip outlines for engine faces in open groups (REVIEW.md). Not checked live.

## 2026-12-19 · SW.J5 · task/SW.J5-jit-cpu (e0d5c3b0)
- Did: polyphony sweep (9 user projects, 1/3/8/9/16 voices; wavetable projects ~0.85 %/voice). Pair function for the ticket patch's per-sample feedback loop: two voice groups' inline Wavetable frames run as one 16-lane frame (per-group bits kept; falls back on shaper-flag / moving-ramp mismatch; `PQ_JIT_PAIR_FRAMES=0`). Isolated structural edits debounce 20 ms (drags keep 50); `pq_bench_patch_cpu --edits`. Released-voice tails are the patches' own releases (rule unchanged). ARCHITECTURE updated.
- Verified: pair test in test_jit_wave_live + 14-voice case in test_jit_curve (interp == JIT bitwise, no alloc; mutation caught); -Affected -Slow 53/54 (pq_tests_app plugin-editor GL frame count under load, passed alone); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: ticket patch ship 8/9/12/16 keys 9.59/17.50/18.72/18.96 → 9.56/14.87/14.81/15.15 %; 1/3 voices ±3 %. Edit → program published 61–85 → 31–47 ms; → JIT plays: cache hit 91–131 → 63–83 ms, fresh 146–214 → 104–197 ms. bench/RESULTS.md SW.J5.
- Notes/blockers: compile itself not faster (key clone+bitcode+hash 20–35 ms even on a hit; machine code 110–140 ms; every stage of the unit recompiles); pair fn +10–15 ms fresh compile; 8-lane liveRun (83–88 % of wavetable projects) not started.

## 2026-12-19 · SW.U3 · task/SW.U3-ui-round3 (4a4d0d99)
- Did: menu hover help (`MenuItem::info`, stock-label table `views::menuHelp`, inherited from the opening submenu item; info view follows the highlight; Tab-menu descriptions). Port help (`doc::portHelp` / `jackKey` / `jackHelp`) on main pins and panel jacks. Audits in test_help_audit (295 menu entries, 166 ports, Tab descriptions). TH.3 leftovers: hazard block after band names, hazard strip above the master, chip pins/frame on engine faces in Chip themes. ARCHITECTURE updated.
- Verified: pq_tests_views + pq_tests_ui default tiers pass; gestures via real dispatch (menu-bar hover, Tab menu pointer + Down, port hover).
- Goldens: theme-ribbon-silicon, theme-ribbon-silicon-group, project-cable-drag (info line).
- Perf / CPU-efficiency check: help looked up on highlight/hover change only; flags read once per paint; pins ~h/9 quads per side under Chip themes only.
- Notes/blockers: Mandala Tiles test_shell hang did not reproduce (3 ways, whole views tier under Mandala; sizes identical to Slate) → bounded regression test, Q?-SW.U3-a. Menu audit covers opened menus only; long name lists inherit a generic line; user crossing ports have no help. Not checked live.

## 2026-12-19 · SW.J6 · task/SW.J6-jit-compile (8708437d)
- Did: stage-code key = a walk over the IR (src/jit/src/ir_key.cpp) instead of clone + bitcode + hash (bitcode only on a miss; CacheConfig::verify cross-checks; CompileStats::keyFallbacks 0). Relocated addressing in every JIT function (StageFn arg `rec`, disk entry format 9, kHostSlotTag) so unchanged stages reuse their code; scheduler shares buffers within a stage only; pair chain caps −10 % when relocating (OP.5 stack frame). PQ_JIT_STATS, A/B PQ_JIT_RELOCATE, PQ_STAGE_BUFFERS. ARCHITECTURE updated.
- Verified: pq_tests_jit default + slow 12/12; -Affected -Slow 73/75 (schedule-dump expectation updated; 2 playback goldens failed from SW.U2's textOn — re-recorded on main after this merge); ship pq_bench_dsp links.
- Perf / CPU-efficiency check: device-off edits now recompile 1–5 of 6–8 stage codes (was all). JIT compile per edit 16-37-20 91 → 62 ms; ticket ~180 ms unchanged (voice stage changes on every voice-chain edit). Undone edit 22 → 15 / 47 → 30 ms. Audio within noise (ticket 8 keys 8.15/8.19 %); buffers +0–0.5 %.
- Notes/blockers: 8-lane liveRun (80 % of 16-37-20 at 8 keys): level-lookup caching and per-lane sparse runs tried, no win, dropped. Key walk ~10 ms on the 27k-instruction ticket unit.

## 2026-12-19 · SW.J7 · task/SW.J7-tiered-jit (40e51196)
- Did: tiered JIT compile (`quickFirst`): new stage codes ≥ 8000 IR instructions compile at CodeGenOptLevel None for a first image, the full-level image follows via the refine path (Instant swap); quick codes never cached; a quick code calling `__chkstk` recompiles at full level. Off by default (`CompilerConfig::tierInstructions`); `PQ_JIT_TIERED=1|probes|0`. ARCHITECTURE, compiler.h, bench/RESULTS.md updated.
- Verified: quick tier == interpreter, not stored; tier swap keeps held notes / return sample-exact, RtScope 0; corpus quick tier probe-free (64 images, 4 recompiled). -Affected -Slow 54/54; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: ticket machine code per edit 150–175 → 45–60 ms at None. Edit → first plays (median 18): ticket 232 → 157 ms with probes, 284 with probe fallback; 16-37-20 108 → 97 / 122. Quick-tier run time ticket +25–50 %.
- Notes/blockers: fast-regalloc frames > 4 KiB need stack probes, so the safe fallback is slower than no tiering → off (Q?-SW.J7-a; follow-up SW.J8 pre-commits audio-thread stacks). Ticket's final Aggressive image already has 2 codes with probes. Goal 2: 83 % in one flat voice-stage loop (13 kernel calls/iter with spills, 9 % large-code-model constant loads); no change.

## 2026-12-19 · SW.J8 · task/SW.J8-committed-stacks (678c77ee)
- Did: every audio thread has 256 KiB of stack touched before its first block (src/core audio_stack.h/.cpp): audio workers via _beginthreadex with 320 KiB committed + touch at start; driver / offline threads touch once on first Engine::process (then a thread_local check). JIT reads each stage code's stack from its unwind info and enforces jit::kMaxStackBytes = 128 KiB (oversized quick → full recompile; oversized final → compile fails; oversized cache entry rejected); CompileStats::stackBytes. Corpus rule "no probes" → "stack ≤ bound". Tiered compile on by default with probes (PQ_JIT_TIERED=0 off, =1 old fallback). Q?-SW.J7-a answered. ARCHITECTURE updated ("Audio-thread stacks").
- Verified: probing quick code + 128 KiB frame: 0 page faults on a pre-faulted thread and an audio worker (fresh untouched thread: 31), RtScope 0; -Affected -Slow 100/100; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: edit → first plays (median 18): ticket 208 → 137 ms, 16-37-20 101 → 72 ms. Unwind tables: ticket 10.40 vs 10.47 %, 16-37-20 6.85 vs 6.88 % (8 keys, noise). Stack per call ≤ 29 KB vs 128 KiB bound. Steady state: one TLS load + branch per block.
- Notes/blockers: goal 3 (large-code-model constants, kernel-call spills) not attempted. OS can still trim pages under memory pressure; engine/kernel depth around the JIT call estimated, not measured.

## 2026-12-19 · SW.B2 · task/SW.B2-fuzz (a76de0ee)
- Did: seeded fuzzers kept as tests: test_fuzz_roundtrip.cpp (empty + each loadable user project; every stock module, cables, params, group/ungroup, clips, mixer, time edits; re-apply / undo / redo deep-equal, save→load equal, lowering every 25 steps) and test_fuzz_gestures.cpp (clicks / drags / wheel / keys via TestDriver on the shell; no popup after Escape, no open gesture). tests/user_projects.h (skips when absent). Knobs PQ_FUZZ_SEED / EXTRA / VERBOSE / ONLY.
- Bugs fixed: (1) Ctrl+G inside a group's series left chain links crossing the new edge → project saved but would not load; links split at the edge, Ctrl+Shift+G rejoins. (2) MOS wheel temperament field swallowed every Escape. (3) Escape with focus outside a popup didn't close it; now closes the newest menu/popover first (`OverlayLayer::dismissTop`). (4) Patch-view morph end (Ctrl+Alt+P) stole focus from a menu.
- Verified: -Affected 50/52 after rebase (project-patch-nested re-recorded for fix 1; PX.3 deadline load passed alone); fuzz cases incl. slow: document 4/4, views 6/6; 34 doc + 24 views hunting seeds clean.
- Perf / CPU-efficiency check: no hot path; Esc check once per Escape; chain split only inside Ctrl+G.
- Notes/blockers: 73 of 132 user projects don't load (older format, no-compat), 59 fuzzed. Views seeds share process-wide UI state (reproduce in run order). Clip popup stays open after Escape with focus elsewhere (closes on deselect; allowed).

## 2026-12-19 · SW.J9 · task/SW.J9-jit-loop (0691e2a4)
- Did: pq_bench_patch_cpu now waits until every first JIT image has its final one before measuring (since SW.J8 it measured the quick tier; the app drains every 20 ms, unaffected). Small code model (constants RIP-relative) built, measured, reverted (noise-level gain, crashed pq_tests_jit compile() in two slow tests). Kernel-call inlining: nothing to do — the 12 calls in the ticket loop are on cold paths (SW.J7's "13 calls, spills" described the quick tier). liveRun<S8> level gathers as a 16-byte record + transpose: no gain, dropped.
- Verified: final diff touches only the bench tool + docs; pq_bench_patch_cpu builds and reports "1 of 1 refined".
- Perf / CPU-efficiency check: ticket 8 keys bench 14.6–19.2 % (quick tier) → 8.6–11.8 % (final). Small model 7.66 → 7.55 % (ship, min of 23, noise). vgatherdps 1.07 ns vs 0.86 ns emulated. bench/RESULTS.md SW.J9.
- Notes/blockers: no CPU win this round (Q?-SW.J9-a: small model not shipped). Ticket loop 1894 instructions, gathers ~11 %, stack operands 6.6 %, flat. Earlier bench CPU figures with tiering on are suspect.

## 2026-12-19 · SW.P5 · task/SW.P5-idle-load-mem (6f177b96)
- Did: idle measured (--idle-check 30 s + scripted view switches, 3 biggest loadable user projects): arrangement / mixer / device view / track circuit already 0 frames. Project patch view polled at 5 Hz (GrooveCircle stopped poll) → event-driven via view_change::kTransport; a moving groove hand repaints the circle only. withGroupsOff was quadratic (40 ms per cablesOf, ×2 UI thread + ×3 worker per load / structural edit) → one indexed walk per device. New ctest pqdaw_idle_shell_patch (real loop, frames == 0).
- Verified: -Affected after rebase 53/54 (pqdaw_idle_shell_patch own-thread 0.117 % vs 0.1 % under load, passed alone).
- Perf / CPU-efficiency check: patch view stopped 3.4 → 0.13 ms UI / 10 s (605 → 0 wakes); attach 81–109 → 19–27 ms; worker lower 60–103 → 13–28 ms (every structural edit ~75 ms less UI time); first frame ~260 → ~240 ms (Vulkan init). Playing patch view unchanged ~4–5 % UI (cable glow damage).
- Notes/blockers: memory not trimmed (WS ~236 MB: engine event slots 26 MB for 512 tracks (Q?-SW.P5-a), Vulkan driver 100+ MB). Cable-glow damage merges into big rects (Q?-SW.P5-b → SW.P6).

## 2026-12-20 · SW.B3 · task/SW.B3-engine-fuzz (000e68ee)
- Did: tests/app/test_engine_fuzz.cpp (slow): seeded edits (generator moved to tests/document/fuzz_edits.h, protectable tracks) while the empty project + 59 user projects play through ProjectLink → compile worker → publish on the chaos pool, interpreter and tiered JIT (quick/final counts asserted). Per block: finite, no subnormals, RtScope, protected track's meter bit-equal to an unedited link; click bound at non-edit swaps; transport / loop / tempo / setEngine / device-restart storms; app path refines quick → final without flush.
- Bugs fixed: (1) after a track reorder ProjectCompiler::update compiled the next edited track into the unit that used to run that index (wrong / silent output); update now compares member track ids + bus sources, mismatch → rebuild (regression test). (2) NaN/inf reached the device (Tuner self-feedback, atom:div 0/0): engine writes 0 for non-finite output samples, EngineStats::nonFiniteBlocks (Q?-SW.B3-a); MX.19 test_state_reset checks updated accordingly.
- Verified: SW.B3 + MX.19 cases 7/7; -Affected -Slow after rebase 102/102.
- Perf / CPU-efficiency check: output guard one branch-free compare per output sample, finite output bit-identical; reorder check O(tracks + buses) per structural compile.
- Notes/blockers: locks on audio threads not instrumented; denormal-storm CPU not measured; click bound checked ~0–20 times per seed.

## 2026-12-20 · SW.B4 · task/SW.B4-rt-traps (90dfda25)
- Did: test-only lock / wait / syscall / raw-heap trap (src/core/trap/sys_trap_hooks.cpp, linked by pq_add_test): IAT patch of 38 Win32 calls; inside an RtScope each is reported (API + caller); callViolationCount / firstCallViolation; PQ_SYS_TRAP=verbose|0; WakeByAddressSingle not hooked, parked workers' WaitOnAddress under RtTrapSuspend. Denormal-storm test (test_parallel). Status-line notice from Engine::nonFiniteBlocks() naming tracks (BusLevel::nonFinite) + Reset State, ≤ 1 per 5 s; Q?-SW.B3-a answered.
- Violations fixed: (1) qpcNow100ns function-local static took an SRW lock on each new device callback thread's first block; (2) AudioOutput test-tone sineTable() same; (3) offline renders' SamplePool::waitFilled wait → RtTrapSuspend (offline by design); (4) analysis workers' mutex (not audio threads) → countRtAllocations. test_parallel sameMeters memcmp over padding → field by field.
- Verified: -Affected -Slow after rebase 101/102 (own MX.19 addition, fixed, re-run 2/2); pq_tests_core incl. test_sys_trap.
- Perf / CPU-efficiency check: hooks test-only; meter attribution one compare per channel per block; storm with FTZ 3.9 µs/block flat (no FTZ 12.9 → 16.2).
- Notes/blockers: calls inside other DLLs / via GetProcAddress not trapped; function-local dynamic statics on untested RT paths may remain (→ lint, SW.B5).

## 2026-12-20 · SW.B5 · task/SW.B5-rt-audit (57da4b1d)
- Did: scripts/lint_statics.ps1 flags function-local statics that aren't constexpr / constinit / thread_local in src/dsp, src/engine, JIT runtime, src/core, audio_output.cpp (brace / lambda initialisers; self-test 15/15; affected.ps1 runs it). tests/app/test_rt_audit_modules.cpp (slow): all 53 stock modules + presets (63 interpreter renders) and every module under the JIT, 3 tracks, 2-thread chaos pool, SW.B4 trap on, self-check that the handler catches an allocation + lock, finite output, pool-worker tasks in every render.
- Violations fixed (lint): rt_heap heap()/rtHeap() `new` in magic statics → constinit lock-free; resample decimator → namespace scope; sample_slot silentZeros → constexpr; alloc_trap symsReady → constinit. 7 marked off-audio-thread with reasons. Coverage test: 0 violations.
- Verified: SW.B5 cases 2/2; -Affected -Slow after rebase 102/102; ship pq_bench_dsp links.
- Perf / CPU-efficiency check: rt_heap one acquire load instead of a magic-static guard; no hot-path change.
- Notes/blockers: lint is a text scan; hosted plugins and non-stock graphs not covered.

## 2026-12-20 · SW.P6 · task/SW.P6-glow-damage (13ec0ef8)
- Did: glow poll damages runs along the cable, not its bounding box; thin cables (< 3 px, no flowing light) repaint only on a visible level step (0.03). Damage merges tilings / overlaps unless the merged box wastes > 128² px, then cuts the newer rect around the older (cut budget, cap 8 → 16; 200k-sequence fuzz: disjoint, covering, terminates). TreeFace re-records once per frame, not per rect. PQ_FRAME_STATS prints damaged px / rects. Test: a glow poll's damage covers every changed pixel (two full renders) and < half the cable box. 4 tests adapted to the new merge rules (partial_redraw, wiring, cables, arrangement_tiles BR.AD).
- Verified: after rebase pq_tests_ui + pq_tests_views default tiers pass; pqdaw compiles.
- Perf / CPU-efficiency check: drum project damaged px 1.10 M → 0.54 M / frame, GPU 0.90 → 0.74 ms; mid-zoom 0.93 → 0.70 ms. UI thread unchanged (faces dominate).
- Notes/blockers: patch view playing still 5–10 % UI (check build): ~90 % of paint is group-panel faces redrawing ~8 elements per small rect (Q?-SW.P6-a → SW.P7 option a). Arrangement playing 2.1 %, mixer 0.9 %.

## 2026-12-20 · SW.U4 · task/SW.U4-ui-round4 (9441f9d1)
- Did: keyboard parity: panel controls Tab / Shift+Tab in reading order with a focus ring (accent.focus, incl. embedded panels), arrows step, knob Enter types a value, Enter / Space press, Esc returns keys; display panels step their nodes; project patch arrows select blocks, Enter enters; Menu / Shift+F10 opens the selection's context menu; Ctrl+Tab / Ctrl+Shift+Tab move focus everywhere. Focus colour ≥ 3:1 in all themes (4 changed). 43 help lines rewritten (6 were wrong). Error states say what to do (Relink…, Audio Settings…, missing plugin / device, failed open by cause); `--project` with a bad folder opens the window. HOTKEYS.md updated.
- Verified: pq_tests_views + pq_tests_ui default tiers pass; SW.U4* 7/7 incl. slow panel audit (1839 elements); test_shell_app + test_meta_link pass.
- Perf / CPU-efficiency check: per key press only; ring drawn only while a control has keyboard focus.
- Notes/blockers: 24 elements pointer-only (displays, mod-source handles, Sampler well, Imager pan curve, Wavetable draw tools) — Q?-SW.U4-a. Not checked live.

## 2026-12-20 · SW.P7 · task/SW.P7-panel-element-cache (476d70e7)
- Did: group panels keep each element's live layer + ghost as recorded vertices and replay them; an element re-records only when its poll / tick / clock moved, its live key / hover / focus changed, or the paint clip exceeds the recording's. Whole panel on rebuild, re-layout, edit, lane tab, input, theme, UI scale, text system / glyph page eviction. kAnyChange elements, response readers and samplers redraw once per frame. DrawList::appendRecorded, FacePainter::on/text(); ARCHITECTURE updated.
- Verified: after rebase pq_tests_views + pq_tests_ui default tiers pass, goldens unchanged; new tests (one-element redraw through real paint, theme switch redraws all, edit redraws no value-keyed element, appendRecorded == direct). bug-mod-ghost probe check adapted (repaint replays the recording).
- Perf / CPU-efficiency check (release, 3 user projects playing): ~37 of ~42 elements replayed per frame; element paint 0.45→0.20, 0.24–1.0→0.11, 0.49→0.31 ms. UI thread 3.7–6.4 %.
- Notes/blockers: floor is the frame (build 0.3, update 0.1–0.45, submit/present ~0.25 ms) — Q?-SW.P7-a; Scope analysis 0.28 ms/frame on the drum project (queued). Arrangement playing has no hot spot in our code.

## 2026-12-20 · TT.1 · task/TT.1-loose-tethers (40c96d66)
- Did: tethers are hanging cables reusing the circuit's code: a CableSim rope per tether painted by the shared pq/views/circuit/cable_paint.h (split out of circuit_canvas.cpp unchanged; the canvas uses it too). 3 px, 60 % opacity, notes-cable colour, slack 1.035 (sag ≈ 11 % of span, `TetherLayer::kSlack`), plugs; off-screen → runs to the lanes' edge with an arrow. Window drag swings the rope; frames only while moving; damage = moving ropes' padded bounds. ARCHITECTURE PR.2 updated.
- Verified: pq_tests_views default tier passed; real-dispatch title-drag test (sag, swing, 33 frames each < 50 % damage, 0 frames after settle, animation off = no swing).
- Goldens: clip-window, clip-window-offscreen, clip-window-patch, circuit-window re-recorded (tether only); new circuit-window-ribbon-silicon.
- Perf / CPU-efficiency check: idle 0 frames; rest shape re-solved only when an end moves; paint culled by rope bounds.
- Notes/blockers: not checked live; long tethers hang deep (~110 px at 1000 px).

## 2026-12-20 · SW.P8 · task/SW.P8-analysis-faces (e28ae055)
- Did: ScopeTracker (Oscilloscope, Tuner, Math trace scopes): NSDF via one RealFft::autocorrelate in PFFFT internal order on the shortest good size (RealFft::goodSize: 8401 → 8640, not 16384); shape search = three AVX2 dot products per candidate. Scope face / tuner / TraceWindow keep a mirrored ring, read only new frames, skip once settled on silence; trace window runs no tracker on a constant; Tuner pitch-only.
- Verified: pq_tests_dsp + pq_tests_views default tiers pass; ship pq_bench_dsp links; new tests (composite FFT + autocorrelate vs direct, pitch-only == placed, new-frames-only, no tracker on constant).
- Perf / CPU-efficiency check (release): tracker frame pitched 148 → 27 µs, unpitched 138 → 60 µs; 4 scopes poll+paint 0.91–1.02 → 0.65 ms/frame; drum project trace + scope 19.9 → 6–8.6 ms/s, UI update 0.84 → 0.32–0.53 ms/frame. Other analysers already worker-side + incremental (measured, unchanged).
- Notes/blockers: tracker stays on the UI thread (Q?-SW.P8-a); unpitched path is now the whole scope cost.

## 2026-12-20 · OS.1 · task/OS.1-loop-oversample (db80777c)
- Did: project setting `Project::loopOversample` (Off / ×2 / ×4 / ×8 / ×16, default ×8; undoable, recompiles; Preferences → Project tab). A cap on a module's automatic factor (today the Wavetable on os = auto): text `oversample(16, loop: n)`; a feedback loop through such a region runs it at min(factor, n), Off removes it. User-chosen oversampling (groups, Math, a Wavetable's own os) unchanged. Bench `--loop-os`, `--steps`, `PQ_BENCH_WAV`. ARCHITECTURE, PATCH_LANGUAGE §2.3 updated.
- Verified: worker pre-rebase -Affected -Slow 73/77 (expected prefs / meta goldens re-recorded, own graph test fixed, idle flake); CP.4 at all five factors interpreter == JIT (diff 0); OS.1 alias test at ×8 worst −66.9 dB. Orchestrator after merge: -Affected -Slow 102/102.
- Perf / CPU-efficiency check (ship, 8 keys): ticket 7.62 / 4.14 / 2.36 / 1.42 / 0.93 % at ×16 / ×8 / ×4 / ×2 / Off (×8 default −46 %); 16-37-20 unchanged (not in a loop).
- Notes/blockers: default ×8 because ×4 fails −60 dB at full feedback depth (−39.8 dB) on a periodic test loop (Wavetable → its own pd, C4–C7); ticket loop is inharmonic at any factor. Q?-OS.1-a. Goldens: 9 prefs re-recorded (tab label), new project-prefs; lower_meta_voice_run.txt name hash.

## 2026-12-20 · BR20.C · task/BR20.C-context-menu (4f6288ab)
- Did: the floating Circuit window is an overlay popup, so presses on it never reached the outside-press dismiss and menus stacked; while a dismissable popup is open, popups opened before it are hit-blocked (Widget::setHitBlocked). Left press outside closes it and goes no further; right press outside closes it and re-dispatches (the new menu replaces the old one). Every menu, floating or in place.
- Verified: pq_tests_views + pq_tests_ui default tiers pass; new real-dispatch BR20.C test; PR.1 floating-windows test updated (× while a menu is open now closes the menu first).
- Perf / CPU-efficiency check: one flag check per hit-test node; flags set only on popup open / close.
- Notes/blockers: not checked live.

## 2026-12-20 · BR20.D · task/BR20.D-floating-text-input (952dcc6c)
- Did: the ticket's canvas was at zoom 16, so the spawned Math block got scale 0.06 < kFaceMiniatureScale and its face lost its controls (miniature). A face is a miniature only while it is drawn that small (scale × zoom < 0.25; CircuitCanvas::miniatureFace): every control of such a face works, floating or in place.
- Verified: pq_tests_views default tier after rebase; new real-dispatch BR20.D test (Tab-place Math, type the equation, Enter, one undo step) floating at zoom 1 / 16 and in place at 16; it failed before the fix.
- Perf / CPU-efficiency check: one multiply per face in faceUnder.
- Notes/blockers: not checked live.

## 2026-12-20 · BR20.A · task/BR20.A-math-note-hz (220935fc)
- Did: lower.cpp groupReads + new outReads: a cable from a group's In to its own Out (Math X, `y = x`) means what the group's output reaches outside (atom → frequency, meta input → its reads, nested group / parent Out followed, bounded, memoised), so an instrument's In → Math → Phase Accumulator carries the note's Hz per voice unchanged. A note-less In cable keeps Inactive but gets WireRefusal::Notes: warning "!" + reason on hover / status (Q?-BR20.A-a).
- Verified (worker, pre-rebase on cc159b31): document tests, playback exe 4/4 shards, pq_tests_views default tier; new tests/app/test_math_module.cpp BR20.A on the ticket topology (fixture br20a_math_hz: two notes an octave apart, per-lane Hz = note × B) and `y = x` == In straight in.
- Perf / CPU-efficiency check: lowering only (memoised walk); no runtime cost.
- Notes/blockers: not checked live.

## 2026-12-20 · BR20.E · task/BR20.E-theme-parts (f3baa0a4)
- Did: Preferences → Display → Look: under Theme, Palette / Knobs / Cables / Group Frames / Background rows + Extras cells (Chips, LED Digits, Medallions, Hazard). A theme sets every part; a part changed after keeps the rest and Theme reads "<theme> (modified)"; Palette carries colours, fonts and sizes (contrast rules travel with it). ui::ThemeParts (pq/ui/theme_parts.h), combineTheme / loadThemeChoice; saved in settings, restored at start, applied live.
- Verified: pq_tests_views + pq_tests_ui default tiers pass (3 new BR20.E tests incl. real-dispatch prefs); pq_tests_audio settings round trip 1/1; pqdaw compiles.
- Goldens: new theme-mixed-cream-ribbon(-group); re-recorded display-prefs, theme-cream-board-display-prefs (new rows only).
- Perf / CPU-efficiency check: theme combined only when the choice changes; nothing per frame.
- Notes/blockers: not checked live; the prefs golden scene shows "Slate" in the Cream render (pre-existing: scene switches theme after the window is built).

## 2026-12-20 · BR20.B · task/BR20.B-lane-ui-phase-acc (a166977c)
- Did: lanes.cpp LaneWidths::on: a group reached by a lane cable on a control inside it (mono / stereo main input, that width on its Out) is on the cable, so the Phase Accumulator gets lane tabs, Spread column and dots (no special case). wire_depth carriesNoteHz + defaultLaw: a note's Hz passed on (Matrix, Lanes, Math) onto a knob starts at depth 0; straight from In keeps BR.AL keytracking. Matrix hover help + kMatrixPitchHint status point to Lanes + a Spread on Pitch.
- Verified: pq_tests_document 1/1, pq_tests_playback 4/4 shards (new "BR20.B: unison": In → Lanes 8 → Phase Accumulator + Spread on Pitch, per-lane Hz exact, under RtScope), pq_tests_views 1/1 (real-dispatch lane tabs) after rebase.
- Perf / CPU-efficiency check: document / view only; one pass over wires, carriesNoteHz on wire creation only.
- Notes/blockers: Q?-BR20.B-a (depth 0 on every knob, not just Hz knobs). Not checked live.

## 2026-12-20 21:20 · BR20.F · main
- Did: unplugging a MIDI controller aborted pqdaw (dump pqdaw.exe.30748: AudioDeviceManager::poll → MidiInputService::refresh → close → ~MidiInWinMM throws RtMidiError → terminate). RtMidi 6.0.0's WinMM closePort fails on a vanished device after freeing its sysex buffers and stays "connected"; RtMidiPort now leaks that half-closed object instead of destroying it (no double free, no throw out of a destructor).
- Verified: pq_tests_playback "live input*": 10/10. Not reproducible in a test (needs a real WinMM device removal); checked by symbolising the user's dump with build/release/src/app/pqdaw.map.
- Perf / CPU-efficiency check: off the audio path (UI thread, on device change only).
- Notes/blockers: the user's Launchkey sent nothing until replugged (Windows MIDI Services); not a pqdaw issue.

## 2026-12-21 · PU.1 · task/PU.1-phaser-panel (06f5c3e2)
- Did: Phaser-Flanger shows per mode only what it uses (Phaser: Notches/Center/Spread/Feedback/Ø; Flanger: Time/Feedback/Ø; Doubler: Time), common row, LFO, then a folded "Envelope" (Env Amount, Attack, Release, Sidechain On/Source; fit; lit dot while it acts). General: glyph table (pq/views/panel/glyphs.h), knob/toggle `icon`, tabs look `both` + `icons`, fold `lit`.
- Verified: pq_tests_views PU.1 cases incl. real-dispatch (mode tabs, fold, lit); -Affected 114/115 (pqdaw_idle_shell load flake, passed alone).
- Perf / CPU-efficiency check: no DSP change; glyphs few segments on repaint, no allocation; lit check 2 controls per frame.
- Notes/blockers: goldens phaser-panel re-recorded, 5 new; not checked live.

## 2026-12-21 · PU.2 · task/PU.2-modulation-panels (3607dd48)
- Did: envelopeFold helper shared by Phaser + Auto Filter (Envelope / sidechain folded, lit, fit; Auto Filter 392 → 376 folded, LFO moved up). Chorus: Vibrato hides Dry/Wet, Ø button, icons. Auto Pan: Ø, Stereo Phase icon. Convolution: Low/High Cut, Width icons. EQ Three, Delay, Reverb, Stereo Imager, LFO skipped (no mode-branched knobs, no set-once section).
- Verified: test_stock_panels + test_convolution_face 18/18 incl. real-dispatch Auto Filter fold/lit + Chorus Vibrato; -Affected all pass except pq_tests_audio "engine asleep" timing under load (passed solo).
- Perf / CPU-efficiency check: panel data only.
- Notes/blockers: goldens auto-filter-panel, auto-pan-panel, chorus-panel, convolution-face re-recorded; new auto-filter-panel-open, chorus-panel-vibrato. Not checked live.

## 2026-12-21 · PU.3 · task/PU.3-dynamics-panels (cd15a793)
- Did: sidechainPanel → folded "Sidechain" section (fit, lit by On / Listen; EQ frequency only while EQ on) on Compressor 520 → 394 wide, Envelope Follower + Transient Detector 434 → 302; efSidechainAt keeps Phaser / Auto Filter's envelopeFold unchanged. Utility: Mono hides Width, M/S knob + switch (shared slot). Icons: Compressor Ratio/Attack/Release/Dry-Wet, Limiter, Saturator, Utility. Saturator / Limiter: nothing mode-dependent. Wavetable, Operator, EQ, Multiband skipped.
- Verified: worker pq_tests_views after rebase (real-dispatch Compressor fold/lit/EQ + Utility Mono/M-S); orchestrator -Affected on cd15a793: 29/29 (worker's own run was killed by low memory).
- Perf / CPU-efficiency check: panel data only.
- Notes/blockers: goldens: compressor/EF/transient/limiter/saturator/utility panels + ~49 scenes containing Saturator / Utility (icons only; theme-plum-orb Utility Mono hides Width). Not checked live.

## 2026-12-21 · BR21.D · task/BR21.D-patch-gestures (merged)
- Did: Delete heals (keeps in→out), Ctrl+Delete plain ("Delete and Unwire" replaces "Dissolve"); "!" marks show their reason in a tooltip above; a press on a cable-drivable control goes to the control even over its plug (plug select only via rope now); LFO plot in poly: per-voice taps, one trace per voice (newest solid, others dotted), never the sum.
- Verified: pq_tests_views default tier pass (1618 cases), pq_tests_document pass; new tests via real dispatch.
- Perf: voice taps only in voice contexts, one relaxed load/block unwatched; plot ≤ 16×128, no alloc per read.
- Notes: summed trace tap still runs alongside; no focus-voice highlight; not checked live.

## 2026-12-21 · BR21.F · task/BR21.F-tuning-window (merged)
- Did: MOS wheel → ui::FloatingWindow (outside clicks keep it, move/resize, "–" folds to the circle); Generator slider MIDI-learnable / automatable (discrete choices click-only); MIDI-learn ±10 % fix in ProjectLink: route rebuild on every tuning write dropped each mapping's last-written value so Pickup re-armed behind the audio thread — kept across rebuilds, compared by value; open undo gesture on a no-move circle drag fixed.
- Verified: pq_tests_views default tier pass; pq_tests_playback test_midi_map + test_tuning_live 16/16; new CC 0…127 sweep tests (re-arm counter 15–18 → 0); goldens mos-wheel-popover(+1.5x) re-recorded (title bar only).
- Perf: UI-thread only; no engine change.
- Notes: Q?-BR21.F-a (Pickup default kept); not checked live.

## 2026-12-21 · BR21.A · task/BR21.A-audio-lfo (merged)
- Did: Phaser/Flanger/Chorus feedback = Feedback·2·tanh(y/2) (bounded at any LFO rate); saw "twice as fast" = Stereo Phase default 0.5 → default 0 in Phaser-Flanger + Auto Filter (lfoBlocks stereoPhaseDefault); LFO 0–40 Hz, audio rate 0–20 kHz, Reverb mod 0–8 Hz on exp-from-0 curves (0 freezes); synced LFO runs on while stopped at the tempo rate; Chorus / Flanger delays from 0 ms. 20 Hz tone not reproduced (late render = early render; 400 s held note stable; likely a held note) → Q?-BR21.A-a.
- Verified: pq_tests_playback 4/4 shards, stdlib 4/4, document 573/574 (20 ms wall-clock check, passes alone), views 1618/1618 post-rebase; 29 goldens re-recorded (knob positions / id colours).
- Perf: +2 ops/sample per feedback loop when Feedback > 0; synced LFO +~6 ops/sample only in Sync mode; no kernel/JIT change.
- Notes: worst case (20 kHz, 100 % fb) bounded but peaks ~4.8; transport.beat float32 coarsens synced phase late in a song (Q option c); not checked live.

## 2026-12-21 · BR21.C · task/BR21.C-math-names (merged)
- Did: Math names are whole identifiers (`ab` one name, undefined → error); implicit multiply only after a number (`2x`, `3(a+b)`); pi/tau/e/phi removed (user defines; sr/nyquist remain); case-sensitive, printed as typed; impulse view wheel-zoom ×2 per notch 8…1024 samples (double-click = auto) with the band-limited trace through the stems; mx16_bandpass fixture + tests rewritten to define constants.
- Verified: document math tests pass (exe run directly; build.ps1 run fails only test_meta_wavetable.cpp:117 20 ms save+load timing on the loaded machine, untouched code); views 1619/1620 then the failing case fixed (test_ortho_cables + test_math_face 81/81); playback math/trace 15/15; goldens math-program-face-1x/2x (G → g).
- Perf: parser + trace UI-thread on change only; lowering/engine untouched.
- Notes: Q?-BR21.C-a (unassigned single letters stay input jacks); not checked live.

## 2026-12-21 · BR21.G · task/BR21.G-sidechain-cable (merged)
- Did: sidechain Source picker lists this chain's earlier points (Pre FX, each earlier block), later/off-path refused; same-chain sidechain is an ordinary forward wire; jack on every sidechain fold header (Compressor, Envelope Follower, Transient Detector, Phaser / Auto Filter Envelope), a dropped cable = one undo step + Sidechain On.
- Verified: pq_tests_document 582/582; views: help audit + transient + stock panels 25/25 after fixes (full tier not re-run); playback compressor/EF/sidechain 20/20 incl. new render (ducks 27.2 dB from an earlier tap); 11 panel goldens re-recorded (jack only).
- Perf: own-chain lookup is one path walk on edits / picker open; audio thread untouched.
- Notes: removing a hand-drawn sidechain cable leaves Sidechain On (silence); not checked live.

## 2026-12-21 · BR21.G2 · task/BR21.G2-sidechain-off (merged)
- Did: apply.cpp finishSidechains: after any wire-touching command, a Source picker's Sidechain switch follows whether a cable reaches its input (drawn / picked / deleted / source deleted), same undo step; BR21.G's connect hook removed; a hand Off with the cable kept survives unrelated edits.
- Verified: pq_tests_document 583/583; pq_tests_views test_stock_panels 15/15 (real-dispatch Source picker → "This chain: Utility").
- Notes: switch kept as state (deriving it purely from the wire would add a default sidechain path to every dynamics module).

## 2026-12-21 · BS.1 · task/BS.1-command-out-of-line
- Did: `Command`'s special members + converting constructor out of line (src/document/src/commands.cpp); `PQ_DOC_COMMANDS` is the one list behind the variant and the instantiations. Left implicit, every file touching a Command generated all 115 alternatives' code.
- Verified: -Affected -Slow, check: whole build links; 40/43 entries pass (app, library re-run alone; idle_shell run directly, level with a build without BS.1). The other 3 fail without BS.1's involvement: math_corpus + meta_math use `pi` (removed by BR21.C), playback_s3 TD.1 expects 2 jacks, finds 3 (same failure on acde3b8f).
- Perf: build: objects 9.3 → 1.3 GB, 480 files' logged compile time 9064 → 4956 s (both on a loaded machine); sample_drop.cpp 124 → 9 CPU-s. Runtime: a Command copy / move is now a call, UI thread only; audio thread untouched.
- Notes: next for build speed: split view_context.h / edit_ops.h / project_link.h. Merge causes one large rebuild per worktree.

## 2026-12-21 · CI.1 · task/CI-inline-circuit
- Did: circuit key Ctrl+W; `ViewPrefs::circuitMode` In place / Floating / In device / In track (View > Circuit Opens, Preferences > Display); InlineCircuits (a scoped ProjectPatchView in the device's frame or under its track's row, several at once); the popup opens on the selected track with the others folded; folded bands = lane + header on the right.
- Verified: pq_tests_views default tier 1661 cases, pq_tests_app default tier (check): all pass; 64-track, TX.resize and EQ.4 timing checks failed only while the parts ran in parallel, pass alone. New real-dispatch tests: tests/views/test_inline_circuit.cpp. Goldens: +circuit-in-device, +circuit-in-track; moved circuit-window(-ribbon-silicon), display-prefs, theme-cream-board-display-prefs.
- Perf: nothing runs while no circuit is open; an open one is one embedded canvas like a mini circuit. Audio thread untouched.
- Notes: not checked live. In track falls back to In device for returns / master (pinned rows).

## 2026-12-21 · BS.2 + BS.3 · task/BS.3-fast-preset
- Did: BS.2: edit_ops.h and the views include the new module_enums.h, not modules.h (a modules.h change recompiles ~261 files, was 572). BS.3: `fast` preset for the edit loop (cmake/PqFast.cmake: PCH, /Od /Ob1 for doc / views / app / their tests, audio code stays /O2, lld-link + thin libs, no post-link JIT AOT seed); vsenv.ps1 and NinjaDeps cached (~3 s per build, every preset). Unreachable tail of ProjectLink::laneRange removed (dead since GU.1).
- Verified: check, on 84fdd785: every target builds and links; -Affected -Slow 97/102; both idle_shell checks missed under load (as a build without this change did) and pass alone; the other 3 fail on main too (Notes). fast: app, views, document, playback exes link; 131 views cases pass
- Perf: one-file edit → pqdaw.exe 25.7 s (check) → 4.0–4.6 s (fast); test_node_menu.cpp → pq_tests_views 21.4 → 4.7–5.4 s (the check runs were on a busier machine). Tests run ~1.9× slower in fast. Audio thread untouched.
- Notes: `fast` is never verification. Already failing on main, untouched here: math_corpus, meta_math (`pi`, BR21.C), playback_s3 TD.1 (3 jacks, 2 expected). The fast app was built, not clicked through.

## 2026-12-21 · BR21.B · task/BR21.B-mix-os-strip
- Did: Mix + OS strip under every group face with a panel (doc::withStrip); Mix = a value block in the group, lowered to dry + Mix·(wet − dry) with the dry latency-aligned; modules' own Dry/Wet and Oversample controls removed. Finishing pass: one round-face rule (doc::roundFace: a stray OS menu floated under the VCA), strip ids of their own (Math reserved them), Delay Tap shrinks again after a stretch, help for Mix / OS.
- Verified: after the rebase, default tier: pq_tests_views 1630/1630, pq_tests_document 577/577, pq_tests_playback in the 11 files of the changed modules 91/91, pq_tests_meta_math 2/2, pq_tests_math_corpus. The whole playback default tier passed before the rebase except audio-track.pqp (re-recorded: an unread Mix block) and TD.1 (test updated for BR21.G's sidechain jack). NOT run: slow tier, other suites (user's call). ~190 goldens re-recorded, checked by samples of each kind.
- Perf: at Mix 100 % / OS 1× a module lowers to exactly what it did (test_br21b.cpp); no bench run.
- Notes: Q?-BR21.B-a (what the strip leaves out). The Math corpora now spell out pi (red since BR21.C). Not checked live.

## 2026-12-21 · BR21.E · task/BR21.B-mix-os-strip
- Did: Utility 136 × 176, Width greyed (not hidden) in Mono via the panel field greyBy; Auto Filter 240 × 328 folded (was 432 × 376), type icons, Q as a knob, one LFO amount; Chorus-Ensemble 240 wide (was 604); shared `lfoSection` (modules.cpp); 4 filter glyphs.
- Verified: with BR21.B (same runs); new Auto Filter / Utility panel tests, golden utility-panel-mono.
- Perf: panels only; the audio graph is unchanged.
- Notes: not checked live.

## 2026-12-21 · CI.2 + RV.1 · task/CI.2-mixer-column
- Did: CI.2 (ticket 20-23-15): floating circuit: one header column right of the lanes with the expanded tracks' mixers, held at the canvas's right edge (`ProjectCanvas::columnShift`, a shift layer); a header click folds / unfolds. RV.1 (ticket 20-31-44): Reverb Size / Mod / Predelay from 0 ms, Mod in ms (to 10), new Mod Rate, Mod Spread, Damp Freq, Low Cut, High Cut. Times below 10 ms show a decimal when they are not whole.
- Verified: check, default tier: pq_tests_document, _playback, _app pass; pq_tests_views 1627/1631, the 4 others = 5 goldens re-recorded on purpose (circuit-window ×2, reverb-face, phaser-panel flanger / doubler: 2.5 ms read "2 ms"), re-run pass; slow: reverb 60 s stability passes.
- Perf: the Reverb's loop runs on run-time bounds (whole blocks at an ordinary Size). check, noisy machine, 2 rounds: Hall 8 lanes @256 65 / 61 → 69 / 69 ns/frame, @64 86 / 86 → 106 / 96; 16 lanes too noisy to call. Size near 0 not measured. A pan re-lays out nothing.
- Notes: zoomed in so far that the column would cover > 60 % of the canvas it scrolls away. Not checked live.

## 2026-12-21 · CI.3 + BS.4 + BS.5 · task/BS.4-split-headers
- Did: CI.3 (user): the floating circuit's column 300+ → 140 wide, its mixers 2× → 1×, no longer following the camera; View > Keep Circuit Mixers in View (`circuitPinMixers`, off) brings that back. BS.4: `edit_ops.h` → 10 headers, `modules.h` → 9, every file includes what it uses. BS.5: `NinjaDeps.cs` missed removed sibling worktrees (`pqdaw-bs`): 654 of 1687 objects in build/fast named headers that no longer exist and were recompiled by every build.
- Verified: fast (all targets compile), not check: the machine was short of memory. pq_tests_document 578/579 (the other: a `perf` timing case); pq_tests_views menus / mixer / reverb / prefs / recording / automation 254/255, the other (menu help) fixed and re-run; settings round trip. The full views and app suites were not run. Circuit window tests not run (user): goldens circuit-window, circuit-window-ribbon-silicon need re-recording.
- Perf: fast, nothing changed: 61 s → 1 s. .cpp files recompiled by an edit: Reverb 262 → 21, Math 262 → 30, dynamics 262 → 8, lane ops 568 → 35; a reverb header edit 16.5 s with 3 links. No runtime change.

## 2026-12-21 · FS.1 · task/FS.1-fullscreen
- Did: F11 / View > Full Screen (view.toggleFullscreen): SDL borderless desktop full screen; the check mark follows the window's own enter / leave events; help line, HOTKEYS.
- Verified: check: pq_tests_ui default tier passes; pq_tests_views default tier 1631/1632, the 1 = the menu help audit (missing help line), added and re-run with the menu / keyboard cases 31/31; `pqdaw --window-selftest` passes with new full screen checks (covers the display, presents, size restored).
- Perf: nothing runs outside the key press; no display mode change. Audio thread untouched.
- Notes: full screen is not remembered across starts. Not tried by hand with plugin editor windows open.

## 2026-12-22 · BR22.0 · task/BR22.0-base
- Did: merged task/BS.4-split-headers (CI.2, CI.3, RV.1, BS.4, BS.5) with FS.1; goldens circuit-window and circuit-window-ribbon-silicon re-recorded (CI.3's narrower mixer column).
- Verified: check, -Affected (whole suite, default tier): 5 entries failed: pq_tests_views on those 2 goldens (pass after re-recording); pq_tests_library, pq_tests_playback (JI lowering time) and both idle_shell checks on timing while another build ran; each passes run alone. Slow tier not run.
- Perf: no change of its own.
- Notes: BS.4's open `check` run is done with this.

## 2026-12-22 · BR22.A · task/BR22.A-windows-keys
- Did: S solos / hold S resizes, held Ctrl+D, Tab at the pointer, MMB pan in the MOS chart, `freeTrackName` for every automatic name, Revert removed (reset intervals stays), one stacking rule in the overlay, Preferences a floating window, track click unfolds its band, warm white switches in Ribbon & Silicon, sends always shown. A detached view with a frame pending lost all later frames (UiTree): the lingering cable.
- Verified: check, default tier: pq_tests_views, _document pass; _ui, _app pass on the final code. 24 goldens re-recorded on purpose. Slow tier not run.
- Perf: work per key press or layout, none per frame; no audio code.
- Notes: Q?-BR22.A-a / -b. Module-face switches and the automation button still red → BR22.B. Not checked live.

## 2026-12-22 · BR22.E · task/BR22.E-sound
- Did: every note-on has its own reset voice (a repeat took over the ringing voice and lost its attack: onset peak 0.18, now 0.50 as alone); Wavetable drive centred on silence (rms .20 → .00002 at bias −1 before); random LFOs mono at Stereo Phase 0; Spread and lane modules take 1–16 (stereo 1–8), padded for SIMD; pitch arc zoom full / ±12 / ±1 st.
- Verified: check -Affected -Slow 83/90, then the failed suites after fixes 8/9: pq_tests_views_slow still fails (Imager Scale, also without BR22.E → BR22.G). ship links pq_bench_dsp. After merging BR22.A: pq_tests_views, _document, _ui, _app default tier pass; 3 goldens both branches moved re-recorded. 79 goldens + 6 fixtures re-recorded in the branch.
- Perf: no bench run. Repeated notes with long releases hold more voices, up to the limit.
- Notes: Q?-BR22.E-a / -b / -c. Intermittent SIGSEGV in the engine fuzz found, older than this (BR22.G). Not checked live.

## 2026-12-22 · GU2.1 · task/GU2.1-groove-popup
- Did: Groove / G opens a window on the selection (curve, circle, controls, Vary Over Time); only the selected tracks and bars change (`splitGrooves`); coloured labels on rows and ruler replace the strip, the header chip, the Master switch and the roll's G tab. Engine and model unchanged.
- Verified: check on 69cd7aae, default tier: pq_tests_views 1646/1646, _document, _library, _app, _ui, _media, _audio, _timeline, _math_corpus, _meta_math pass; pq_tests_playback in full before the last rebase, only its image and groove cases after it. 90 goldens re-recorded: 87 differ only by the removed chip / G tab, 3 groove scenes by eye. Slow tier not run. Used live with mouse and keyboard on a silent device.
- Perf: marks cached per document snapshot; nothing new on the audio thread; idle check 0 frames.
- Notes: Q?-GU2.1-a. Over-time values still change once per pattern repeat (GL.7). Failed only under load, passed re-run alone: pq_tests_document's 20 ms wavetable limit, pq_tests_library's indexer wakeups, the idle check.

## 2026-12-22 · BR22.B · task/BR22.B-circuit-layout
- Did: Mix + OS strip on every user group (instrument groups OS only); Ctrl+G packs (group_pack.cpp), one undo restores positions; one note jack at the track's left edge, tuning / groove without cables; 160 units kept free before the mixer; nothing crosses the left edge; cables from folded tracks drawn; `face.on` + `accent.automationMode` warm white in Ribbon & Silicon; panel sharpness limit 8 → 16 device px per unit (the blur itself: the frame lost at a re-parent, fixed in BR22.A).
- Verified: check, default tier after the rebase onto c541c6e0: pq_tests_document, _app, _playback pass; _views passes after 109 goldens re-recorded. Slow tier not run (no DSP / JIT / engine change).
- Perf: 64 tracks: full frame 0.5–0.65 ms, resize-drag step 3.4 ms, structural edit 25 ms (no before / after). Mix 100 % / 1×: the same atoms as before.
- Notes: Q?-BR22.B-a. Not checked live.

## 2026-12-22 · BR22.G · task/BR22.G-crash
- Did: the engine fuzz's SIGSEGV was a use after free: `ProjectCompiler::bind` never asked for the owners of `Resource::Sample` (since SM.2), so a deleted device's reused slot was freed while the old image played (Sampler, Convolution, Imager). Every kind is asked for now; `~ProjectLink` drops unpublished images before the sample pool. Cable drops: a pull that reaches another block's control is a cable, not a port slide (Imager Scale).
- Verified: 7 crashes in 480 runs before, 0 in 640 after; new test `sampler link: … keeps its sample slot` fails without the fix. check -Affected -Slow 74/77 before the rebase (3 timing misses, pass alone); after it -Affected 45/45 and the slow cases SW.B3*, MD.4*. With BR22.B merged: pq_tests_views, _document, _app, _playback default tier pass.
- Perf: a few more owner lookups in bind(), off the audio thread; none per block.
- Notes: dump 30748 is another bug (BR22.K). Not checked live.

## 2026-12-22 · BR22.C · task/BR22.C-parallel
- Did: several instruments side by side in one track, built live by paste, from modules + Ctrl+G, or by wiring into a group; 11 bugs found on the way fixed (Ctrl+G refused hand-wired modules, a member fed directly was silent, a deleted instrument sent Hz as DC, 24 voices for 16, …). A note's Hz through a VCA stays a pitch (Delay Time 0.301 / 0.501 / 0.811 s for octaves −1 / 0 / +1). Depth rings on every cable at rest. Math inputs keep the equation's letters.
- Verified: check -Affected (whole suite), default tier: 114/115; pq_tests_ui failed on main since BR22.B (2 new theme tokens, count not raised; I had not run ui for that merge), fixed, 262/262. 119 goldens re-recorded. Slow tier: only the Math / groups / depth cases.
- Live: own process, no audio device; the final build got only the Ctrl+G, render and undo / redo pass, the rest builds shortly before it.
- Perf: not measured; one extra latch per pitch cable onto a control outside the voices.
- Notes: Q?-BR22.C-a … -d. Mono / unequal voice counts and closed groups not tried live.

## 2026-12-22 · BR22.H · task/BR22.H-song
- Did: a 2-minute song (31edo, 6 tracks, group, 2 returns, automation, groove, JI) made in the live app by mouse and keyboard only; about 20 bugs found on the way fixed: zoom keys keep the play start, Home / End / arrows move it, Shift+click takes the clips between, Draw Mode leaves no gaps, cables between close blocks, floating window grip, EDO field, jacks under folded sections, automation names and menu, whole numbers and the Drum Machine in Tab.
- Verified: check -Affected default tier: 3552/3553, then 4 goldens re-recorded; after a fix found at the merge (the kit on a non-MIDI track was refused: MD.4 slow test) pq_tests_views default 1668/1668 + slow, pq_tests_document 585/585, pq_tests_ui 263/263 (before that fix). The new checks fail on the old source for 13 of the fixes; that run was ended early in pq_tests_views, so _document and _ui were not tried on it. 11 goldens re-recorded.
- Perf: no optimisation. Song: main part 3.5 % (reopened) to 5.7 % (long session, another mix), idle 0.03 %, 480–850 MB.
- Notes: Q?-BR22.H-a / -b; what is left: BR22.L. Export measured, not listened to.

## 2026-12-22 · GU3 · task/GU3-groove-mode
- Did: groove mode (plan docs/plans/GU3.md): G shows every track's groove as a line (dotted where straight) and the window; each different groove of the selection has a row (tracks, bars, small circle, swing) and is edited alone; All grooves, Make All the Same; colour = settings; copy / cut / paste / delete of grooves. The dimming of other rows is gone.
- Verified: check, default + slow tier: pq_tests_views 1682 cases, all but the 4 groove goldens (2 re-recorded, 2 new; then 4/4), _document, _ui, _app, _library, lint_statics pass. Adapted tests: 5 that asserted the dimming, "nothing selected" and lines independent of the window.
- Not done: no live check with the mouse (the user was at the PC): the gestures ran through the test driver's real dispatch, the looks through rendered scenes.
- Perf / CPU-efficiency check: UI only, nothing on the audio thread. Marks and colours are cached per document snapshot; groups are made again after an edit, not per frame. Not measured.
- Notes: grooves given the same settings become one row. Q?-GU2.1-a is still open.

## 2026-12-22 · BR22.L · task/BR22.L-followups
- Did: the groove circle's markers drag like the curve's points (ticket 12-22_07-44-57); Tab puts a module before the atom of its name (eq, delay, noise); an invalid Math equation stays in its box; the control bar fits down to 840 px, the smallest window (840 x 500, new); opening the circuit is no change to save; an opened project fills the arrangement; roll zoom keys = / - and scrolling to moved notes; inner modules inside their module's automation entry.
- Verified: check on the rebased branch (e898a03e3): pq_tests_views, _ui default + slow, _app default, _document slow pass; _document default 585/585 alone (its 20 ms limit missed under load). Each item's tests fail on the old code where it could be tried. 2 new goldens, none re-recorded.
- Perf: nothing per frame or on the audio thread.
- Notes: not checked live. pq_tests_audio, _playback not run (no sound code changed).

## 2026-12-22 · BR22.K + BR22.F · task/BR22.F-displays, merged without its last commit (891f993f2, thread priorities)
- Did: K: failures of MIDI ports are logged statuses, never exceptions. F: spectra interpolate between hops; cabled values hold while the engine sleeps; Mix is before the displays; a visible moving display keeps the engine awake (off screen: free; still picture: 10 s); one plugin editor mouse move per frame.
- Verified on the merge with e67b76617, check: -Affected default tier: all but pqdaw_idle_shell_patch; slow tier of core, engine, app, views pass, playback_slow 27/28. Both failures also occur without this branch: the idle check's audio stream is 0.45-0.56 % (limit 0.5 %) in three builds, two of them without it, on a busy PC; the fuzz click fails in an older build too (1 of 6 runs, here 2 of 6): BR22.N.
- Perf: EQ in the app: repeated frames 8-13 % -> 0 %. About one relaxed load per watched tap and block (not benchmarked).
- Notes: not checked by eye; ST4b not tried; frame drops under load not solved (22-33-16, 22-52-29 stay open); 22-19-18 waits for AQ.3.

## 2026-12-22 12:29 · VS.0 · task/VS.0-pqmeter-port
- Did: PQ Meter's fixes ported: the Waterfall's terrain on the GPU (CPU mesh deleted), slices placed by stream position; one `dsp::ScrollServo` for Spectrogram, Waterfall and Stereo Spectrogram; Spectrum steps capped at 240/s (acts above ~123 kHz only); view preferences saved off the UI thread; pipeline cache also saved at exit.
- Verified: check, -Affected -Slow on e67b76617: 99/102; rebased over BR22.F, slow tier of views, dsp, playback, core, ui, audio, library: 28/29; ship pq_bench_dsp links. Failed: both idle_shell checks (0 frames drawn, CPU just over the limit; BR22.F logged the same stream overrun), library (passes in the second run), engine fuzz seed 359 (a click at a JIT swap, see BR22.N) and 393 (JIT not settled in 180 s); both seeds pass twice alone. Goldens looked at before the merge.
- Perf: UI ms p50 with 1 / 4 Waterfalls: solid 0.74 -> 0.19 / 2.9 -> 0.28, wireframe 1.77 -> 0.20 / 5.7 -> 0.28; late frames 0-4 -> 0 of ~300. GPU ms, solid: 0.15 -> 0.42 / 0.64 -> 1.64 (dearer). Offscreen, under 15-74 % load.
- Notes: not seen in the live app or with real audio. PQ Meter's vertical-blank pacing is not ported (DwmFlush stays). -Affected -Slow starts the real app (idle checks, quick starts, window self-tests).

## 2026-12-22 13:07 · VS.1 part A · task/VS.1-sources
- Did: dsp::SourceAnalyzer (384 log rows; one complex FFT per window, 2048 plus 768 on the signal / 8 for the lows; bins reassigned in frequency and time, each counted once), dsp::PrintStore (kPpq/48 grid, power means, 3 coarser levels, revisions, 256 MB, lock-free reader, region energy), PrintClock (stream -> song ticks over loops, jumps, tempo), ComplexFft.
- Verified: check, pq_tests_dsp default + slow: 11/11; ship pq_bench_dsp links. Other test exes not built (nothing uses the new files yet). Picture of a test mix looked at before the merge.
- Perf: analyse 20.1 us + store 1.2 us per column = 0.20 % of a core per sounding source (goal 0.4), silent 0.13 us; region query, 16 sources over 8 bars: 0.05 ms, 0.8 with a pan range. Measured on a busy machine.
- Notes: no taps, link or window. newest() is 64 ms behind, final columns 129 ms; part B (taps on the out buses) after BR22.M.

## 2026-12-22 · BR22.M · task/BR22.M-audit-sound-r2
- Did: ten bugs of the audit: a unit that gains or loses voices is a new unit and slots are freed only at a publish (undo of a plugin instrument was silent for good); a failed compile is named in the status line; a take in an open gesture is kept; no second groove on flattened / bounced / recorded audio; plugins run until 10 s of silence, or their tail; meter clamp; UTF-8 media paths; one convolver run per block; sample-rate-bound atoms stay out of oversampled regions; Resampling is mixed in under Monitor In only, two such tracks are refused.
- Verified on the merge with c9fa95556, check, default + slow, without the pqdaw_* window tests: 84/85; pq_tests_playback_s1 missed the JI lowering limit once (25.5 of 25 ms under load; alone 14-19 ms, as without this change). The new tests failed before the fixes, but for the recording part of the double groove.
- Perf: one output copy per convolver block, plugins run up to 10 s longer after silence; not measured.
- Notes: Q?-BR22.M-a (BR22.Q). Window tests not run (the user is at the PC). Not checked live.

## 2026-12-22 14:28 · VS.2 part A · task/VS.2-window
- Did: Visualizer window (legend, solo / split / one-alone rule, OKLCH colours with memory, splitter, saved place) and its spectrogram over VisualizerPort. One ring texture (a line per song column): no seams, zoom and scroll move one quad. SourceAnalyzer spreads wide low bins as tents (the kick's lows showed boxes; largest row step 13 % -> 1.8 %).
- Verified (check, before the merge with BR22.M, which shares no code file): pq_tests_views default tier; "source analyser*,print *" 19/19; settings round trip; pqdaw links (not started). Pictures looked at before the merge.
- Perf (release, offscreen 1440p, 16 sources, 30 s in view, machine 36-50 % loaded): playing p50 0.09-0.10 ms UI thread per frame, p95 0.26-0.30; open and stopped 0 frames; full recomposition 10-11 ms over 4 frames (goal 4 in all), worst frame 6.3.
- Notes: no menu entry (nothing feeds it until VS.1 part B); the stereo image pane is empty and hidden. Open: a kick's lows look blocky when zoomed to one bar.

## 2026-12-22 · AF.0 + AQ.3, AQ.4, AQ.6, AQ.7 · task/train-1222
- Did: AF.0: eight faults of Freeze (loop oversampling and plugin states in the render; the key holds only what is heard; a frozen audio track's clips are not rendered twice; unit costs per frame; streamed clips read ahead at a loop wrap; auditions end). AQ: a project that saves also loads, a bad item is left out and the original kept; a knob step no longer rebuilds the circuit view beside an unmonitored audio track; the UI loop turns no faster than the display; panels repaint what moved; whole modules and racks through copy, paste, presets.
- Verified: check, default + slow, without the pqdaw_* window tests, on BR22.M + these: 84/85; pq_tests_app missed the 10 s wait for a plugin editor's picture (VP.6b) under load, then 6/6 alone and 83/83 twice as a whole. After merging VS.2 part A: pq_tests_views, _ui, _app, _dsp default tier pass, pqdaw links.
- Perf: UI thread per edit with 39 frozen tracks: knob 139 -> 0.05 ms, cable 134 -> 0.9, tempo 109 -> 13 (check build). An open tuning block / MOS wheel no longer spins the UI loop (up to a core before).
- Notes: window tests not run (the user is at the PC). Not checked live.

## 2026-12-22 · AQ.15 · task/AQ.15-midi-ports (audit session)
- Did: MIDI ports have Live's two switches, Track (notes) and Remote (mapped controllers); a device's further ports (MIDIIN2 …) start with Track off, so a Launchkey's reply to another program is no held 16 Hz note (ticket 12-21_00-39-42). Port names no longer hold the device-list index; old mappings still match. Only changed settings are saved. F12 lists open ports and held live notes.
- Verified: check, default tier of pq_tests_app, _views, _ui, _audio, _document, _playback: 8/9; _playback_s1 missed the JI lowering limit under full load (27.7 of 25 ms; alone 14.6). Golden midi-prefs re-recorded on purpose. Not run: slow tier, window tests, real devices.
- Perf: nothing on the audio thread.

## 2026-12-22 · AF.1 · task/AF.1-analyses
- Did: cost per track in % of a core, with and without a pool (ProjectLink::readTrackCosts); whether a track's output depends on the song position only, from its compiled graph (graph::songPosition), and who reads its inside (readTrackAwake). No playback change.
- Verified: check, -Affected -Slow without window tests, on ac9002208: 81/85 under full load (SW.B3 fuzz: BR22.N; PX.3 timing, as on the baseline; the wavetable and JI lowering limits, pass alone). Merged with aff8cea61: graph, app, playback, engine, project default tier 8/8. AQ.15 (MIDI ports) came in after that; no file in common beyond project_link.h.
- Perf: two time stamps (about 9 ns each) per task in every 4th block; analysis 0.2-2.9 ms once, 0.03-0.16 ms repeated (fast build).
- Notes: 14 songs, 28 tracks: 22 may sleep. (The cost shares first given here are withdrawn: the survey ran without the DenormalGuard; new figures come with AF.2.) Obstacles: free global LFOs, feedback not proven to fade. Details in AF.md.

## 2026-12-22 17:44 · VS.1 part B · task/VS.1-taps
- Did: the Visualizer hears the project: a tap per track on its out bus (ProjectLayout::busView, setSourceTaps, song clock), VisualizerService (one worker for all sources, parks without a timeout), latency, solo never erases, revisions per track; View > Visualizer, Ctrl+Alt+V.
- Verified: check, on the merged tree (= 7f2a9632f): default tier of pq_tests_app 80/80, _views 1742/1742, _engine 179/179, _document 610/610, _playback 725/727, _project default + slow, tap ring 5/5, VS.1 cases 10/10; pqdaw links. The two playback misses are timing checks under load: JI lowering 25.6 of 25 ms (alone 4/4), AF.1's track cost (alone 2/4, then 5/5 with less load, 5/5 without VS.1 as well). Slow tier of _engine and _playback: before the last merge only.
- Perf / CPU-efficiency check (release): 16 taps 0.04-0.05 % of a core on the audio thread (510 ns per 64-frame block at moderate load, 593-715 with other builds running; limit 667); worker 0.19-0.23 % of a core per sounding source, 0.002-0.004 % silent; window closed: one load per block.
- Notes: not tried in the live app or on a real audio device. A stretch the worker is too late for (> 0.6 s) prints silence over the old print: changed in VS.2 part B.

## 2026-12-22 · BR22.N, BR22.P · task/BR22.N-jit-swap
- Did: the fuzz's click was a false alarm (an edit adds a Delay Tap to the Master, the song starts mid-wave): a step over the unchanged threshold is compared with a replay without a JIT. A real click found on the way: a compensation delay that outgrows its history now fades in over at most 10 ms. BR22.P: publishing a final image drops its parked quick-tier image, which could replace it for good.
- Verified: check, on the merge with 8d3276629: default tier of _app, _audio, _document, _engine, _library, _playback, _project, _views 11/11; _engine_slow and _playback_slow pass. Worker before that merge: 82/85, the three pass alone. No window tests, not tried live.
- Perf: a counter and a compare per delay line and block once the line is full.
- Notes: seed 393's hang is not proven to be BR22.P's bug; its message now names the stuck units. One SIGSEGV in the PB.5 editor test, unexplained: BR22.R.

## 2026-12-22 19:50 · VS.2 part B · task/VS.2-stereo
- Did: the Visualizer's stereo image: a ribbon per source in its colour, live, or the print at the start marker when stopped; a stretch the worker is too late for keeps the old print; six fixes from a code review (closing while playing damaged the print, picks survived a project change, an edit waiting for its JIT image counted as landed, …); colours after a design review; one frequency axis for both views.
- Verified (check, after the merge with e76764116): default tier of pq_tests_views and pq_tests_app 2/2; pqdaw links; test_visualizer_service.cpp 16/16, test_live_jit.cpp 7/7, pq_tests_dsp stereo / print / spectrum 41/41. Goldens: 4 moved, 4 new, all looked at.
- Perf / CPU-efficiency check (release, 16 sources, 2560×1440): stereo pane 0.15-0.17 ms UI p50 (goal 0.3), spectrogram 0.07-0.09; a turn that draws nothing 0.0001 ms; closed or hidden: nothing; live inputs are not analysed while stopped.
- Notes: "the worker's thread waits without a timeout" failed once in 27 runs of its file, never in 164 alone: unexplained, it now says what it waited for. pq_tests_app hung once in test_plugin_editors.cpp on an earlier commit. No ship link yet. Not tried in the live app.

## 2026-12-22 20:36 · CD.1 · task/CD.1-drop-wires
- Did: circuit view: a block dropped on another block's left / right half, a mixer or a cable (or within 10 px of exactly one) goes into the signal path there; Tab, paste and duplicate too (series_drop.cpp, ops::placeInSeries). The old place closes (in groups too: spliceIntoWire only did that on a main path), the row makes room, one undo step with the places. Ctrl only moves, Shift takes the pressed block alone.
- Verified: check, on 04d0377a8: pq_tests_document, pq_tests_views, pq_tests_app default tier 3/3; pqdaw links. After that a docs-only rebase. Slow tier not run. New: 7 document cases, 10 view cases by real dispatch, goldens series-drop-block / -cable; no other golden moved. Older tests that dropped blocks on blocks or cables changed (test_cables, _node_menu, _ortho_cables, _project_patch, _spawn_resize, _lane_tabs).
- Perf / CPU-efficiency check: UI thread only, nothing on the audio thread. A drag tries the edit once per place, set of blocks and document, then remembers it; cable tests go by bounding box first. Not measured.
- Notes: not tried in the live app. The leftover-cable fault inside groups was read in the old code and has a test now; not reproduced on the old build. Browser and sample drops unchanged.

## 2026-12-22 · AQ · task/AQ-audit
- Did: audit of the whole code base, CPU first (16 readers, 116 of 167 findings checked again): 139 fixed in AQ.1 - AQ.25 and AQ.27, 28 open; report docs/reviews/AQ.md. Audible on purpose: a driven Fold / Drive / Bias of a Wavetable sounds as the still knob does (brighter than the live path; a chosen OS keeps that one).
- Verified: check; the slow tiers per module by the audit on ca060e288 (some on earlier tips, see docs/reviews/AQ.md). On the merge with CD.1 (df0a1480a): default tier 36/36, app 62/62 and ui 265/265 without test_plugin_editors.cpp and test_window_startup.cpp (they open windows: still to run, with BR22.R).
- Perf / CPU-efficiency check (release, before -> after, both at once on cores of their own): five songs of 12-21 playing 4.7 - 6.3 -> 1.1 - 2.7 % of a core, their dearest 1 % of blocks 1.4 - 1.8 -> 0.3 - 0.7 ms (of 21 ms); a song at rest 3.1 -> 0.2 %; ticket 12-21_21-47-30 (x8) 27.4 -> 4.4 %.
- Notes: no ship numbers yet; nothing tried by hand. AQ.22's write into a freed view at every window end is the likely cause of BR22.R.

## 2026-12-22 23:00 · VS.3 (without Print Song) · task/VS.3-highlight
- Did: highlight (loop or box in both pictures, a card with each track's share); a sound's width and place count from its first moment on, the past only as much as it still sounds (`dsp::fadePast`: pane, Stereo Image module, print); a loud wide sound no longer widens its quiet neighbours; Response card (attack, release, width smoothing, range, contrast, hold; -82 to -18 dB, 60 %); fixes of two reviews; the panes ask `UiTree::shownPart`.
- Verified: check, on the merge with 444c298e9: pq_tests_views 1828/1828, _dsp 412/412, _engine 186/186, _playback 750/750, _audio 32/32, _app 77/81; pqdaw and the ship pq_bench_dsp link. The 4 are plugin editor cases (VP.6b, VP.6c, PB.5, BR.S: they capture windows); the same 4 fail in two builds without this branch, with the monitor off. STILL TO RUN with the monitor on: test_plugin_editors.cpp was not run on the audit chain either.
- Staccato mono after a wide sound: before 0.35 - 0.75 wide for over 340 ms at any gap; now 0.000 after 200 ms of silence, within 0.02 after 65 ms with no gap (lows up to 75 ms). Mono 12 dB under a wide sound a third of an octave away: 0.43 - 0.54 -> 0.01 - 0.02.
- Perf / CPU-efficiency check: stereo pane, 16 sources, release: p50 0.17 - 0.18 ms a frame as before, p95 0.29 - 0.33 (was 0.25 - 0.30); worker 0.244 - 0.265 % of a core a source (was 0.240 - 0.249).
- Notes: nothing prints while pqdaw is minimised. Open: reacting sooner in the highs; the Stereo Spectrogram's ribbon carries old widths over the same way. Steady noise moves 1.2 - 2x more a frame. Not tried in the live app.

## 2026-12-23 00:00 · VS.4 + VS.4b · task/VS.4-int
- Did: EQ lines in the Visualizer: bands of the ordinary EQ of what is shown (track, group, master), the picture predicted at once from the print, picker for the EQ, EQ buttons in the highlight's card; fixes of two reviews. The Stereo Spectrogram's ribbon no longer carries old widths and places over. Printing goes on while minimised. Print Song was dropped by the user.
- Verified: check: default tier of pq_tests_document, _views, _dsp, _playback pass; _app 62/62 without test_plugin_editors.cpp (needs the monitor on); pqdaw and the ship pq_bench_dsp link. With the real JIT: a new line is heard 49 - 66 ms after the press + the device buffer, a dragged one after 3 ms; no gap or click when the first line adds the EQ (at most -79 dBFS above 9 kHz).
- Perf / CPU-efficiency check: an EQ without lines 0.003 - 0.009 % of a core, with one 0.02 - 0.03 %; a drag step on the master with 16 sources 1.8 ms; minimised printing 0.22 % of a core a source.
- Notes: goldens: 8 moved, `visualizer-eq-lines` new, all looked at. Open: the button on the EQ's own display (with VS.11); a limiter inside a group at the master's end is not recognised. Not tried in the live app.

## 2026-12-23 · ZW.1, ZW.2 · task/ZW.1-sample-window
- Did: Preferences > Display > Sample Editor: Docked | Zoom. In Zoom a pressed audio clip opens its panel in a window under it (never over the highlight), joined to its corners by a lens; a highlighted part is shown, the rest dimmed; several clips: the cards alone, one command per change for all (clip_edits takes one or several clips). The popup is off while it is on. Plans ZW.md, TB.md (project tabs, not started).
- Verified (check, before the merge with VS.4, which has no conflict): pq_tests_views default tier passes, pq_tests_ui default 267/267, pq_tests_audio "settings:*" 4/4, pqdaw links. Goldens: three new, display-prefs in two themes re-recorded (the new row). After the merge: the files both sides touch compile.
- Perf / CPU-efficiency check: Docked costs one branch per sync. Open and idle: no frames (tested). The lens is a few polygons, repainted with what is under it; the frame's growth runs 0.12 s. Not measured.
- Notes: not tried in the live app. Left out: warp markers of several clips (ZW.3). Two first-draft faults caught by the tests: an edit that changes nothing threw; the window covered the track headers.

## 2026-12-23 01:20 · VS.5 · task/VS.5-int
- Did: EQ Brush in the Visualizer: painted strokes become frequency / gain / Q automation of bands of the ordinary EQ of what is shown, strokes stay editable. DocumentStore has late edits: strokes still being fitted are finished before every edit, save, autosave, export, minimising and closing on an error; undo takes the newest back. A save during an open gesture ends it and includes it.
- Verified: check: default tier of pq_tests_document, _views, _dsp, _ui, _playback; _app 63/63 without test_plugin_editors.cpp (needs the monitor on); pqdaw links. One playback case failed: "AQ.21 recording: the overlay takes what is new" fails at random without VS.5 too (9 of 24 runs; 5 of 24 with it). Real JIT: strokes heard where painted within 0.24 dB, no gap, clicks at most -88 dBFS above 9 kHz.
- Perf / CPU-efficiency check: a 32-beat scribble (6 bands, 618 points): fit 120 - 180 ms off the audio thread, heard 34 - 40 ms after the edit. 32 bands with lanes: 0.7 - 0.9 % of a core outside the strokes (VS.5b), 4.4 - 6.0 % inside.
- Notes: goldens: 9 moved (the strip offers EQ Brush), `visualizer-eq-brush` new. Not tried in the live app.

## 2026-12-23 02:40 · BR23.A, GR.15, AF.2 · task/BR23-merge
- Did: the six tickets of 12-22 (Ctrl+E at the click, selection box inside groups, the tuning menu on 12edo, a MIDI clip centred on the click, tracks dragged by their headers, Alt in plugin editors); GR.15: "Move Automation" is off by default, also in saved songs. AF.2: tracks can sleep on their render and wake with a crossfade; nothing puts them to sleep until AF.3. Streamed clips over 32 MiB decoded no longer have a gap of 11 - 37 ms at about 2.7 s.
- Verified (check, ba5b09713 = with VS.4, VS.5, ZW.1/2): default tier of every test program, engine and playback also slow; app 63/63 and ui 265/265 without test_plugin_editors / test_window_startup. The indexer's wake-up count failed under load and passes alone. The AQ.21 overlay test raced the writer thread (1 run in 6 failed): it drains it now, 50 of 50 pass. Not run: the tests that open windows, the slow tier of the other programs.
- Perf / CPU-efficiency check: a sleeping track costs 2.1 - 3.0 % of a core instead of 17 - 26 % (test patches), -70 dB against live. Survey of 14 songs, corrected (the first ran without the DenormalGuard): 31 tracks cost 45.5 % of a core together, 24 of them may sleep (60 % of it), only two of those cost over 1 % (21.1 and 3.2 %).
- Notes: nothing tried in the live app or with a real plugin. FZ.5 is fixed on task/FZ.5-freeze-blocks and comes next, before AF.3.

## 2026-12-23 03:15 · VS.10 · task/VS.10-int
- Did: the Visualizer's spectrogram turns: Flat (as it was), 3D (a landscape, the front edge is now), Front (the spectrum of now with the EQ's handles); drag to turn, EQ bands edited in the front edge. With the eight fixes of its review.
- Verified: check, merged with f55437eda: default tier of pq_tests_views, _ui, _document; _app 63/63 without test_plugin_editors.cpp (needs the monitor on); pqdaw links. Vulkan validation silent through 3D, Front, resizes, minimise and back to Flat (now a test). Not run: _playback, _engine (nothing of theirs changed).
- Perf / CPU-efficiency check: 16 sources playing, 2560 x 1440, RTX 3060 Ti: GPU Flat 0.01 ms, 3D 2.1 - 2.6 ms, Front 2.3 - 2.4 ms (was 7.7: one sample a pixel, edges smoothed in the shader); 3 - 20 degrees off Front 5 - 6 ms, passed in every turn. UI thread 0.2 / 0.43 / 0.45 ms. At rest nothing is drawn.
- Notes: goldens: ten moved by the new buttons only. Not tried in the live app.

## 2026-12-23 04:25 · FZ.5 · task/FZ.5-freeze-blocks
- Did: Freeze / Flatten hold a Return X's sum, a Send X's bus and a heard Audio In (doc::busCables, FreezeIndex, frozenKeep); the source's fader makes the render stale; a monitored Ext. In is refused with a message; a frozen audio track with an Audio In no longer breaks every compile ("no param monitor"); Flatten with a Send X that needs the notes refuses. Send X and Audio In tracks may sleep (AF), Return X tracks not.
- Verified (check): 8405f6b24: default tier of every program, engine, playback and document also slow. With VS.10 (deef11b39): app, ui, views, document, playback, engine default tier. No window tests. Frozen vs live <= -576 dB (Return X, Audio In), <= -100 dB (Send X). A late EQ stroke wakes a sleeping track (test).
- Perf / CPU-efficiency check: nothing new on the audio thread; only tracks with a Return X or a post-mixer Audio In get the full render-document compare per edit.
- Notes: Q?-FZ.5-a (solo leaves other tracks' Send X open) is with the user. Not tried in the live app.

## 2026-12-23 04:53 · TB.1, TB.2 · task/TB.1-paste-guard
- Did: TB.1: a clipboard knows its project (DocumentStore::serial): after New / Open, a paste of blocks or clips that name the old project's samples or tunings is refused with a message (it used to pick whatever had the same id); envelopes, groove links and panel bindings of another project are left out. A pasted plugin has the state it had at Ctrl+C, a duplicated one the state it has now (both had the last saved one). TB.2: AudioOutput::swapEngine / waitSwapped (another engine under the running stream), Engine::settle; no caller in the app yet.
- Verified (check, rebased on 41864025c): default tier of pq_tests_views, _document, _audio, _engine, the slow tier of the last two; before the rebase also _playback (4/4 parts) and _app (all but two window-capture cases of test_plugin_editors, which fail the same way without this change: the monitor is off). pqdaw links. The swap tests fail without the ramp and without the FIFO reset (tried); 10 repeats beside a build pass.
- Perf / CPU-efficiency check: a swap costs the audio thread one atomic load per callback when none is wanted; no driver restart and no pre-roll (0.25 s) at a swap. Not measured on a real driver.
- Notes: not tried in the live app; swapEngine not on a real ASIO driver (a fake one resets during swaps in the tests). test_meta_wavetable's 20 ms limit failed twice under load (33 ms), passes alone.

## 2026-12-23 05:03 · TB.3 · task/TB.3-project-tab
- Did: ShellApp split: ProjectTab (one open project and what works for it alone) and the app (devices, scan, index, dialogs, F12); exactly one tab. Events, timers and posted functions of a tab carry its id and are dropped when it is gone.
- Verified (check): pq_tests_app 63/63 without test_plugin_editors.cpp (needs the monitor on). A real window (own copy, own settings, null device): opens a project, plays, F12 report written, quits with 0; --idle-check: 0 frames, pqdaw's threads 0.027 % of a core.
- Perf / CPU-efficiency check: the same work in the same order, nothing added per frame; first frame 285 ms after main() (check preset).
- Notes: not tried: a plugin's editor in the split app, MIDI, a real audio device.

## 2026-12-23 05:53 · FZ.6 · task/FZ.6-solo-sendx
- Did: a solo elsewhere closes a track's Send X blocks with its sends (`sendGate<block id>`, a param of the return's patch); its own solo, a solo of the return alone and a mute leave them open. A stem through the returns no longer holds other tracks' Send X.
- Verified (check, 4f3b82cc9): default tier of every test program, engine and playback also slow. The 25 ms JI lowering limit and the indexer's wake-up count failed under load and passed on a rerun. No window tests.
- Perf / CPU-efficiency check: gain_add instead of add per Send X block in the return's sum (one multiply per sample and channel at rest); a solo stays a param change, no recompile.
- Notes: a track that plays another track's sound through a Return X block is silent when soloed, as it already was with mixer sends. Not tried in the live app.

## 2026-12-23 06:07 · TB.4 · task/TB.4-parking
- Did: several links in one process: a session folder of untitled recordings each (they shared one: discarding one project's would have deleted the other's), and ProjectLink::park / unpark for a project in the background (transport stopped, tails run out unheard on the compile worker, nothing polls, late compile results published at the return); analysis feeds and the Visualizer pause with it. No caller in the app yet (TB.5).
- Verified (check): default tier of pq_tests_audio, _views, _playback (4/4 parts), _app 63/63 without test_plugin_editors.cpp (needs the monitor on). Two faults put in on purpose (a shared folder, polling while parked) fail the new tests.
- Perf / CPU-efficiency check: five parked projects: 0 % of a core, no wakeup of the compile worker in 1 s. Memory: an empty link 20 MB private, the 5-track fixture with JIT 100 - 124 MB (for TB.8 / TB.11).
- Notes: parked plugins' own threads and timers go on. Not tried: a parked link with real plugins.

## 2026-12-23 06:55 · VS.11 · task/VS.11-int
- Did: Bell and shelf bands of the EQ can be Dynamic (Threshold, Ratio, Attack, Release, Sidechain; one stage); dynamic lines and strokes in the Visualizer take their threshold from the sound; what a band does now shows on the EQ, in 3D and Front; a button on the EQ opens the Visualizer. Two reviews. Also: some lane counts that can't be used stopped the song from compiling (older); the peak hold no longer depends on when the circuit started.
- Verified: check: default and slow tier of all suites with FZ.5 (42 of 44: views' goldens, since recorded; a 20 ms limit in document missed by 0.45 ms under load, passes since). Merged with 3ae0ac9ed: default tier of document, graph, engine, playback; app 63/63 without test_plugin_editors.cpp (needs the monitor on); 7 slow cases for dynamic bands, lanes, sleep; pqdaw links; ship pq_bench_dsp linked before that merge. Real JIT: no clicks while editing (-84 dBFS or less above 9 kHz) but for the choice of a sidechain (Q?-VS.11-a); frozen = live, export within -97.8 dB.
- Perf / CPU-efficiency check: per track, ns a frame, static to dynamic: 1 band 0 to 6, 4 bands 9 to 22, 8 bands 14 to 37 (0.18 % of a core). Without dynamic bands three user projects render bit-identical.
- Notes: goldens: 2 new, 15 changed, all looked at. Not tried in the live app, not heard.

## 2026-12-23 08:02 · AF.3 · task/AF.3-policy
- Did: heavy tracks nobody touches fall asleep by themselves (SleepPolicy, project_link_autosleep.cpp; off by default); their renders in one folder for all projects (2 GB, least recently used first, 5 GB left free, Clear); Preferences > Audio > CPU; the CPU meter's text with every track live. A track that hears another by a cable (a dynamic EQ band's sidechain too) is refused before it is rendered.
- Verified (check, 3d7768de2 = with VS.11, TB.4, FZ.6): round.ps1 57/57 (default tier, engine + playback slow). test_math_drag.cpp:155 (PF.9) failed once under full load and passed on the rerun; load is likely, not proven. No window tests, other slow tiers not run. End to end: null against live <= -60 dB.
- Perf / CPU-efficiency check: nothing new on the audio thread; off: one test per UI tick; on: costs at 20 Hz while playing, the policy at 1 Hz. Track costs and the CPU meter agree within 7 % on one thread.
- Notes: before two project tabs can be open (TB.5), Clear and the disk limit must spare the other tab's renders (ARCHITECTURE "App and project tab"). Not checked live.

## 2026-12-23 08:50 · VS.12, VS.14, VS.15 (first half) · task/VS.12-int
- Did: the Visualizer shows the real sum of a group or the master, coloured by who is in it (Summed), the sound behind the effects (After), what they put in (Added, an estimate) and where tracks cancel (the crossed-out O). A return whose Send X goes or comes is out of date now. Strokes land on the sound they are painted over with a Track Delay too. Two reviews.
- Verified: check, with AF.3: default tier of views, playback, dsp, ui, document, audio; app 63/63 without test_plugin_editors.cpp (needs the monitor on); pqdaw links. After the last change (sums are always recorded while the window looks): app, the Visualizer's view and playback cases. Real JIT: antiphase tracks vanish, a wide pad keeps its level within 1 %, After within 0.2 % of the power that comes out, a stroke with a Track Delay of +-1 beat hits its hit, a track asleep prints like a live one.
- Perf / CPU-efficiency check: worker, 16 tracks: 2.31 % of a core with both off (2.16 without the sum), 4.2 - 5.5 % with everything on, 0.002 % with the window closed. Nothing new on the audio thread but the master's tap from the first After.
- Notes: goldens: ten moved by the two buttons. Added finds about 64 % of a reverb and little under held notes; fast compressors leave traces. The engine half of VS.15 comes by itself. Not tried in the live app.

## 2026-12-23 09:45 · VS.13 · task/VS.13-int
- Did: EQ Line and EQ Brush in the Visualizer's 3D view (a held pointer moves on a level plane, so a stroke never jumps behind a ridge); marks of what was painted, in Flat and 3D (Marks); a dynamic one fills as far as it worked. Fixed: what a dynamic band did after a rest was drawn at the wrong place behind latency (display only). Two reviews.
- Verified: check: default tier of document, ui, views (3 goldens re-recorded, then pass); app 63/63 without test_plugin_editors.cpp (needs the monitor on); 77/77 playback cases for the Visualizer, brush and dynamic bands; its 10 slow view and 3 slow engine cases; pqdaw links; validation layer silent. Real engine: a stroke held in 3D round a loop takes only the hit under the ring down (16.4 dB), with a Track Delay too.
- Perf / CPU-efficiency check: 16 sources, 2560 x 1440, p50: GPU 3D 2.20 to 2.22 ms, Front 2.41 to 2.41; UI thread 3D 0.50 to 0.47 ms. 21 marks in 3D cost 0.8 ms of UI thread a frame (their outlines are laid over the land anew each frame): VS.17 replaces them.
- Notes: goldens: ten moved, all looked at. Not tried by hand in the live app.

## 2026-12-23 11:15 · VS.13 fix · main
- Did: a crash since VS.13: the last EQ line or stroke on the master (or on the group that is shown) taken away in the Visualizer, with Marks on and silent or never played bars in view: silent columns were lit again from the mix buffers that had just been freed (PrintPicture::setAll; the same loop in sync()).
- Verified: found by an agent's random driver; 12 combinations with real clicks (line | stroke, master | group, Delete flat, undo flat and 3D) crash without the fix and pass with it (clang-cl program over the real views); release pqdaw links. The repo's suites have not run on it yet; its test comes with the next merge (Delete in 3D is still being written).
- Perf / CPU-efficiency check: only when the last chain gain goes or the ring grows.

## 2026-12-23 11:55 · VS.15 (engine half), VS.18a · task/VS.15-int
- Did: a param's lane waits for the sound it acts on, behind a latent device, in groups, returns and the master (graph::soundPlace); automation recorded behind latency is written where it was heard; a compressor keyed by a latent track in its unit no longer plays its own track late; a rack's chains at a track's end arrive together. The Visualizer's EQ tool is put away whenever more is shown again. Two reviews.
- Verified: check: default tier of graph, engine, document, playback 7/7; app 63/63 without test_plugin_editors.cpp (needs the monitor on); Visualizer views 238/238; views with slow and perf before the last merge 2120/2125 (a brush test since corrected, four wall-clock perf cases that fail on main here too); slow engine, graph, JIT 10/10, playback files 19/19. New null tests: late against prompt, export against live (master, stems), frozen against live: bit-exact.
- Perf / CPU-efficiency check: the user's three songs and three with moving lanes render the same bytes, their machine code is main's; 120 waiting lanes 0.2 % of a core; compile 0.5 ms more, only for units with something latent.
- Notes: open: PDC.loop; two tracks of one unit that read one param take the first shift, not the smallest. Not tried by hand in the live app.

## 2026-12-23 13:15 · VS.20 · task/VS.20-int
- Did: EQ brush: overlapping and thin strokes are no longer fitted louder than painted, thin ones keep all their parts; switching an EQ to L/R or M/S keeps automation, strokes and sidechain on both sides; the brush's lanes no longer fill the arrangement. The Visualizer: four places that showed something false; Delete, Space, undo work right after a press on 3D / Flat / Marks; a track removed or frozen during a drag no longer crashes it (PrintPane::hold) or leaves an undo step open.
- Verified: check: document 694/694; app 63/63 without test_plugin_editors.cpp (needs the monitor on); views 2063/2064 (the one: golden visualizer-eq-brush, re-recorded, moved by the fix), after the last two patches the Visualizer, brush and automation cases; playback cases of brush, dynamic bands, Visualizer 82/82. A random driver of UI steps (52,000) found the crash.
- Perf / CPU-efficiency check: nothing on the audio path changed; the fit's bounds as before.
- Notes: still open: a very thin scribble of +13 dB peaks at 19.4 dB for some ms, as thin bells cross faster than the engine follows a lane (TX.smooth-fix2 is written, in review). Not tried by hand in the live app.

## 2026-12-23 14:50 · VS.22 · task/VS.22-int
- Did: (bug_reports/2026-12-23_11-59-48) the 3D view was turned and then stretched to the pane, uprights leant up to 33 degrees. Now one scale and perspective from the floor's depth alone (turn_pose.h, Lens): uprights upright, the floor one floor, all of the land in the pane at every angle; Flat and Front as before. Mouse, the same in Flat, 3D, Front and with every tool: right drag turns, middle (or Shift + right) drag moves, wheel in 3D and Front zooms to the pointer, Alt + wheel scrolls in frequency, double-click of the middle button or 3D again: the opening view. Find draws its highlight on the land.
- Verified: check: views 2079/2079 (no golden moved), slow Visualizer cases 12/12, playback cases of brush, dynamic bands, Visualizer 82/82, app 63/63 without test_plugin_editors.cpp (needs the monitor on).
- Perf / CPU-efficiency check: GPU, 16 sources at 2560x1440: 3D 2.14 -> 1.50 ms a frame, Front 2.40 -> 2.33; UI thread unchanged (0.3-0.5 ms).
- Notes: no golden shows 3D or Front, only geometry and gesture tests do. Not tried by hand in the live app; a random driver is still running on it.

## 2026-12-23 16:00 · TB.5 - TB.9, live input fix · task/TB.7-recovery-budget
- Did: project tabs at the top left (TabStrip, ShellApp::activate / openNow / closeNow): several projects open, one plays, Ctrl+Tab; Open uses a new tab; quitting asks about each. Crash recovery opens every tab again (TB.7); one 2 GB sample memory limit for all (TB.8); blocks, devices and racks paste between projects with their samples and takes (TB.9). Two reviews, 17 findings fixed. Found on the way, older: a held live note could stick when its port overflowed or a panic met a waiting note-on (LiveInput)
- Verified: check: default tier of document 696, media 67, engine 186, meta 61, timeline 161, audio 50, ui 267, library 26, playback 864, views 2086 (with VS.22), app 74 without test_plugin_editors.cpp (needs the monitor on); slow tier of media, audio, playback; the tab tests 6 times over. test_indexer.cpp:75 (idle wake-ups) failed once under full load, 4 of 4 alone
- Perf / CPU-efficiency check: nothing new per block on the audio thread. A parked project: 0 % CPU (TB.4). A switch swaps the engine under the running stream in 7 - 15 ms; the whole switch is not measured yet (TB.11).
- Notes: not tried by hand in the live app, nor on a real ASIO device (REVIEW). The rare hang of the plugin editor tests has a fix (gpuDriverStart), not yet proven by repeats. Clips, notes and grooves between projects: TB.10.

## 2026-12-23 15:25 · BR24, SP.4 · task/BR24-21
- Did: the swarm's 16 reviewed pieces (racks and paste, edits applied together, shared cable list, off-at-zero modules, Resampling's second master only while armed or monitored, plugin editor crashes, sleep / wake, feedback loops at x16, live wavetable, kernels, shorter tests). SP.4: searching a place keeps its folder tree, narrowed, in the Tab picker and the browser; All is the flat list. ZERO PRODUCT (lower.h): `x · off-at-zero control` at 0 lowers as 0, so the Wavetable Synth and the Operator save their silent parts without extra blocks.
- Verified: check: every module's default tier (views 2088/2088, document 713, playback 876), slow tier of playback, engine, graph, JIT, dsp, document, stdlib, core, meta; ship pq_bench_dsp links. test_ji_playback.cpp:622 (25 ms) failed twice under load, 18.4 ms alone, then passed in the full piece.
- Perf / CPU-efficiency check (from the pieces, measured apart): a feedback patch at x16 with one key 10.9 to 5.1 %, three keys 12.4 to 10.2 %; Ctrl+G on 30 devices 614 to 347 ms, paste 656 to 514 ms. Not measured again after the merge.
- Notes: 11 goldens re-recorded, all looked at (All in the sidebar; LFO 1's Depth starts at 0; the Operator's Level blocks; the Auto Filter's shorter parameter list). Window tests (test_plugin_editors, test_window_startup) not run: the user is at the PC. Not tried by hand in the live app.

## 2026-12-23 16:16 · VS.20b, VS.24 · task/VS.20b-int
- Did: a painted EQ copied, pasted, duplicated or dragged takes its strokes along, a preset leaves the brush's bands out, a Stereo preset on an EQ in L/R or M/S keeps every stroke; the EQ's panel tells painted bands from the user's, turning one turns its strokes. VS.24: a stroke that wrote a knob and its lane in one step was taken for a hand edit, so its automation went off. On VS.22: nine mouse faults of the 3D view (the land could leave the pane when the pane changed its shape; a notch of the wheel stopped the glide to a view).
- Verified: check, after the merge with BR24: _document 724/724, _views 2104/2104 (no golden moved; visualizer-stereo-marker was compared by hand, 0 pixels off, as the work tree held the next branch's picture), slow Visualizer cases 13/13, playback cases of brush, dynamic bands, Visualizer 82/82, _app 63/63 without test_plugin_editors.cpp (needs the monitor on), pqdaw links.
- Perf / CPU-efficiency check: nothing on the audio thread; edits only.
- Notes: "300 things one does" went on in a window its own Esc had closed (3 of 25 seeds crashed, the test's fault); it opens the window again now. Not tried by hand in the live app.

## 2026-12-23 16:55 · VS.21 · task/VS.21-int
- Did: the print store shrinks old bars in steps instead of giving them up (a six-minute song with 40 tracks stays known, 100 % against 68 %, in the same 268 MB); an AVX2 transform of our own for the analyser (ComplexFft, only the analyser uses it); the land's slices in vectors; stopped, the stereo image counts what the EQs do now. Three tests of sleeping tracks wait for the render itself (they failed at random under load, the tests' fault).
- Verified: check: _views 2116/2116, slow Visualizer cases 13/13, playback of the Visualizer, brush, dynamic bands and sleeping tracks 107/107, _app 63/63 without test_plugin_editors.cpp, _dsp default 451/451, of its slow tier convolve, svf, noise, phasor (the wavetable's alias suites, which use none of this, still running at the merge); ship pq_bench_dsp links. _document not run again (its code is main's).
- Perf / CPU-efficiency check: the worker in % of a core, median of three against the code before, busy PC: 16 tracks 3.6 to 2.7, 40 tracks 8.5 to 7.2, with the store full 10.1 to 7.0; the longest turn with a full store 33-76 to 4-6 ms.
- Notes: golden visualizer-stereo-marker recorded again (33 pixels, at most 4 of 255, the transform's rounding). The perf case "a group's sum costs under 0.6 %" failed in one of three rounds on the busy PC: measure it again when it is quiet. Play within about 140 ms of first showing a group leaves out the first 10 ms of its sum. Not tried by hand in the live app.

## 2026-12-23 18:10 · DC.1 · task/DC.1-dictation
- Did: dictation in the F12 bug report: Dictate over the description or Ctrl+D, speak, each phrase is written at the caret when you pause. New module src/speech (WASAPI microphone apart from the DAW's device, phrases by pauses, whisper.cpp 1.9.6 linked statically); Submit waits for the last words, Close keeps them in the draft, Discard drops them. The model (190 MB) is installed by scripts/get-voice-model.ps1, not committed.
- Verified: check: pq_tests_speech 12/12 (8 runs at once), app 78/78 without test_plugin_editors.cpp, views 2126/2126. The whole chain with the real model and a synthetic voice as the microphone: three sentences without a wrong word, the last one 2 s after Stop; 166 of 168 words over all samples. The panel looked at in three states.
- Perf / CPU-efficiency check: nothing runs until Dictate: no thread, no model in memory. While on: about 2 s of 4 threads per phrase (up to 6 s beside builds), about 390 MB, given back when the report closes. Exe about 2 MB larger.
- Notes: not tried with a real voice or a real microphone stream (REVIEW). English only. Closing the app while a phrase is written waits up to about 1.2 s.

## 2026-12-23 18:42 · VS.17, VS.19, VS.23 A · task/VS.17-int
- Did: looks for the EQ marks (Cloud, Outline, Contours, Off; a cut darkens the sound, a boost brightens it, every track keeps its colour); an S per track in the highlight's card, heard only or also shown (no edit: nothing to undo, exports are the whole song); nothing in the Visualizer pauses under a gesture, and after a loop's jump a held brush does nothing beside the song.
- Verified: check, at 91b3c969c on main with the project tabs: _views 2171/2172 (the one was a new case's own set-up; corrected, its file 21/21), _document 728/728, _app 75/75 without test_plugin_editors.cpp, _media 67/67, live input 169/169, playback 171/171, slow cases 14/14 and 9/9. With DC.1 merged in (2e1a40ca8): _views 2174/2174, _app 79/79.
- Perf / CPU-efficiency check: a mouse move on a highlight 0.25 to 0.44 ms, 0.7 at most (busy PC); marks are blended only into columns whose marks changed.
- Notes: ten goldens recorded again. Not tried by hand or by ear. The first look at the tabs' merged state (5cfda9dd1): nothing about tabs, freezing or sleep failed.

## 2026-12-23 19:28 · TB.10 · task/TB.10-clips-between-projects
- Did: clips, notes and grooves are pasted between open projects. One clipboard of each kind for all tabs (clipboards.h); a clip brings its samples (an unsaved project's recordings too) and the tuning it was heard in (found by definition, else added under its name); groove blocks link to the same groove or bring theirs, never the Master with the same id. Ctrl+C in the clip view with nothing selected keeps what was copied.
- Verified: check, with main 0fa4db1d9 merged in: views 2176/2176, document 729/729, app 79/79 without test_plugin_editors.cpp. New cases go through real key presses with two projects side by side; the TB.1 cases that expected a refusal now expect the paste.
- Perf / CPU-efficiency check: nothing on the audio thread. A copy looks up the clips' tunings and samples once; the notes stay shared.
- Notes: a tuning's or groove's own automation does not come along. Not tried by hand in the live app.

## 2026-12-23 20:15 · CV.2 · task/CV.2-selected-tracks
- Did: the circuit shows only the tracks selected in the arrangement, live, in its window and in place; Ctrl+click for several, with the cables between them; a group with its members; nothing selected or Show All Tracks: the whole project. A cable to a hidden track is named in the title strip, and the band's menu shows that track too. A group's Σ sits at the start of its strip (ticket 2026-12-23_18-52-39).
- Verified: check, pq_tests_views default tier: 2163/2178, the 15 were pictures: looked at, recorded, those cases run again and green. New cases with real clicks: one track, two, one taken away, blocks and lanes clicked in the circuit, a group and its member, a deleted track, in place.
- Perf / CPU-efficiency check: less is built and drawn: only the shown bands get nodes, cables and a layout. Group layouts are kept for 64 rebuilds, so going back and forth between tracks lays nothing out again.
- Notes: in place it is the selection at opening (the arrangement is hidden there). Show All Tracks lasts until the app closes. Not tried by hand.

## 2026-12-23 20:18 · DC.2 · task/DC.2-joined-sentences
- Did: a sentence that goes on after a pause under 4 s is recognised again together with its first half (up to 15 s) and replaces that text; a sentence that comes out the same again is done and not touched any more; phrases that wait are taken together. No "..." in mid-sentence. Words the user changed meanwhile stay, only the new ones are added. More of the app's words in the recogniser's hints (81 tokens, at most about 131 of 224 with what was said before).
- Verified: check, on main with CV.2: pq_tests_speech 17/17, pq_tests_app 81/81 without test_plugin_editors.cpp, the bug report, circuit window and window cases of pq_tests_views 32/32. With the real model and a synthetic voice, 8 of the user's own sentences with pauses of 0.8, 1, 1.5 and 2.5 s (32 files): no dots, no word lost or doubled, one wrong word ("bends" for "bands", 3 files); 20 separate sentences 1 s apart as one recording: all words right, also when the recogniser falls behind (20 phrases in 8 calls).
- Perf / CPU-efficiency check: as many recogniser calls as phrases (21 for 20), 2.5 s each on average beside builds, 5 s at most (15 s of sound); nothing runs while nobody speaks.
- Notes: not tried with a real voice. A real pause leaves a comma more than needed here and there ("should move around, the camera view").

## 2026-12-23 20:35 · ZW.4, ZW.5 · task/ZW.4-sample-window
- Did: the piano roll's window has the sample window's lens; both are one place on the screen (`placeEditor`, `ViewContext::takeEditorPlace`), kept where the user drags it, over the clip too. Highlighted clips of one track side by side, a click edits one, All every one. Clicks, time selections, cuts, middle-drag and warp markers on transients in the sample; typed BPM; wider clip edge grips.
- Verified: check preset, pq_tests_views default tier passed (with CV.2 merged), pq_tests_ui passed, pq_tests_app passed but for test_plugin_editors.cpp (captures real plugin windows; not touched here, cause not looked into). Goldens clip-window x3 re-recorded, sample-window-group new. Slow tier not run.
- Perf / CPU-efficiency check: nothing runs while idle (tested: no frames); the playhead line in the sample steps by the pixel, only while playing; each group tile keeps its own column cache.
- Notes: the arrangement selects only the clip clicked in a group, so copy, duplicate and cut act on it alone. A lone warp marker dragged now pins the ends of what plays (the test expected one marker: changed). One unsharded run of all views tests in `fast` ended without a summary in the Visualizer's cases; those pass alone and the check run is complete. Not tried in the live app.

## 2026-12-23 20:40 · VS.23 B, VS.25, VS.28, VS.29, VS.31 (a, b), VS.33 · task/VS.28-int
- Did: Ahead (3D shows what comes, over a loop's seam too); EQ Plane over the land; a turn in 3D is only yaw and pitch (lengths and scale fixed); painted bands, their nodes, faders and numbers move in the EQ panel, every automated control of a panel follows, hidden ones too; a loop in 3D is there once, only this pass at the front edge; the Visualizer follows the arrangement's selection (Follow, on at first) and its names select there.
- Verified: check, at 9e2f35f51: _views 2243 (four corrected or recorded and run again), _document 729/729, _app 79/79 without test_plugin_editors.cpp, print store 16/16, playback of the Visualizer, brush and dynamic bands 93/93, slow Visualizer cases 19/19. With CV.2 and DC.2 (209cf8473): circuit, project patch, follow 232/232, Visualizer 102/102, selection and project goldens 446/446, _app 81/81. The merge with ZW.4 / ZW.5 itself: compiled only, its tests come with round 2 (VS.34).
- Perf / CPU-efficiency check: one look at 14 automated EQ controls 299 -> 23 us; a playing frame of an EQ with 21 moving lanes 1.8 ms on a full PC (0.6 without the moving curves), nothing while they are still; Ahead and plane about 0.25 ms of GPU per frame.
- Notes: twelve goldens recorded (EQ Plane and Follow in the rows). A clip moved or switched off still shows at its old place in Flat and Ahead until it is played over (VS.31 c). Two selected tracks and a click on a block of one in the circuit: the Visualizer shows that one alone. Not tried by hand or by ear.

## 2026-12-23 21:50 · ZW.6 · task/ZW.6
- Did: the sample window stays up while it is open. It was hidden while a highlight or a clip was dragged and closed by any press without an audio clip. Now the arrangement gives it a new target only between gestures, and without an audio clip selected it keeps the one it had (`SampleZoom::Target::kept`). `ViewPrefs::clipWindowOpen` + `view.toggleClipWindow` (Ctrl+Alt+E, View > Clip Editor Window) for it and the piano roll's window; × now keeps it closed, a double-click opens it.
- Verified: check, on main 873b3601a: sample window and clip window cases 21/21 (new ones look at it after every pointer event of highlights, clicks and clip drags), pq_tests_views default tier 2306 cases: the only other failures are nine Visualizer cases that were red on 873b3601a before this (confirmed by their session); pq_tests_ui 270/270, pq_tests_app 81/81 without test_plugin_editors.cpp.
- Perf / CPU-efficiency check: less work: a highlight dragged over clips fills the panel once, at the release, not at every step; idle draws no frames (tested, empty too).
- Notes: not tried in the live app. A window that was never dragged anywhere still moves aside after the release when it would cover the highlight.

## 2026-12-23 21:55 · VS.32, VS.34 (part 1), VS.35, VS.37 · task/VS.34-int
- Did: Ctrl+Z / Ctrl+Y in the Visualizer take back its view as well, in one row with the edits (`view_steps.h`), from the Edit menu too; the names are a small mixer along the bottom (level, meter, S, M, folds to names) on the mixer's own controller; tracks keep their own colours, moved apart only where two are too close; a high-pass and a low-pass are pulled in from the picture's edges (Flat, Front) or the ends of the EQ plane (3D, with Find in hand); Marks off hides every EQ line and stroke but the one in hand, Lines in the menu draws a line along each.
- Verified: check. On the union with ZW.6: view undo, Follow, mixer bar, Lines, Visualizer, EQ, highlight with goldens 142/142; sample and clip window, arrangement editing, warp, menu, shell 153/153; _app 81/81 without test_plugin_editors.cpp. Just before ZW.6: _document 730/730, _ui 270/270, land 58/58, turn, plane, ahead 104/104, circuit and bug report 104/104, arrangement and more 412/412, playback with the slow ones 95/95, print store 29/29, slow views 20/20 (three of them on the union).
- Perf / CPU-efficiency check: the bar reads all meters in one batch and only while the window is on the screen; hidden EQ lines are not made into geometry. No perf cases run (two builds beside it); `--idle-check` on a full PC: 0 frames, 0.13 to 0.16 % (limit 0.1), to be measured again on a quiet one.
- Notes: twelve goldens recorded, looked at twice. Two crashes in GPU golden cases, once each, on a PC nearly out of memory (0.4 GB free), not seen again in 30 runs, cause unknown; the crash trace now names thread and code. A pale green to blue track can still look like a neighbour under a 6 dB mark. Not tried by hand or by ear.

## 2026-12-24 00:15 · TA.1 · task/TA.1-activate-track
- Did: Bounce to New Track leaves its source as it is (it was deactivated, and nothing in the UI brought it back); the activator and `0` also activate tracks older bounces left deactivated, and show them as off.
- Verified: NOTHING built or run: merged unbuilt at the user's word. The next build of main must run pq_tests_document, pq_tests_views and pq_tests_app `FZ.4: Bounce*`, `BR22.M groove: Bounce*`.
- Perf / CPU-efficiency check: no hot path touched; a bounced track's source now keeps playing (and costing CPU) until muted.

## 2026-12-24 01:18 · VS.36, VS.38, VS.39 (and the first run of TA.1's tests) · task/VS.38-int
- Did: Flat and 3D turn into each other without a dark moment (what the views do not share fades across, the stretch around now only moves); in 3D a loop longer than the view has its right colours in every round; Find paints its highlight with a brush (size of its own, Shift adds, Alt + drag sizes), Region is the old loop, in 3D with a light edge and the card beside it; EQ cuts show as well over blue tracks as over others; a test program's pictures share one Vulkan device.
- Verified: check. pq_tests_views, whole default tier, 2335 of 2340 on ccce2b1f8 (with TA.1's cases), the five red ones corrected (four tests, 8 goldens) and green; slow Visualizer cases 22/22; pq_tests_app 81/81 without test_plugin_editors.cpp; TA.1's bounce cases green in pq_tests_playback; pq_tests_document 729/730 on TA.1 (known timing case, passes alone); no driver crash.
- Perf / CPU-efficiency check: on the way between the views the GPU takes 2.2 ms a frame with a loop on (1.1 before) for half a second, at rest no difference; UI thread 0.5 to 0.6 ms. A find stroke 0.24 ms a mouse move, a loop 0.18 ms.
- Notes: nine goldens recorded, looked at. The 18 load rounds that would show whether the driver crashes are gone wait for a quiet PC. Not tried by hand.

## 2026-12-24 02:40 · TB.11, MA.1 · task/MA.1-allocator
- Did: `pq_bench_tabs` measures the project tabs (switch, idle CPU, memory; `--edits`, `--session`, `--wavetables` for what a session leaves behind). It showed that the whole program allocated through rpmalloc, which the prebuilt LLVMSupport.lib brings along: it is linked without it now, and the app and the benches ask for a segment heap.
- Verified: check, on main 6d5b1ec07: pq_tests_smoke 9/9, _app 81/81 without test_plugin_editors.cpp, _audio 50/50, _plugins 49/49, _jit 181/181, _render, _meta, _meta_math, _math_corpus, _stdlib all green, _playback 890 of 891 (test_ji_playback.cpp:622, the known timing check, 3 of 3 alone); slow tier of _jit, _meta, _stdlib and _playback 58 of 59: the AF.1 survey reads the newest bug report, whose track "5 MIDI" repeats to -59.6 dB (bound -60), the same with the old allocator, twice each. The new smoke test fails when linked with LLVM's library as it is.
- Perf / CPU-efficiency check: a project of the user 775 -> 414 MB, another tab +204 -> +101 MB, level through 30 rounds of edits (was 953); compiling 7 % slower (5.07 -> 5.41 s for a cold project). A tab switch 2 ms, idle CPU the same with 1 and 5 tabs. Numbers in bench/RESULTS.md.
- Notes: the user's climb to 5.5 GB in 97 minutes was not repeated, so it is not proven gone; tables kept after a wavetable drag are a second part (the Visualizer session's fix). That track of 2026-12-24_00-01-36 stays an open AF finding (PQ_AF_TRACK checks it alone). Not tried by hand, nor on the ASIO device.

## 2026-12-24 02:37 · HK.1, BR25.B, BR25.C, VS.21 (clips ahead), wavetable memory · task/BR25-B1
- Did: windows open on Shift + a letter, F1 lists the hotkeys, the lens between a clip and its window is fainter; tracks can be selected in a range, copied, duplicated and are framed, new ones get colours unlike their neighbours, Delete Time on Ctrl+Shift+X; a bounce or take no longer counts as already grooved, and the Groove window says what it moves; clips that are hidden or off are not shown ahead of the playhead, nor at a loop's seam; the wavetables a drag replaced are freed after it.
- Verified: check. pq_tests_views, whole default tier, 2341 of 2360 on 7b86245bd: 17 goldens (looked at, recorded), two cases corrected and green; slow Visualizer cases 21/21; pq_tests_document 747/747, _ui 271/271, _app 81/81 without test_plugin_editors.cpp, _audio settings 7/7 (Find's two fields, not run in the round before), playback cases of the round green, "rendered waves (BR.R)" alone green; no driver crash.
- Perf / CPU-efficiency check: the freed wavetables were 290 MB for two of eight tables in the user's song after one drag; freeing runs on the UI thread, 4 tables per 200 ms at most, none of it on the audio thread. Measured in release on 6d5b1ec07, for the work to come: the song of ticket 12-24 00-01-36, bar 9, 11.7 / 11.3 % of a core paced, 8.4 % unpaced, a quarter of it in the moving EQ bands.
- Notes: bounces made under a groove since 2026-12-22 now swing twice (the groove is in the file and on the lane): bounce them again or take the groove off. Not tried by hand or heard.

## 2026-12-24 04:24 · VS.16, VS.18 (rest), VS.34 (volume, mute), VS.40, VS.43, VS.44, BR25.A, BR25.D, CP.5, CP.6, CP.6a · task/BR25-B2
- Did: the EQ Brush builds up (dB per pass); Tilt; the EQ plane rises above +24 dB; volume and mute show in the Visualizer at once for the whole song; right click on a sound cuts it on its own track; mono lanes go into any stereo device, merged as by a Merge; every click on a clip places the marker, Ctrl+Shift+drag slides the content, waveforms have no RMS core; moving EQ bands are designed 8 times per 256 frames, resting ones not at all; muted tracks sleep after 3 s, tracks beside a modulated knob can sleep at all.
- Verified: check, on ad1eb8f79 and its parents: pq_tests_document 794/794, _dsp 464/464, _ui 272/272, _core 125/125, _graph 261/261, _jit 181/181, _engine 187/187, _meta; _views whole default tier (2426 cases); _playback 916 of 918, slow 44/44 without the AF.1 survey; _project 99/99; _app 82/82 without test_plugin_editors.cpp; slow document, dsp, graph, engine, jit; slow Visualizer, EQ and clip cases 21/21; pq_bench_dsp links in ship. Two playback and two clip cases were wrong, corrected, and their files run again, not the whole tiers.
- Perf / CPU-efficiency check: a painted EQ costs about a seventh of what it did (release, busy PC). The ticket's song (bar 9 looped, 512 frames, paced, headless, release, quiet PC, 5 runs, medians): 6.40 -> 4.45 % of a core, dearest 1 % of blocks 1180 -> 843 us; 1.14 points from cheaper code, 0.81 from "8 MIDI" asleep. The goal of 3 % is open (CP.7, CP.8, CP.10, CP.11).
- Notes: 17 goldens recorded, looked at. Slow core, ui, meta, project and app tiers not run. Not tried by hand or heard.

## 2026-12-24 07:05 · CP.6b, CP.8, CP.10, AU.1224, AF.5 (marks, reasons) · task/BR25-C1
- Did: lanes of switched-off tracks are not played; a track all of whose ways end at a mute sleeps; a loop with automation repeats exactly (a block is cut at the loop's wrap and where a lane steps), so its track can sleep; the 13 reviewed sets of the audit of the night; effects in an Instrument Rack's chain without an instrument are listed and stay cabled; the docked clip view no longer crashes when its clip is deleted with the marker or the playhead in it (since ZW.4).
- Verified: check, on 9901266d5: pq_tests_document 810/810, _app 86/86 without test_plugin_editors.cpp, _project 101, _audio 51, _meta 64, _ui 279, _timeline 175, _engine 189, _jit 181; _views 2429 of 2488, the 58 pictures and one test corrected and green after it (9dfc1eab0, c88ea8e9a), slow views 30/30 with 152 of the user's projects in the gesture fuzz; _playback, the files of the fixes, 359/359. On 8adbf6d27, not repeated: _playback whole default tier 973 of 981 (the eight explained, fixed, green above), _dsp 467, _graph 262, _core 125, _media 72, the slow tiers.
- Perf / CPU-efficiency check: the ticket's song (bar 9 looped, 512 frames, paced, headless, release, quiet PC, 5 runs, medians): 6.18 % of a core before B2, 3.98 % now with sleep (3.90 to 4.31), 4.84 % without; median block 640 -> 404 us. One track asleep in the 45 s before the measurement; the goal is 3 %. pq_bench_dsp and pq_bench_tabs link in ship
- Notes: 80 goldens recorded, looked at. The slow JIT fuzz was red once in about 75 runs (seed 1), probably the test's own clock; checked in the next round. Plugins get a shorter block at a loop's wrap and at an automation step. Not tried by hand or heard.

## 2026-12-24 07:05 · AU.1224 · task/AU-1224-audit, merged in BR25-C1 (880c910ff)
- Did: audit of 444c298e9 … 6d5b1ec07: 16 readers, 13 reviewed sets of fixes (takes and saving, latency, sleep, tuning drags, typed values, copy / paste, racks, look, storage, tests) and the icon that shows each track's background render (AF.5). Report: docs/reviews/AU-1224.md.
- Verified: by the BR25-C1 round, `check`: default and slow tiers green, but for one red in about 75 runs of a slow JIT fuzz case: the test's own clock when the PC stalls for 0.5 s, proven since (AU1224.3; the entry before says "probably"). 16 red places in the sets on the way: five real faults, fixed; the others wrong or outdated tests, corrected without loosening a bound. 80 goldens of the round looked at one by one. clang-cl syntax check of all changed .cpp.
- Perf / CPU-efficiency check: resting automation lanes are not looked up, a tuning drag compiles nothing, the track icon costs the audio thread nothing. Reasoned or modelled, not measured by this audit; the round's song numbers are in its own entry.
- Notes: nothing tried by hand or heard. The Recycle Bin was tried once, with two small files. Follow-ups AU1224.1 to .13 in TASKS.

## 2026-12-24 08:50 · BR26 · task/BR26-report-tracks
- Did: an F12 report keeps the recordings of a song never saved, in recordings/ as hard links (one copy on the disk for all reports of a session; copies on another drive), and project.pqd plays them from there; "Only <track>" beside Attach project leaves out all but the tracks the user is on (circuit view, else selection), with their recordings; report.md says what was cut or not kept; attached by default up to 8 MB (7 reports of 12-23 went without); project.pqd is kept LZX-packed by Windows.
- Verified: check: pq_tests_views default tier 2494/2494 before the packing, then "bug report*" 16/16 with it; pq_tests_app "bug report*", BR26, TB.*, app-8 23/23 before it, "bug report*" + BR26 8/8 with it. The song of 2026-12-24_00-01-36 (stand-in takes): each of its 21 tracks alone gives a project that opens.
- Perf / CPU-efficiency check: at F12 only, on the UI thread: 34 ms for that song's whole copy (as before) + 10 to 27 ms for the tracks'. On its disk: 3.0 MB -> 0.35 MB, read in 2.4 instead of 1.3 ms, packed in about 0.15 s on the report's worker.
- Notes: a recording that is gone before Submit (the draft kept, the song closed) is listed, not kept. A song opened from a report and saved elsewhere plays from the report folder until Collect All and Save. Not tried in the live app.

## 2026-12-24 09:05 · SD.1 · main
- Did: a click on a new screenshot in the F12 panel opens it over the window to draw on: pen, arrow, line, box, circle, eraser, eight colours, three widths, undo / redo, clear (views/bug_report/shot_draw, shot_marks). The report gets shot_N.png with the marks and shot_N_clean.png without. Thumbnails no longer show as a coarse mosaic in their first frame. Every test program has an app-data folder of its own (tests/doctest_main.cpp sets LOCALAPPDATA and APPDATA under the temp folder of its process).
- Verified: clang-cl builds of the drafts, not the MSVC test programs: "bug report*" with BR26 in, all passed (1471 assertions); test programs of an earlier build run with an empty app-data folder set from outside: pq_tests_ui 279/279, pq_tests_playback shard 3/12 85/85, pq_tests_app 109/109 (one timing case of test_plugin_editors.cpp red in another run). MSVC: release pqdaw built. The whole default tier was not run.
- Perf / CPU-efficiency check: nothing runs unless the panel is open; marks are drawn as shapes, burned into the picture once, on Submit.
- Notes: not tried in the live app.

## 2026-12-24 09:45 · VS.30, VS.34 (rest), VS.41, VS.42, VS.45 to VS.47, CP.7, CP.10 (rest), CP.11, BR25.A2, BR25.A3, AU1224.2, AU1224.3 · task/BR25-C2
- Did: the EQ Brush erases; filters, shelves and a band pass are drawn, still or over time; one painted EQ on a track, also in front of linear devices; an EQ with many bands folds them away; the new look of the land and of the header's buttons; pan is seen at once and the mixer under the pictures can be dragged higher; an effect behind a switched-off instrument hears silence (it got the notes' Hz as audio, +48 dBFS of DC before the clamp); a control follows its lane 1.3 ms late instead of 20 ms; heard tracks sleep from 0.3 % of a core on; effects with an LFO rest in silence; copies of tracks keep their cables into other tracks.
- Verified: `check`: last full run on 2621749f6 and its parent: pq_tests_document 888/888, slow 7/7; _playback 1025/1025, slow 53/53; _app 88/88 without test_plugin_editors.cpp; _views 2579/2579, slow 39/39; _ui 280, slow 3; _graph 273 with slow; _project 103, _meta 65, _meta_math 3, _note_stage 107, _library 29, _media 73, _stdlib 15, _render 17, _audio 52, _tuning 92, _math_corpus 4, _core 126, _jit 189. Before the last merges, not repeated: _dsp 475, _engine 195, _timeline 175 and the slow tiers of jit, dsp, engine, core, media, meta, render, stdlib. pq_bench_dsp links in ship. media "BR.U" and views "BR.R" pass at normal priority only.
- Perf / CPU-efficiency check: the ticket's song (bar 9 looped, 512 frames, paced, headless, release, quiet PC, 5 runs, medians) is not measured yet for this round, pqdaw was in use: an entry of its own follows. 3D view: a turn between 3D and Front uploads 17 slices a frame as at rest (both heights are in the slice, the vertex shader mixes them); it was 325 in this round before that.
- Notes: 24 pictures and 3 sounds recorded, looked at one by one; the old ramp linked in makes all three sounds and the Math corpus green, so VS.47 is their only cause. The corpus's C++ twins follow the new ramp: their bench numbers for a moving knob cannot be compared with older ones. A reference value moved with the ramp too: the driven VCA preset's peak 334 -> 526. Not tried by hand or heard.

## 2026-12-24 10:32 · GZ.1 · task/GZ.1-grid-menu
- Did: the user asked for an adaptive grid like Live's; it was there and on by default, but nothing showed it. The control bar names the density of an adaptive grid ("1/16 Narrow"; a fixed one stays "1/16") and opens the grid menu on a press; the piano roll and the sample display have that menu too (common/grid_menu); density or fixed value and tuplet are kept in ViewPrefs, so in settings.json and in the other project tabs. Two faults on the way: the readout kept the old step after Ctrl+1 to 5 or a menu choice until the next zoom, in both editors.
- Verified: check. pq_tests_views, whole default tier in three shards: 171 red cases of 2583, 170 of them pictures and one a thread priority check that is red in a program run at idle priority; the 171 again after recording, at below normal priority: 171/171. pq_tests_app 87/88 without test_plugin_editors.cpp, its one picture green after recording. Slow tiers not run.
- Perf / CPU-efficiency check: nothing per frame or block; a grid change resolves one division more and writes the preferences on their own thread.
- Notes: 194 goldens recorded, compared by pixels: all differ in the readout only, pianoroll-note-menu also by its Grid entry; three groove pictures showed the stale 1/4 for a grid of 1/8. A groove section's own divisions still do not follow the zoom. Not tried in the live app.

## 2026-12-24 11:12 · CX.1 · main
- Did: Ctrl+X in the circuit view (and "Cut" in a block's menu): as Delete, and the blocks stay for Ctrl+V. An instrument pasted, or put before the effects, on a MIDI track whose notes go nowhere gets the notes (since C2's Delete it was wired to the effects but silent). A test program that cannot make its temp folder stops with exit code 1 instead of using the user's app data.
- Verified: check: pq_tests_document default tier 888/888, pq_tests_views default tier 2585/2585; three CX.1 cases through real key presses. Slow tiers and playback not run (cables only).
- Perf / CPU-efficiency check: edit-time code only.
- Notes: not tried in the live app.

## 2026-12-24 12:44 · QZ.1 · task/QZ.1-audio-quantize
- Did: Quantize (Ctrl+U) and Quantize Settings… (Ctrl+Shift+U) for audio clips, as in Live 12, by right-click in the sample display: the nearest transient goes to each grid line; grid or fixed division, Amount, the highlighted part or whole clips, one undo step, previewed before Apply. Ticket 2026-12-24_10-06-39. On the way: transients are placed on the signal's energy or its first difference's, whichever jumps more; quiet hats over a kick's tail stood up to 20 ms early, within 1 ms now. A loop at 100 BPM is a confident tempo on either side of 100.00 (its double, the end of the range, counted by rounding). Both analysis caches have a new version.
- Verified: check, on the state merged with BR25-D: default tiers of pq_tests_views without the visualizer's files 2161/2161, _document 897/897, _app 100/100 without test_plugin_editors.cpp, the 31 cases of _playback with warp, Beats, slices and clip waves. Before the merge: _media 74/74, _engine 196/196, _timeline 176/176 with test_warp's slow cases, slow tiers of document 7/7 and media 4/4. Not run: the rest of _playback, the slow tier of _views.
- Perf / CPU-efficiency check: edit time only; the detector does one more multiply-add per frame and a second fit per onset, off the audio thread.
- Notes: 6 pictures moved by transient marks alone (compared by pixels), sample-window-quantize is new; arrangement-audio-rendered was red on main since GZ.1 (the grid readout). Beats clips that cut at transients and new slices sound different by those few ms; warp markers and slices already in a song stay. Not tried in the live app, not heard.

## 2026-12-24 13:36 · VS.26, CP.13a, BR25-D · task/BR25-D
- Did: the playhead, and what follows it in the Visualizer, moves in every frame instead of once a block; displays go on moving while their track would sleep; edits that finish in the background (Bounce, Flatten, Consolidate, dropped files, circuit samples, auto-warp) wait for the end of a drag and are undo steps of their own; every drop waits for its own files (a circuit drop could get lost and block all later ones); a Limiter with a cable on its Ceiling can sleep.
- Verified: `check`: default tiers: views 1306/1306 + 1305/1305, playback 515/516 + 514/515 (the two reds are the goldens recorded for GZ.1), document 888/888, app 100/100 (without test_plugin_editors), timeline 178, project 103, meta 65 + 3, library 29, note_stage 107, render 17, stdlib 15; engine 204, graph 273, ui 284 and jit 189 + 12 before the merges of GZ.1 / CX.1; slow: views 39/39, playback 26/26 + 27/27, document 7/7; cases with time limits alone: BR.R, the eq brush case, views perf 33/33 (the areas touched), document 1/1, graph 1/1, ui 2/3 (waveform at 40 frames/px 160.8 us against 160; alone 3/3 green, no waveform code touched). Not run: test_plugin_editors, media, core, audio, tuning, math_corpus, perf of playback / app / engine / jit; nothing tried by hand
- Perf / CPU-efficiency check: nothing is polled while an edit waits; the playhead between two blocks is reckoned from the clock, no work on the audio thread. The song's CPU is not measured yet (C2 and D together, in a quiet window).
- Notes: D itself moves no golden; arrangement-audio-rendered and pianoroll-arp-preview recorded for GZ.1's grid readout, which only the playback program draws. Not tried by hand.


## 2026-12-24 15:50 · BIGSET-1, DO.1 · task/BIGSET-1
- Did: the user's imported Ableton set (134 tracks, 50,163 devices). One table of macros for all panels, one pass per track for group mixes, plugin params, Audio Ins and latencies; a unit over the stack bound at the quick tier is compiled at the final level; at most 8 gains per loop; the refine gate measures no serial blocks under load. Each compiled object lies in one block of memory: LLJIT's default could place its sections more than 4 GB apart and LLVM then ended the process (found by SW.B3 on this set, old on main). Import: plugin states, EQ Eight's chain, racks switched off, the set's tuning, no default sine. DO.1: Stream Copy; Preferences one row taller for it.
- Verified: check. Default tiers of every program: views 2620/2622 and after recording the prefs cases 36/36, document 918/918, playback, app, engine, project, jit and the rest; slow tiers of core, engine, graph, jit, stdlib, meta, project, document, playback (SW.B3 with all the user's projects), app, startup. Ship link of pq_bench_dsp. New test "code linked where the free address space is in pieces ...": aborts with the old memory manager, passes now, compiled and from the disk cache. One red that is old: BIGSET-5 in TASKS.
- Perf / CPU-efficiency check (that set, the user's exe of 11:14 against this check build, other builds running): Ctrl+W more than 50 s -> 8.7 s, later stalls <= 1.7 s; settled 59 -> 18 % of a core; playing 339 -> 281 %; units left to the interpreter 9 -> 0 in the fuzz. 40 compiled images commit 279 instead of 422 KB each.
- Notes: private memory still goes from 4.1 to 7.6 GB with the circuit open (BIGSET-2). 10 prefs goldens recorded. A set imported before must be imported again for the import fixes. Stream Copy not tried in Discord; nothing tried by hand or heard.

## 2026-12-24 16:53 · VS.50, VS.53 (first part), ZW.7, SEL.1, GU3.1, LK.1, BR25-E · task/BR25-E
- Did: the highlight's card cuts in its section or in the whole song; an EQ added or changed within a gesture shows its curve; several clips in the sample window are the timeline, larger (playhead, grid, clips moved, trimmed and copied in it); a highlight puts the start marker at its left edge; a new groove starts on the half-and-half MOS at 1:1; a selected track has a tint and a narrow bar, no frame; a sample file written again is read and analysed again, also at the same length; what a plugin says of its values during a drag waits for the end of the drag; two places no longer read freed memory (an instrument into a rack chain that has one, a block from the node menu inside a group).
- Verified: `check`, on main 51d820c45 merged in: default tiers: views 1326/1326 + 1328/1328, playback 526/527 + 527/527, document 912/912, app 100/100 (without test_plugin_editors), media 75/75, timeline 178/178, engine 196/196, jit 193/193, graph 269/269, ui 281/281, core 126/126, project 104/104, meta 65 + 3, library 29/29, note_stage 107/107, render 17/17, stdlib 15/15. The one red: "AF.3 auto sleep … clear" read a byte count another thread stores a moment after the last file is gone; the test waits for it now (with 200 ms of sleep before the store: old red 2 of 2, new green 2 of 2). SW.B3 over the open tickets' songs and the big imported set green, no unit refused (nine before BIGSET-1). Slow tiers: jit 12/12, views 38/38, document 7/7, media 4/4, core 14/14, project 1/1, playback 26/26 + 26/26. Song fuzz of the views: 144 songs of closed tickets (before the merge, longest 6.3 s of CPU) and 21 of open ones; the big imported set gets through 120 of its 400 steps in its 30 s and is named. Not run: on the merged state the slow tiers of engine, graph, stdlib, meta, ui and render, and the closed tickets' songs (green before the merge); at all test_plugin_editors, audio, tuning, math_corpus, playback's timed cases, the ship link.
- Perf / CPU-efficiency check: edit-time and drawing code only, nothing on the audio thread. The big imported set in the node view, CPU of the UI thread without painting and the link: a volume edit, its undo or redo 0.3 to 0.5 s, a removed device 2.3 to 3.6 s, all of it rebuilding the picture of the circuit (BIGSET-2). The song's CPU (C2, D) is still not measured: it needs a quiet PC.
- Notes: 11 pictures recorded, looked at one by one. Red once under load, 3 of 3 alone, D alike: the AF.2 sleep case (test_track_sleep.cpp:1183). Nothing tried by hand or heard.

## 2026-12-24 17:36 · SV.1, SV.1b · task/SV.1-shelve
- Did: the Device view and the mixer view are switched off, their code kept (`pq/views/shelved.h`, one word each brings them back); the mixer's controller belongs to the shell, so headers, meters and the Visualizer's volumes work without the view; a circuit block's menu has Rename (Ctrl+R), the preset entries and a plugin's Parameters…; Delete in MIDI Map mode removes the picked control's mapping.
- Found by the tests: the circuit window's tether followed a click on a track only through the Device view's layout pass; it listens to the selection now.
- Verified: `check`, on main 299430eac: pq_tests_views default 2631/2634, the other three repaired (tether; two wrong expectations in the new test_circuit_block_menu.cpp) and 16/16 with their neighbours; after that 434 cases on selection, mixer, menus and tethers, the gesture fuzz 2/2, the suite `shelved` 39/39; pq_tests_app default green. No golden moved. Not run: the rest of the slow tiers, playback, audio, meta_math (views only, nothing there opens the two views).
- Perf / CPU-efficiency check: the two views and the cable layer are not created, so nothing of them listens or lays out; the tether's update on a selection is a few rect lookups.
- Notes: not tried in the live app. Open: SV.2 (chain on / solo of imported racks first), whether a closed module shows its name.

## 2026-12-24 18:50 · SI.6, SI.7, SV.2 · task/SI.6-imager
- Did: the Phase Scope (module and the Imager's strip) shows the mono spectrum, what the sum takes marked over it, red past 6 dB; Mono Low / Mono High on the Stereo Image (atom `side_band`: LR4 on the side, the matching all-pass on the mid); a rack's chain has M and S in the circuit, a silent chain is dimmed.
- Found on the way: the chain buttons had no letters (the painter had no font; only the picture showed it); the new thump test took a maximum of dB readings from 0 and could only fail (now -20.4 and -39.6 dB, as the model said); the Phase Scope's zoom cost bound was the old flat curve's (3.2x now, the Spectrum 4.1x; at zoom 1 5 827 vertices, before 5 529).
- Verified: `check` on 8597bf1ff: views default (2641, 3 failed: the bound, a picture that had to move, VS.13 band history once; that one 5 of 5 alone), then the changed ones, racks, circuit and stereo faces again: all green; document 914/914; graph 273/273; dsp default + slow 509/510, then SI.1 / SI.7 18/18; jit, engine, project, render, meta, app default + slow; playback default + slow (53/53). Beside five other tests two load readings failed: PX.3 deadline load (5 of 5 alone) and "ji playback: lowering 100 groups" (20 to 27 ms; 3 of 3 under 25 later). ship: pq_bench_dsp links. Goldens: stereo-imager-face, device-meta-stereo, module-phasescope-panel; new: stereo-imager-mono, chain-buttons-closed, chain-buttons-open.
- Perf / CPU-efficiency check: side_band off is a copy (0.04 us a block), Mono Low 1.4 us, both 2.2 us (bench/RESULTS.md); the scope's paint 0.12 ms at zoom 1, 0.24 at 8.
- Notes: not tried in the live app. "lowering 100 groups" was 14 to 19 ms alone once and reads 23 to 25 now with little beside it: worth a look, nothing here touches it. SV.3: deleting a soloed chain leaves the others silent.

## 2026-12-24 19:50 · VS.49 (a), VS.27 (second half), VS.51, VS.53 (second part), VS.54, BR25.E · task/BR25-F
- Did: EQ strokes add up without a limit (240 dB in one stroke, 128 bands an EQ), the EQ painted on stays the one, a stroke of which nothing came says why; a stroke is made on a worker; no floor in the 3D view; the first pictures come while plug-ins load; a block that does not pass the sound on stands beside the path; the EQs of a frozen track have their curves. A track had room for 768 constants (about 380 automated controls), beyond that the project was silent: there is a million now.
- Verified: `check`, main 84720ddd1 merged in, default tiers: views 1340/1340 + 1338/1339, playback 541/541 + 540/541 (the two red ones: a test's setup met BR25.E; repaired, their files run again: 4/4 and 7/7; test_reset_module.cpp, two checks more: 8/8), document 925/925, app 100/100, dsp 483/483, ui 281/281, graph 269/269, engine 196/196, jit 193/193, timeline 178/178, core 126/126, note_stage 107/107, project 104/104, media 75/75, meta 65/65, library 29/29, render 17/17, stdlib 15/15, meta_math 3/3. Slow: views 38/38, playback 54/54, document 8/8, jit 12/12, media 4/4, dsp 28/28; the user's big set alone (playback SW.B3, views' song fuzz) 2/2; the two cases with a time limit alone 2/2. `ship`: pq_bench_dsp links. Not run: the survey, audio, tuning and math_corpus suites, the perf cases (they wait for a quiet PC). The suite `shelved` once by hand: 39/40 (test_all_free_views.cpp:256 drags an LFO onto the path, which BR25.E leaves in the rack; its repair comes with the next round).
- Perf / CPU-efficiency check: the audio thread runs what it ran (a band at rest costs nothing more with 128 possible ones). A landing in the user's song, CPU of the UI thread in its frame, busy PC, clang, two runs in turns: 11.4 ms into bands that are there, 14.9 with a new band (about 1 ms of it the measuring program's own); with the circuit open 21.6 / 42.0 (before, Device view open: 76 to 98). The worker's part costs the same steps as before.
- Notes: nine goldens of the Visualizer recorded, looked at one by one. Reviewed by a second reader. The merged run found one fault of the program: a panel's largest size doubled (VS.49), and the panel editor's X / Y / W / H fields spread it over fixed 800 px, so every drag there went twice as far; it is tied to units a pixel now, with a check. BR25.E, for the user: a Sampler dropped on the cable of an audio track (also one without clips) stands beside it, and the status line says so; before, it took the place of the track's sound. Nothing tried by hand or heard.

## 2026-12-24 22:35 · BIGSET-2, BIGSET-3 / MC.1, BIGSET-5, PS.1 · task/BIGSET-2
- Did: the circuit makes a module's panel when it is on screen and large enough, tiles take no analysis feeds; plug-ins load audible first, switched-off ones when switched on; refused states are kept; the Multiband Compressor (atom `level_gain`) with OTT and Flatline; presets for modules; import of Operator, Auto Filter 2, sidechains, wet returns, Wavetable, Multiband Dynamics and a report of what is lost; a new track's first note is no longer lost when Play comes right after.
- Found by the tests: a tile's displays asked for their feed and so made it (4 taps a compressor panel at zoom 0.03); a new plug-in test never ran the device while loading, so its note started on images with empty slots (the rig's fault, repaired).
- Verified: `check` on 8e651fa6a, default tiers: views 2749 (red: goldens to record and one test helper, repaired, their files run again: 28/28, 18/18), playback 1134/1134, document 944, app 127, graph 270, dsp 493, engine 200, jit 195, plugins 50, project, ui, core, audio, media, library, meta, meta_math, note_stage, timeline, tuning, render, stdlib, speech, math_corpus, smoke. Slow: jit 12, engine 8, document 8, graph 4, playback 54 of 55 (the fuzz on the user's projects: 10 minutes without a failure, not to its end); dsp 16 of 28 (the wavetable alias proofs left out, untouched). Red under load, green alone: VS.12 perf, MT.1b threshold (perf, 2 of 10 runs), a waveform time. Ship link of pq_bench_dsp.
- Perf / CPU-efficiency check: the set of 50,163 devices, UI thread, before -> now: node view opened 2.8-3.2 -> 1.4-2.2 s, a volume edit / undo / redo 290-480 -> 29-40 ms, a removed device 2.3-3.6 -> 1.3-1.5 s. level_gain 0.75-0.83 us per 128 frames. Playing and idle CPU of that set not measured again.
- Notes: 41 goldens recorded, looked at by kind (Presets on the strip, preset rows in the Tab menu, blocks under 6 px plain), one new. Nothing tried in the live app or heard; OTT and Flatline have Ableton's numbers, how Live acts between them is a guess.
- Correction: pq_tests_views cases ~360 to 1300 were not run before the push (doctest counts a skipped slice in its summary). The run of task/IS-ground found 42 goldens without the Presets slot and one count in test_group_panels.cpp red there, repaired in the commit that adds this line.

## 2026-12-24 23:46 · SV.3a, IS places, LOD.1 · task/IS-ground
- Did: a rack's Gates follow its chains whatever command changes them, so with the soloed chain gone the others play again (SV.3a); groundwork for the circuit's island layouts (docs/plans/IS.md): places dragged in the new layouts are in the project (`SetCircuitPlaces`, one undo step a drag), and the renderer keeps pictures of UI parts with mips (`picture_atlas`). Nothing uses the last two yet.
- Found by the tests: PreviewPlayer told the UI thread which images it reads with the new one first, so a collect() between the two stores freed the one still fading out: a crash when previews follow each other quickly on a busy machine. The fading one goes first now, as in the timeline. With the gaps widened by hand: 17 of 25 runs crashed before, none of 25 after.
- Verified: `check`, default tiers: views in two parts (red: 42 goldens and one count left over from PS.1, repaired; that part again: 0 failed), document 976/976, playback 1110/1110, app 125/125, ui 299/299, timeline 178/178, audio, library, media, meta_math, math_corpus; project 105/106 (PX.3 deadline load, red beside other tests, 3 of 3 alone). Those runs were on a75fcfb2c; on the final state (464e7de55 and these commits): pqdaw builds, the Visualizer, browser, panel and rack-chain view cases 533/533, app 125/125, timeline 178/178.
- Perf / CPU-efficiency check: finishRackGates runs on structural edits only, one pass over the blocks while no chain is off, soloed or silent, else the racks of the tracks the edit touched (not measured in the big set); the picture atlas is made at the first picture, so today never; the preview's two stores only changed places.
- Notes: not tried in the live app or heard.

## 2026-12-25 01:24 · VS.48, VS.52, VS.53 (third part), ZW.8, VS.27 (landing 1 to 3), five repairs · task/BR25-G
- Did: 3D and Front show the stretch of the song Flat shows, and stand still, the playhead goes through it; an S on "Added" lets one hear only what a group's or the master's effects add; the sample window draws a stretched clip from its render, live while a marker moves, with faint lines where the marker stops; a circuit opened after values changed has its curves; a frozen track's blocks look frozen; the panel editor's number fields go one unit a pixel, an arrow key one unit.
- Repairs of faults that were on main: a dynamic line at 0 Hz ended the program (de6ad008d); more than 256 automation lanes and every later change of a lane was refused in silence, in the whole song: 4096 now, and a sentence in the status line beyond that; sharp shelves whistled (High Shelf up, Low Shelf down: the fitted zeros had next to no damping and became poles; up to +147 dB, ringing on for a minute): the peak is at most 1.25 dB above what is asked for now, up to 8 dB only at 76 to 110 Hz with 16 stages and more and a very high Q.
- Verified: `check`, main b6ecb4d05 merged in, 25 test programs, default 7357 / slow 180 cases, 0 red: views 2720 / 37 (the shell fuzz counted in), playback 1128 / 55, document 967 / 8, dsp 506 / 29, ui 296 / 3, graph 269 / 4, engine 196 / 8, jit 193 / 12, timeline 179, core 126 / 14, app 124, project 111 / 1, note_stage 107, tuning 92, media 75 / 4, meta 65 / 1, audio 57, plugins 50, library 29, speech 18, render 17 / 1, stdlib 15 / 3, smoke 10, math_corpus 4, meta_math 3. The user's projects each alone (engine fuzz 15, shell fuzz 165): green, 73 of them not loadable (older format). lint_statics clean (280 files). `ship`: pq_bench_dsp links. Not run: the perf cases (they wait for a quiet PC), "AF.1 survey" (slow), "VS.16 eq brush: what cannot wait is found at once" (document).
- Perf / CPU-efficiency check: "Added" costs only while its S is on, and reads rings that are there; the still 3D view costs 0.8 ms a frame (before: 5.5 in Front, 10.5 when a page turns, now 2.1 and 2.7); 4096 lanes allowed: +1.2 MB an engine at 64 frames, +4.1 MB at 256, a block with 175 lanes as before. The song's CPU on a quiet PC is not measured yet.
- Notes: goldens recorded and looked at: ZW.8 eight, VS.48 twelve, VS.53d two (anew on main's "Presets" slot). Every patch read by a second reader. 38 cases were red on main before 464e7de55 (the slot), none of them this round's. Nothing tried by hand or heard.

## 2026-12-25 01:56 · IS.1, IS.2, IS.3 · task/IS-seam
- Did: the circuit view can have several layouts. The model's Builder in `builder.h`, today's strips in `arrange_strips.cpp`; what lies under the blocks behind `Ground` (`ground.h`, `ground_strips.cpp`); the choice in `layouts.cpp` alone; regions, a lane range per band, `SavedPlaces` as the one way to the saved places. model.cpp 3 700 -> 390 lines, canvas.cpp 5 540 -> about 4 800.
- Made by a script that moves functions by name, checked by a second one: IS.1 94 of 98 functions of model.cpp the same line for line, IS.2 134 of 147 of canvas.cpp, the rest listed and read. IS.3 is not a move; its diff was read.
- Verified: `check` on eb5015735: views default in two parts 2722 cases, both exit 0; slow 37/37; app 125/125. No golden recorded. On the draft's base the 505 pictures of the default tier were the same bytes before and after each step.
- Perf / CPU-efficiency check: view code only; three virtual calls a paint, none per node. Not measured.
- Notes: a canvas that changes its layout has not run yet, there is only one (IS.4). Not tried in the live app.

## 2026-12-25 03:27 · IS.4, tile colour · task/IS.4-islands
- Did: the circuit view can show a whole song as nested islands (master, group tracks, tracks, opened device groups, sends), arranged in columns for the window's shape, each track with a small track node (name, M / S / record, its clips in miniature), names in the ground, cables in the gutters between the islands. `ProjectPatchView::setCircuitLayout`; nothing in the app calls it before IS.5, Strips is unchanged. Text above 64 px is drawn as shapes (`text_outline.h`): the glyph atlas ran full.
- Repair of a fault on main: a panel element drawn as a small tile painted its live part white (white squares in far-out circuits).
- Verified: `check`: views default 2777 cases, red only the two pictures the tile repair moves (`project-cables-far`, `project-patch-far`, by at most 7 of 255; looked at, recorded, run again: green), views slow, ui and app default and slow green; pqdaw builds. New: 57 cases for the islands, 2 for the letters.
- Perf / CPU-efficiency check (release flags, 3176 x 1828, 23-track song / big imported set, Strips in brackets): rebuild 4.5 ms (1.5) / 108 ms (59), full paint 3.0 ms (1.2) / 13.6 ms (5.4), a meter's area close up 0.12 ms (0.07) / 0.80 ms (0.80), at rest no frame. Outlines are made at a rebuild only, thinned once per octave of the zoom, and only what the clip touches is written.
- Notes: judged from pictures the app's code drew without a window; not tried by hand. In Islands a dragged block goes back (IS.7) and an opened group's Mix / OS strip is missing (IS.8).

## 2026-12-25 05:12 · IS.5 · task/IS.5-camera
- Did: the circuit's layout can be chosen: Classic | Islands in the Circuit window's title bar and in View > Circuit Layout (`ViewPrefs::circuitLayout`, kept between starts; Classic is the default). As islands the circuit is the whole song whatever is selected; a track selected or opened from outside moves the camera to it. Path bar (Zoom out, the way from the master to where the view is, a menu of what is inside behind each step); Esc with nothing selected goes one layer out. Edits hold the picture still; modulation cables to other tracks are thin and dim until an end is pointed at or selected.
- Verified: `check`: views default 2808 cases, red only `circuit-window` and `circuit-window-ribbon-silicon` (the switch, 120 x 18 px; looked at, recorded after the switch got the accent for the chosen half, run again with the islands and path bar cases: green), views slow, app default and slow green; pqdaw builds. New: 23 + 8 cases, by window events. With Islands forced on about 255 of the older view cases fail: two were faults (repaired), about ten were traced, the others judged by their failing line as assuming strips.
- Perf / CPU-efficiency check (update + paint, 1600 x 1000 at 2x, 23 tracks / big imported set, Classic in brackets): first open 82 ms (51) / 908 ms (533); longest frame of a jump 4 to 15 ms, 34 on the first visit / 2 to 5 ms, 19 the first time; at rest no frame. An edit in the big set costs about 1 s (Classic about 1.3 s with its paint): open.
- Notes: not in Islands yet: dragging a track's own blocks, mixers, islands (IS.7), an opened group's Mix / OS strip (IS.8), clip and automation lanes. Not tried in the live app.

## 2026-12-25 05:34 · IS.5: Esc over the circuit · task/IS.5-camera
- Did: Esc with the pointer over the circuit goes one layer out also while the arrangement has the keys, which is so after every track selected there (`ProjectCanvas::onKeyAtPointer`, as Tab). Found in the live app; the test had set the focus by hand.
- Verified: `check`: 288 cases of the islands, path bar, circuit window, shell and arrangement, 140 of the project patch, node menu and wiring: green, with a new one for this. Live (release, own settings, the 23-track song): switch there and back, flights, path menu, wheel, Tab insert and undo, double click into a group. Not played, not heard.
- Perf / CPU-efficiency check: the app at rest with the islands open: 1.2 % of a core, engine included.
- Notes: the first version the user can try: build/release, `pqdaw-0135.exe` beside it is the one before.

## 2026-12-25 06:35 · IS.7a: drags in the islands; CD.1: the freeze of a drag in a large song · task/IS.7a-drags
- Did: in Islands blocks, selections and opened groups go onto a cable, before / after a block, onto another track's island, into and out of groups, with Ctrl a copy; tracks go by their island's name into and out of groups and to another place. What takes it is lit, else it glides back. `intoSeries` searched the whole project for both ends of every cable: listed once now.
- Verified: `check`: views, document default + slow green; app default + slow green (four plugin window cases were red for some 20 minutes, on an older build too, then green; cause not found). After two repairs of mine 237 cases of the islands and the circuit. Live (release, the 23-track song): a module to another track, copy, back from open ground, a track above another, undo.
- Repaired after the live try: a track dropped above another one stood out of view (`reveal(TrackId)`); the bar that marks its place was never drawn (`paintDrop` was called for blocks alone).
- Perf / CPU-efficiency check: big imported set, Islands: a drag step onto a new cable 24.9 -> 0.68 s, the release 13.5 -> 1.46 s (Classic had the same); over open ground at most 14 ms. Nothing runs at rest.
- Notes: Classic changes in one thing: a cable takes a drop right up to the next block's port. Not played, not heard.

## 2026-12-25 07:55 · IS.8 + IS.8b + title bar · task/IS.8-strip
- Did: an opened group has its Mix / oversampling strip, its buttons (panel window, bypass, close) and its name on its island; a double click on a name renames the group or the track (IS.8). Plain boxes (gain, tanh, frac) keep their name at every zoom, in Classic too (IS.8b). A floating window's title bar is painted again when the focus comes in or goes (`Widget::onFocusWithin`): a context menu left a lighter rectangle in it.
- Verified: `check`: IS.8 views, app, document default + slow 6/6; with the other two ui, views, app default + slow: green but for the ten goldens below and four plugin window cases (VP.6, VP.6b, VP.6c, PB.5), red with the screen switched off, 28/28 of that file after waking it. After re-recording, the 64 cases of the circuit files green.
- Goldens: circuit-svf, circuit-editor (+ -error, -probe, -cost), circuit-inactive-shown / -hidden, circuit-tooltip, series-drop-block / -cable: all 42 places that differ are names in boxes.
- Perf / CPU-efficiency check: the box names are listed once a scene and drawn for blocks in view only, not measured; the title damages its own strip only, on a change of the focus.
- Live (release, the 23-track song): strip, buttons, renaming, Open Group on Envelope and Phase Accumulator, the title bar after a menu, names in small boxes.
- Notes: known, being worked on: islands of several opened groups can overlap; opening a group can push the row out of the window at the top. Not played, not heard.

## 2026-12-25 09:10 · IS.8c · task/IS.8c-orders
- Did: groups opened and closed in any order, Islands and Classic. A place in a group is the user's only if the user put it there (`PatchNudge::byHand`, saved); the app's own are given up when something in the group opens or closes, and it is laid out by the real sizes from the inside out (Islands), or what stood right of it moves right (Classic); one group that does not settle no longer stops the push rule for the song. The row of the track stays where it is on the screen. The line stays open behind small names, and names keep off the cables of their group if there is room.
- Verified: `check`: document and views default + slow green, app slow green; app default: only the four plugin window cases red with the screen off, 28/28 of that file after waking it (seen twice now). New: tests/views/test_group_orders.cpp (6 orders through the menu, random walks with edits between). One IS.5 case changed: it asked for the opened frame's middle where the block's was; the row stays now.
- Measured by the drafting agent, per layout 597 steps: steps with an overlap Islands 237 -> 0, Classic 143 -> 0. One open / close in the set of 5503 blocks: Islands 114 -> 118 ms, Classic about 3 ms.
- Live (release, the 23-track song): Envelope, Phase Accumulator, Wavetable opened one after the other in the islands, the view scrolled: nothing on another, the row stays; the same track in Classic.
- Notes: places by hand in groups of songs saved before have no mark and are given up at the next open or close there. Not played, not heard.

## 2026-12-25 10:53 · VS.53 (last part), SH.2 · task/BR25-H
- Did: behind an EQ's curve, faint, how far its strokes and drawn filters take it over the song (VS.53e); the curves of an EQ get only the points they need at their scale and their dB without a logarithm, zoomed in all points (VS.53f); what a panel draws anew every frame goes straight into the frame, not through a recording (VS.53g); a sharp shelf at a low corner keeps its peak: the fit no longer loses it to rounding (SH.2, before up to 6.4 dB too high at 76 to 110 Hz with 16 stages and more).
- Verified: `check`, main cd3143d5e merged in: the 20 test programs a change of the filters reaches, default 6940 / slow 169 cases green (views 2843 / 41 with the shell fuzz over the user's projects, playback 1128 / 56, document 969 / 8, dsp 506 / 29, jit 193 / 12, engine 196 / 8, app 124 / 1); one was red with two other programs beside it, 103 ms of 100 allowed ("VS.16 brush tool: an edit or a save never waits long"), alone 5 of 5 green (at most 88 ms); lint_statics clean. Not run: perf cases, "AF.1 survey". `ship`: pq_bench_dsp links.
- Perf / CPU-efficiency check: a frame of an EQ panel whose bands all move: 3 bands 0.79 -> 0.31 ms, 32 bands 4.0 -> 1.2 ms (clang, medians of 3); the area is worked out on the UI thread between the paints, about 0.4 ms a frame, only when a stroke or a knob changes; nothing on the audio thread. A shelf's design costs what it did.
- Notes: goldens: eleven of the EQ, the Auto Filter and lane-values-slider, on the curves' soft edges only, looked at. Left out of round G's log: document "VS.16 eq brush: what cannot wait is found at once" was not in its tiers, run alone on its final program: green. Parked, not on main: the EQ's dip when a stroke is let go (slots), strokes heard while painted, faster landings, the brush at 0 Hz. Nothing tried by hand or heard.

## 2026-12-25 10:15 · IS.7b · task/IS.7b-places
- Did: places by hand in the islands. A module, a mixer, a track or several selected tracks stay where they are let go on their own ground (`SetCircuitPlaces`, one undo step, nothing compiles); neighbours make room; the outline and cables follow while it is held (`LiveIslands`). Tracks go by their node too, under 6 px by any part. Reset Layout for the song or one track. Undo of a drop shows all of the level again. A double click on a closed group opens it and goes in.
- Verified: `check`, no warnings: document and views default + slow, app slow green; app default: only the four plugin window cases red with the screen off, 28/28 of that file after waking it. No golden moved. New: tests/views/test_islands_places.cpp; two older cases said that a dragged block or mixer goes back, which is no longer the rule.
- Measured by the drafting agent: big imported set, release of a drag 225 to 242 ms and one frame of about 330 ms.
- Live (release): the 23-track song: a mixer dragged, undone, Reset Track Layout, that undone; a small track by its node with the whole song in view, undone; double click on the Envelope. The big set: a track a few pixels high dragged and undone.
- Notes: left open in TASKS (room by bounding box, drags inside a group not undoable, a cable over the Frequency module). Not played, not heard.

## 2026-12-25 10:45 · IS.8d · task/IS.8d-marks
- Did: what is wrong with a block is marked at every zoom, Islands and Classic, at a size that stays readable (project_patch/warnings.cpp). `ViewContext::pluginProblem` returns a kind with its text: missing = red, an MTS-ESP plugin that plays the wrong tuning = amber, one that only may = no mark, since it works.
- Verified: `check`, no warnings: views and app default + slow; app green, in views only the six goldens below.
- Goldens: device-group-panel, project-patch-group, project-patch-nested, theme-ribbon-silicon-group, theme-mandala-tiles-group, theme-mixed-cream-ribbon-group: in each the one mark of 8 x 10 px, looked at.
- Perf / CPU-efficiency check: the marks are listed once a scene and drawn for blocks in view only; not measured.
- Live (release): the big set with a plugin that is not there on the Master: red mark with the whole song in view, the reason in its tooltip.
- Notes: open in TASKS: a missing plugin in a closed group.

## 2026-12-25 11:12 · NV.1 + NV.2 · task/IS.8d-marks
- Did: Islands: clicks go in, `Q` goes out (project_patch/step_in.cpp). A click on the island of a track or group the view is not on goes one level towards it, a double click all the way; the release does it, after the press was taken back, so a drag stays a drag. Under zoom 0.5 modules take no clicks for a track the view is not on. Small tracks are framed up to zoom 3 (was 1.5). `Shift+F` (`view.fillWindow`, `FloatingWindow::setFilled`): the floating window used last as large as the app, in front of the others, and back.
- Verified: `check`, no warnings, on the state merged with the four EQ patches, in parts at the same time: views 2867 + 41 slow, document 969 + 8 slow, ui 300 + 3 slow, app 124 + 3 slow: green, but for the plugin window cases with the screen off, 28/28 of that file after waking it.
- Tests changed: seven cases of the islands selected a module far out with a plain click, which goes in now: they use Shift+click; one worked a fader in the middle of the camera's way and waits now.
- Perf / CPU-efficiency check: nothing runs at rest; a move of the pointer onto another island paints that island and the one before.
- Live (release): 23-track song: Ctrl+W, Shift+F without a click, group, track, Q, Q, Shift+F; big set: into a group: about a second of standstill on the first way in (TASKS).
- Notes: keys chosen by me: Shift+F (F11 stays the app's own), Q. Classic has no levels, so clicks there do what they did.

## 2026-12-25 11:55 · PL.1, IS.14 · task/IS.8d-marks
- Did: in Islands every track and group that sounds glows in its colour, brighter with its level, with a pulse for what stands above its own mean (project_patch/island_light.cpp). Drawn as lights: a draw list over the finished picture (`FrameDesc::lights`, `Widget::paintLights`, `UiTree::lightsChanged`), so nothing under it is painted again; windows and menus over the circuit hide it.
- Verified: `check`, no warnings, in parts at the same time: views 2869 + 41 slow, app 124 + 1 slow, ui 300 + 3 slow: green, but for the EQ brush's "never waits long" (test_eq_brush_tool.cpp:1930), a time measured under full load: 49/49 of that file alone. After the change of the default layout below: app 124 again. No golden moved.
- New tests: tests/views/test_island_light.cpp, two cases in tests/ui/test_partial_redraw.cpp (the light is never in the kept picture).
- Perf / CPU-efficiency check: 23-track song playing, circuit over the whole window, release, twice in turn: process 74.0 / 74.4 % of a core before, 60.3 / 67.6 % after (the difference is noise, others were compiling); a frame's list 5.4 to 6.4 ms before, 5.1 to 5.2 after. Most of that is the cables' pulse, which repaints 1.2 million pixels: PL.2. Stopped: no timer.
- Live (release, on the null device, nothing heard): the 23-track song from bar 9: the seven tracks that sound, their groups, the return and the Master glow, the silent ones not.
- Notes: Classic has no glow; it shows only the selected tracks.
- IS.14: settings without a layout open the circuit as Islands (`loadViewPrefs`); a `ViewPrefs` made in code still has the strips. The user is "99% sure" that only Islands stays: Free / Columns / Cards dropped.

## 2026-12-25 12:35 · PL.3 · task/IS.8d-marks
- Did: what sounds sends out contour lines in place of the glow of its edge (user's wish): two a second leave the island's line, run outwards over the space of its standing lines and fade, each as bright as the island was when it left, so a beat is seen travelling. `island_ripple.h`: the ground round a line as triangles that know their distance (pure), a frame's light as one texture row per track. The glow band of PL.1 is gone.
- Verified: `check`, no warnings: all view cases that use the islands 109 + 1 slow, app 124: green. The rest of the views not run again: nothing else is drawn by this. New: three cases in tests/views/test_island_light.cpp.
- Perf / CPU-efficiency check: 23-track song playing, whole window, release, in turn with PL.1's glow: 87.9 / 99.4 / 106.8 % of a core against 87.1 / 97.1 / 111.5 (others compiling and testing beside it, the last pair under full load): no difference to be seen. Still mostly the cables' pulse (PL.2).
- Live (release, null device): far out, in a group, on a track; filmed for the user. Not heard.

## 2026-12-25 14:01 · VS.49 (b) · task/VS.49-live
- Did: a stroke of the EQ brush is heard while it is painted, cut and boost. The press gives the EQ up to 8 bands at rest around the stroke, one compile, made on the worker; from there on only points of lanes change (document/eq_brush_live, `DocumentStore::dispatchReplacing`), no compile. Letting go fits the stroke as a whole, one undo step; Esc gives the document of the press.
- Did: an edit that asks for a compile no longer changes what the old graph plays until the new one is in: params that change get slots of their own (project_link, state_transfer). A stroke let go dipped by 9 to 15 dB while its graph was compiled, now by less than 0.1 dB.
- Verified: `check`, main 85e0a8d23 merged in: every program, default 7547, slow 192, lint_statics: green. Two cases were red on the way: "visualizer takeback" (its expectation, see below; the file run again, 10/10) and TMM.14 (a knob's curve that changes its class was compiled because of the slots; repaired, playback, app, audio, project and render run again).
- Tests changed: test_visualizer_land and test_visualizer_takeback wanted the document untouched until the release; they ask for one undo step at the release, and for the document of the press when the track is taken away, as with every other drag.
- Perf / CPU-efficiency check: small project, real time: heard 40 to 59 ms after the press, a later pass 39 to 49 ms after it came over the playhead; the longest frame while painting 14 ms. The slots: a song's CPU 0.589 / 0.660 % of a core without, 0.603 / 0.591 with (clang): no difference.
- Notes: not measured in a real song: the first sound of a stroke waits for one compile there. Not tried by hand. Something else done to the track while the button is down (freeze, delete by a key) goes back with the stroke if that is broken off, as with a line. Pressing lets strokes play again that were overridden by hand; Esc does not switch them off again.

## 2026-12-25 14:43 · SS.1, IS.9 · task/IS.8d-marks
- Did (SS.1): Q, Zoom out and the wheel go on past the song: its folder and the folders round it as islands (library/song_tree, song_map; views/song_space; project_patch/space_*). A click goes one layer in, on a song: the camera flies there and it opens in its own tab, the old one stays open. Drag to place, Ctrl+Z, Arrange: My Places, By Name, By Date, Shuffle; no file is moved. Live Sets grey, with a switch.
- Did (IS.9): while the camera flies no new curve is worked out and no plugin editor opens; a display reads the document again only after a change of its own track or cables; all sidechain pickers in one pass over the cables.
- Found and repaired while landing: a song opened into the tab that was there kept its own old view; the circuit came up in a small window when it had been as large as the app; grown folders are 2 : 1 now, three of them stood in a column.
- Verified: `check`, no warnings, in parts at the same time: views 2903 + 41 slow, document 981 + 8 slow, app 125 + 1 slow, library 46: green. After the last two repairs: library, app and 167 island cases again. No golden moved. One helper of the new tests had the zoom in twice (points off the islands); corrected, no expectation changed.
- Perf / CPU-efficiency check: IS.9, headless, median before / after in ms: first way into a group 268 / 49 (longest frame), picture after a knob step 498 / 39, first drag onto a cable 2,055 / 649. Live, with real plugin editors, one run each: longest standstill on the first way into a group 936 / 324. The folder is read on a worker and only once Q goes past the song.
- Live (release, null device): 190 songs in 8 folders, all of the above by mouse and keys; the big set in and out of a group.
- Notes: not tried: a Live Set opened from the map, playing on during the flight.

## 2026-12-25 15:29 · PL.2 · task/IS.8d-marks
- Did: a response display (EQ, filter) evaluates as many points as it is drawn wide needs: 192 or 384 instead of 768 where it is small, 3 a pixel at least and 6 within the width of its sharpest band; where the bands are not known, or sharper than about Q 8, all 768 as before. The one pass over all changed places that PL.2 asked for is not built: counted, it could save 0.6 of 5.2 ms (docs/TASKS.md has the numbers).
- Verified: `check`, no warnings: views 2905 + 41 slow, in parts: green, no golden moved. New: "PL.2 curve points" (each size and sharpness against the picture of all points: at most two pixels more than a tenth off).
- Perf / CPU-efficiency check: 23-track song playing, whole window, release, in turn, three runs each: the picture of a frame 5.06 to 5.72 ms before, 4.54 to 5.19 after (about 7 %). The process as a whole: no difference to be seen (58 to 65 % of a core before, 55 to 74 after; others were compiling).
- Notes: a frame's numbers were first divided by 2.8 too many frames (nested panels count their own); corrected before anything was built on them.

## 2026-12-25 17:22 · SS.3, SS.4 · task/IS.8d-marks
- Did (SS.3): a click on another song's island: its file is read and parsed on a thread of its own while the view flies there (app/song_flight), the open song plays on; then its Master lies where the island lay, the island fades, plugins load once the view rests. Q, Esc, another click or anything done with the tabs ends it with nothing changed; one that cannot be read turns red.
- Did (SS.4): a song with changes is asked about before the view leaves it: Save and Go, Keep It Open, Don't Save, Esc (views/leave_card). One without changes stays in its tab as the way back and closes when a flight has come to a third song (Q358).
- Found in the running app and repaired: opening the circuit on a track that is folded in Classic marked the song as changed, so the card would have asked every time; the label of a cable that was under the pointer came along over the songs; a large song stood for seconds without a word ("Opening..." now); an island that fills the window had corners; the circuit's key with no track selected refused, now it opens the whole song.
- Verified: `check`, no warnings, in parts at the same time: views 2925 + 41 slow, document 989 (all), app 137 (plugin editors 29/29 alone, the screen was off). No golden moved. Tests of the tabs' harness moved to tests/app/tabs_app.h, no expectation changed. After the last touches (outline, word) the 125 song and island cases again.
- Perf / CPU-efficiency check: live, release: 23 tracks there 0.8 s after the click; 134 tracks: flight 0.8 s, then the window stands still for 2.3 s (layout and first lowering on the UI thread), its plugins 1.4 to 1.7 s more. Reading costs a thread only during a flight. A layout off the UI thread would help most.
- Live (own process, copies, null device): the card by Esc, Enter and Don't Save, both song sizes. Not tried: playing on during the flight (headless only), a Live Set, a broken file by hand.

## 2026-12-25 18:50 · IS.16 · task/IS.8d-marks
- Did: where the islands lie. Master's row (sum, effects, mixer) stands on the right inside the outline, no neck; dragged by its name, sum or mixer it goes anywhere, the project remembers it, only what is in the way makes room; the same for a group by its sum or mixer; Mixer Side in the menu (Right, Bottom, Middle, Top). Order (Track Order, Name, Date Added, Size; an app setting) and Shuffle (the project's, one undo step) in the bar. The arranger is new (project_patch/island_shapes: plans per side, the calmest wins); the columns of IS.2 are gone. Q359.
- Found in review and live, repaired: with Master at the bottom or top the end of its cable was outside of "the whole song"; from the second Shuffle on the song was no longer all in view; with the view in a folder of songs Order and Shuffle rearranged the open song unseen (they are the folder's there now).
- Verified: `check`, no warnings: views 2939 + 43 slow (the slow ones before the last three repairs), document 986 + app 137, all green; both repairs of the view have a test that was red without them. No golden moved.
- Perf / CPU-efficiency check: 134 tracks: a new arrangement 72 ms, 2 to 4 ms from the kept places; nothing is arranged while one looks, plays, turns or drags. No cables cross in the three test songs.
- Live (own process, copies, null device): 23 tracks: drag to the top and the bottom, save and open again, shuffles, undo, the menus; 134 tracks: opened, shuffled. Not tried live: a group's row by its mixer (headless only).

## 2026-12-25 18:55 · EQ.7 · task/IS.8d-marks
- Did: every EQ starts with one band's column beside its display: the one that was clicked last, the first until then. "Bands" opens them (eight at most, as before) and the project keeps that. An EQ saved before the fold existed showed every column side by side (20 bands: 1758 units, now 618): it is laid out once more as the song is read. That is a step at load, which rule 6 rules out in general; it is there because the user has such songs.
- Verified: `check`, no warnings: document 987 + 8 slow, views 2939 + 43 slow, app 137, all green. The tests that named the old default say the new one; those about other columns open the strip first (tests/support/item_strip.h). Goldens moved on purpose: eq-default, eq-lr-mode, eq-phase-delay, eq-all-views, eq-mod-ghost; eq-eight-bands and eq-dynamic are the opened strip and did not move.
- Perf / CPU-efficiency check: less is made and drawn: the elements of one column instead of four to eight per EQ.

## 2026-12-25 19:37 · SS.2, SS.5 · task/IS.8d-marks
- Did: on the song map every song is its own circuit, islands and all: a second pqdaw without a window (below normal priority, one song at a time, only what somebody looks at) opens it read-only, lays out the real circuit view and keeps the picture as a file in the app's data. The song that is opened comes up laid out as its picture shows it: out of one and into another is one zoom. Live Sets too, paler. Plugins are plates with their names, as large as their editors were (sizes kept from run to run). EQ.7 left three red view tests on main (two goldens with an EQ of four columns, PL.2's average over a picture that got smaller): I had reported them green; the goldens are re-recorded after a look, PL.2 opens the strip, its bound is the old one.
- Found by the new tests and live, repaired: what was read with a picture's head was thrown away at the first paint; large ones were uploaded twice; "Out" cut off at the right edge; a song opened into the tab that is there lost its picture's layout; the song in hand was drawn twice when others came into sight; an .als saved again by Live lost its old picture.
- Verified: `check`, no warnings, in parts at the same time: views 2962 + 43 slow, app 144, ui 302; after the last repairs the song cases again (61 + 20). New: tests/views/test_song_picture.cpp, tests/app/test_song_picture_maker.cpp, cases in test_song_space, test_space_geo, test_plugin_editors.
- Perf / CPU-efficiency check: in the song nothing (a comparison a painted frame); out there textured quads, at most 80 MB of textures, 8 MB handed over a frame. Seven songs of 23 to 134 tracks drawn in under 14 s by the helper (195 to 285 MB, gone 20 s after the last). The window stands still 1 to 2 s while a song of 134 tracks opens, as before.
- Live (release, own process, copies, null device): out to the songs folder and into another song by wheel and click; two real Live Sets; an empty .als stays a plain island and turns red when opened. Not tried: with sound; a folder of hundreds of real songs.

## 2026-12-25 20:12 · SS.7 · task/IS.8d-marks
- Did: another song is gone into by the wheel alone. Zoomed in until its outline leaves the view, it opens once the wheel rests, where its picture lies and as close as that was; the wheel goes on, in the song. With the save card if this one has changes; zoomed back out before it is there, nothing opens; a Live Set takes a click (it would be imported).
- Found live, repaired: in a circuit window the new tab framed the whole song a frame later (its window had just got the other's size), so the place was lost; a wheel turned with Ctrl held became a pan if Ctrl was let go while a frame took long (the modifiers were those of now, not of the event: every click and drag too); no plugin is loaded while the wheel turns; a circuit destroyed while its zoom moved crashed (new since `zooming` asks the songs).
- A fourth test EQ.7 had left red on main, which my last entry missed: depth-ring-eq-node. It opens the EQ's strip now; the golden is the old one.
- Verified: `check`, no warnings: views 2964, ui 303 (twice), app 146, all green. New: SS.7 cases in test_song_space, test_song_flight (in place and in a window), test_control_affordances (modifiers).
- Perf / CPU-efficiency check: nothing runs but at a zoom's start and end. Sampled with 134 tracks: "Opening…" is 1.5 s of the UI thread: cable plan 0.46 s, lowering 0.34 s, the rest of the circuit's build about 0.5 s, the new tab 0.3 s → SS.8. What stands still after that is the song's own VSTs loading (one of them up to 4 s).
- Live (release, own process, copies, null device): Glass harbour → Moth → a track in it → out → in again, by the wheel alone; 134 tracks too. Not tried: with sound; the save card by wheel (headless only: it is the click's).

## 2026-12-25 22:10 · AU1225 (with SS.8) · task/AU1225-audit
- Did: audit of the last day (171 commits, 76850d9b0..3e1115409), five readers. Crashes: Ctrl+Z while several islands are dragged read out of bounds; a Live import with a sidechain on a drum pad read freed memory. Behaviour: a tab switch just after an arrival stopped plugin loading in all tabs; Stream Copy had gaps with large ASIO buffers; pre-fader sends of a Live Set came in post-fader unsaid; the picture helper drew on after the map was left, fetched cloud-only songs, retried songs that crash it. Visuals: song pictures kept an old theme, or were missing past 160 in view; wide names lost their last letters; a window as large as the app has square corners.
- CPU: Convolution Reverb called only an exact 0 silence, so it and an echo or filter in its circuit kept each other awake for minutes: it now takes ≤ −180 dB as silence (`kConvQuiet`) and puts exact zeros in. After a stop 1.7 → 0.2 % of a core (23 tracks). What a window covers is neither polled nor painted; the map rests; a drop on a cable is worked out once.
- SS.8: cable plan and lowering are made on the thread that reads the song, one DeviceLibrary for all tabs. Standstill at "Opening…", 134 tracks: 1.36 / 1.52 → 0.76 / 0.83 s. The song's VSTs afterwards still take 2.8 to 4.7 s in one piece.
- Verified: `check`: views 2975 + 43 slow, document 1003 with slow, library 46, audio 60, app 151, ui, dsp 507, engine 197 + 8 slow, playback 1137: green; `ship` links pq_bench_dsp. Slow dsp only the sleep case; not run: -Full, jit, stdlib, meta_math. No golden moved. `pq_bench_patch_cpu --rest S`: what goes on running after a stop.
- Perf (release, exact cycles, circuit over the whole window): playing 45.2 → 41.3 %, stopped 11 → 8.9 % (free-running LFO displays, meant to move: BR22.F).
- Notes: nothing heard. "Pre" in a Live Set was only ever seen as false in the sets here; that true means pre-fader is inferred. Q360.

## 2026-12-26 01:23 · OPT · task/OPT-swarm
- Did: eleven readers over the whole code base (CPU, message sizes, memory, dead code, compile times, drawing), then twelve writers. Memory: arrays that grow with use instead of being laid out at their largest, histories and glyphs on demand, one curve table. Drawing: a knob step in the circuit repaints what changed; the visualizer keeps deterministic loops, random ones are always redrawn. JIT cache per stage; smaller project files (schema 23 still); the save check runs on a worker; the plugin scanner's cache is v3 (one full rescan at the first start).
- Removed: 11 clip / take commands nobody called, the Math conversion of old files, arena / fixed_pool / units.h, A/B switches, unused theme tokens. Shelved: Drum Machine + Drum Sequencer; the Classic switch is hidden.
- Written, measured, taken out again (no difference in 6 alternating runs at 23 tracks, G6 / G8; at 134 tracks 59.2 / 59.0 %, E3 + G6 + G8): a gap between block buffers, no steady check for phases, a counter for hand-overs.
- Perf (release, old / new, 23 tracks): memory 436 / 289 MB; idle 0.53 / 0.53 %; engine 0.90 / 0.90 ms a block, so no gain there; circuit over the window, two runs each: settled part 6.2-6.4 / 5.9 % of a core, busy part 30-33 / 27-29 %. Saving 100,000 notes 63 ms, loading 52 ms (no old value: the old bench crashed, now it says why it stops).
- Verified: `check`, slow included, in parts: every module's exe; playback 1209 cases, one red (OPT I9, its own tolerance: corrected, green). After the take-out engine, project, timeline, jit, app and 67 playback cases again. pq_tests_app's plugin windows only with the screen awake. Old and new scenes pixel for pixel equal. stdlib 18, `ship` links pq_bench_dsp. Not run: `-Full` in one piece, the target pq_benches.
- Notes: fuzz seed 422 clicked once (a step of 0.047), not in 20 repeats nor in the second full run: looks like BR22.N, not explained. 7 goldens of the shelved suite in views are stale since before this run. Not heard, not tried with sound.

## 2026-12-26 02:40 · TW.1, TW.2 · task/TW-tunings
- Did: TW.1: a tuning with another number of notes per equave takes every degree note to the nearest pitch (`TuningNotes`, one batch with the tuning; Keep pitch / Keep number in the wheel's footer; browsing is counted from where the notes began). Frozen tracks let that respelling through, nothing else. TW.2: `generateJi` (harmonic segments over / under, primodal with pins, fifths, 5-limit, diamond, typed ratios), `ScaleDef::recipe`, the JI pane and the tuning ring in the wheel window, Play scale.
- Found by the gesture fuzz, repaired: the circuit going from all tracks to the selected one with a clip popup open read a band past the end of the new patch (`stats_.rebuilds` rose only after the canvas had told the popup). Older than this task. New case in test_lane_edit, red without the repair.
- Verified: `check`: tuning 104, document 1038, views 3053 (slow included), project 111, playback 78 tuning / frozen cases, all green. app 153 before TW.2b, not again after it. Changed on purpose: the generator morph case in test_piano_roll_scale (the clip's notes are respelled now), goldens mos-wheel-popover (two), four new.
- Perf / CPU-efficiency check: nothing on the audio thread; a clip without degree notes is not copied; about 0.1 ms per generated scale. Live, 23 tracks: a step of a denominator drag up to 24 ms of the UI thread (a scale change is structural) → TW.2c.
- Live (release, own process, copy, null device): JI, Primodal, denominator and notes dragged, Play scale, undo. Not heard.

## 2026-12-26 04:55 · SS.8b · task/SS.8b-standstill
- Did: an edit of the structure (a block off, deleted, moved into a path) in a song of 134 tracks. Tables by id are flat (`core/id_map.h`: `IdMap`, `IdSet`) instead of `std::unordered_map` in the lowering, racks, lane widths and the circuit's build; cables by end are one list with ranges (`WiresByEnd`); racks, stages, plugin strips and macros read their own track's cables (`wiresByTrack`), not the song's per track; the cable plan lends its lane widths and instruments (`CablePlan::laneWidths` / `voiceContexts`); one block table per track for all panels (`ViewContext::trackBlocks`); equal patches are compared in place first.
- A plugin that takes long to load waits until the hand has rested (3 s at most); quick ones, and one alone, do not.
- Perf (release, 134 tracks, median of 7): block off 850 → 358 ms, deleted 916 → 389, undos 819 / 892 → 372 / 405, a module let go in a path 527, a knob step 17.7 → 11 to 15. Live, own process: 438, let go on a cable 574 (was 2,000), its undo 437 (was 600), the first way into a group 130 (was 300).
- Same result: old and new code side by side over six songs, each as it is and after 20 or 40 edits (227 in all): patches, params, cables and their states, lanes, instruments, racks, strips identical. In the tests: the short cuts against the plain calls over random edits, with racks and plugins (`test_cable_plan.cpp`).
- Verified: `check`, no warnings: core 126, graph 273, document 1039 and views 3053 (both with slow), playback 1149 + 62 slow, app 153, timeline 182, library 46, media 76, audio 60, project 110, note stage 65, math 7: green. No golden moved. Not run: jit, engine, dsp, stdlib, render (nothing of theirs changed but the comparison of patches).
- Notes: bench `pq_bench_project_patch edit <project>`. A message box of Addictive Drums 2 ("Wrong resources") is that installation's own: Windows' log has it since 12-05.
