# VP.12 review: MIDI clips, plugin hosting (VST3 + CLAP), pitch out, editors, MTS-ESP, MIDI map, MPE input — main at dcbd1858

Scope: `git diff 96ad385e..dcbd1858 -- src tests bench cmake` (VP.1 – VP.11, VP.4b, VP.6b, VP.10a/b; FD.11/12 in the
range are out of scope); docs/plans/VP.md, PROGRESS VP.1 – VP.7, Q320 – Q343, ARCHITECTURE "Plugin hosting" and
"2. Threads" → "The integration contract" items 3 and 7, CLAUDE.md rules. Read-only review. **CONFIRMED**: traced in the
code (file:line). **PLAUSIBLE**: the mechanism is real, its trigger or impact was not reproduced. The UI was judged from
the committed goldens of the run (pianoroll-midi, browser-plugins, plugin-panel, plugin-prefs, midi-prefs); a live
session of my own pqdaw.exe (release, this worktree) started and closed cleanly, but the desktop could not be captured
(PrintWindow of the Vulkan swapchain and CopyFromScreen both black: the session's screen was not available), so no live
screenshot of MIDI Map mode, the "ED" button or a node editor was taken — none of the three has a golden either (L-UI4).

## Verdict
The RT core of the plugin path is sound: one call per block, the slot's suspend / busy handshake is a correct Dekker pair,
`RtTrapSuspend` + MXCSR restore wrap exactly the plugin's `process`, our own host callbacks re-open `RtScope`, every
lifecycle call (create, activate, state, destroy, editor) is on the main thread — offline renders included, through
`MainThreadCalls` — and no path lets the audio thread reach a destroyed instance. PitchOut, MtsTables and the live-input
preamble allocate nothing and are bounded. The problems are at the edges: (1) the pool's state cache is keyed by device
id only, so a hot-swap (or its undo) to a DIFFERENT plugin feeds plugin A's state into plugin B before activation — the
VP.7-flagged bug, confirmed and wider than reported; (2) two MIDI-clip holes (overdub into a MIDI clip violates the
clip invariant; `pruneJi` drops JI `written` identities in MIDI clips) that break the "interchange cleanly / lossless"
claim, whose VP.5 oracle only covers the one case where both paths compute the same double; (3) host-protocol gaps
real plugins will hit (a latency-change restart loop, VST3 controllers never told host-side values, param rescans /
`request_process` ignored, every CLAP note-dialect plugin assumed to honour the tuning expression). No test was
weakened to pass; the removed assertions in the diff are FD.11's (renames, re-justified tolerances) and two VP.4 atom
rules widened with a stated reason.

Counts: **High 3 · Medium 13 · Low 24.**

## High

**H1 — A hot-swap (or its undo) to a different plugin creates the new instance from the OLD plugin's state. CONFIRMED
(delivery); the crash PLAUSIBLE.**
- `hotSwapDevice` (src/views/src/browser/library_load.cpp:269-296) → `ops::replaceDevice` (src/document/src/edit_library.cpp:10-41)
  keeps the device id (`top->id = device`, RemoveDevice + AddDevice). `ProjectLink::onDocumentChange` syncs the pool
  synchronously inside the dispatch (src/app/src/project_link.cpp:1370-1376).
- `PluginPool::syncHere` (src/app/src/plugin_pool.cpp:209-214) sees the identity change (`format:uid`) and `retire`s
  the old instance, which saves its state into `stateCache_[device]` (:190). The loop at :219-227 then `make`s the new
  plugin for the SAME device id; `make` takes `stateCache_[device]` first (:146-148) and `prepare` calls
  `inst.loadState(blob)` before `activate` (:163-166). Plugin B receives A's blob.
- `loadState` only rejects the other FORMAT (magic "PQV3" vs "CLAP": vst3_instance.cpp:648, clap_instance.cpp:614), so
  VST3 → VST3 and CLAP → CLAP pass: `IComponent::setState` / `setComponentState` / `clap_plugin_state.load` get another
  vendor's bytes. Plugins parse their own chunk formats with little validation; a crash on load takes the whole app
  (in-process hosting).
- Worse than the VP.7 note says: (a) a preset hot-swap then calls `seedPluginState` (library_load.cpp:294), which loads
  the right state over it on the live instance — the foreign state lives only until then, but it was already parsed;
  (b) **undo / redo** of any A → B hot-swap does the same in reverse with no seed afterwards: A is re-created with B's
  state and keeps it; (c) a selection walk in hot-swap mode (BrowserPanel::select → loadInPlace, browser_panel.cpp:821)
  hot-swaps on every arrow key, so a list of presets of different plugins feeds each one the previous plugin's state.
- Fix: key the cache by identity: `stateCache_` → `map<uint32_t, pair<std::string /*format:uid*/, vector<uint8_t>>>`;
  `retire` stores `{e.key, state}`; `make` uses a cached blob only when its key equals `identity(*d.plugin)` (else
  leaves it for the undo that brings A back — keep a small per-device map of identity → blob so A ↔ B undo/redo restore
  each one's own state); `seedStates` / the VP.7 seed hook carry the identity (the preset's `patch`). Test (pq_tests_app
  with the test plugins): hot-swap pq_test_synth → pq_test_fx preset (both VST3) and undo / redo; the fx's lifecycle log
  must show no `setState` of a synth blob, and the synth must come back with its own "state" counter.

**H2 — Overdubbing into a MIDI clip puts Degree / Cents notes into it; the clip invariant refuses the commit. CONFIRMED
(no conversion on the path); the lost take PLAUSIBLE.**
- `overdubNotes` (src/document/src/edit_takes.cpp:271-286) appends the recorded notes (live-input identities: Degree in
  Keys mode, Cents in Hz mode) to the host clip with `withNotes`; nothing in edit_takes.cpp, project_link_record.cpp,
  recording.cpp or midi_capture.cpp converts to Key (`grep NoteClipMode::Midi|notesForClip` finds nothing there).
  `checkClipMode` (checks.cpp, "a MIDI clip holds only key notes") then fails the whole recording edit.
- Fix: run the host clip's added notes through `notesForClip(p, path, clip, added)` as note_flatten.cpp:93 and
  edit_notes.cpp:296 do (curves keep their note ids). Also check Capture MIDI into an existing MIDI clip. Test: record
  over a MIDI clip in pq_tests_app / the recording tests, assert Key notes at the played keys and the take kept.

**H3 — `pruneJi` deletes JI `written` identities in MIDI clips (split, trimmed duplicate, consolidate). CONFIRMED.**
- src/document/src/edit_common.cpp:329-359: a `written` is kept only for an anchor or a note whose
  `noteAnchorOf(n.pitch)` is a group's anchor. In a MIDI clip every member's pitch is a Key, so `noteAnchorOf` is
  invalid and every non-anchor member's `written` is dropped. Callers on MIDI clips: split (edit_common.cpp:185-186),
  trimmed duplicate (:726), consolidate (edit_clips.cpp:406, 473).
- Effect: split a converted clip, convert back to Hz: the Ratio originals return but the members lost their written
  identity, so the group plays pure JI where it was tempered — the "lossless" round trip (D1, VP.1) breaks after any
  split or consolidate.
- Fix: in a MIDI clip take the member's anchor from `findNoteConverted(c, id)->original` (or skip pruning `written`
  while `c.mode == Midi`). Test: test_clip_mode.cpp fixture → Midi → split → Hz equals the unsplit round trip.

## Medium

**M1 — A latency change can restart a plugin forever. CONFIRMED mechanism, trigger PLAUSIBLE.** `PluginPool::pump`
(plugin_pool.cpp:309-314) restarts on `kLatencyChanged`; CLAP allows `latency.changed` only *during activate*, and
`HostedPlugin::restart` (hosted_plugin.cpp:48-60) re-activates without draining the flags it raises, so a plugin that
announces its latency in every `activate` (legal) re-raises the flag and the 50 ms poll restarts it again — each restart
is a pass-through dropout + start_processing. Only `make` drains (:182); device-rate restarts (:280) and `kRestart`
(:306) do not. pq_test_synth deduplicates (synth_clap.cpp:104), so the tests cannot see it. Fix: in `restart`, take the
flags raised during activate (`requests().takeFlags()` masked to latency / tail) and refresh; restart only when the
latency really differs (VST3) and at most once per pump; a test plugin mode that calls `latency.changed` in every
activate.

**M2 — Every CLAP note-dialect plugin is assumed to honour the tuning expression; Tuning becomes its default. CONFIRMED
(code), impact PLAUSIBLE.** clap_instance.cpp:400 `d.noteExpressionTuning = m.clapDialect`. Supporting the CLAP note
dialect says nothing about `CLAP_NOTE_EXPRESSION_TUNING` (many CLAP synths take note events but ignore tuning / only
handle volume or pressure). Default pitch out is then Tuning (hosted_plugin.cpp:24, plugin_devices `defaultPitchOut`)
and VP.7 prefers the CLAP format for such plugins (Q342), so a 31-EDO clip plays silently at the nearest 12-TET keys.
Fix: default MPE for CLAP unless verified; verify in the scan child for instruments (render a note with a +1 st tuning
expression and measure the pitch of a few hundred frames — the child already instantiates and activates), store
`noteTuningVerified` in the cache; keep "Tuning" selectable by hand.

**M3 — A VST3 controller never learns host-side values, and processor output values are dropped. CONFIRMED.**
`Vst3Instance::setParam` (controller + processor) is called only in the pool's `prepare` (plugin_pool.cpp:168-169);
afterwards panel knobs, automation, modulation and MIDI mappings reach the processor only as param points
(image_host.cpp pluginKernel), and `ProjectLink::pumpPlugins` drops `ParamEdit::Output` (project_link.cpp:830). For
split component/controller plugins the editor shows stale values (a knob moved in pqdaw does not move in the plugin's
window; meters / processor-driven params never update). Fix: the pump forwards Output edits to
`controller->setParamNormalized` (main thread), and document / automation value changes of exposed params go to the
controller on the main thread at UI rate (no pending push: the processor already gets the point).

**M4 — Param rescans / value changes from the plugin are ignored, and reload applies stale document values over the
plugin's state. CONFIRMED.** `kParamsChanged` (VST3 restartComponent kParamValuesChanged / kParamTitlesChanged, CLAP
`params.rescan`) is raised (clap_instance.cpp:196) but `pump` never acts on it. A preset loaded in the plugin's own
editor changes values without performEdit, so the document's exposed values stay old; on the next project load
`prepare` writes them over the restored state (plugin_pool.cpp:167-169), partly reverting the user's preset. Fix: on
`kParamsChanged` re-read the exposed ids (`getParam`) and write them to the document as one non-undo update; CLAP INFO
rescan → rebuild `paramTable` with the slot suspended.

**M5 — CLAP `request_process` / `params.request_flush` while the plugin sleeps are lost. CONFIRMED.** `kProcess` is
never handled; `pump` flushes only when inactive (clap_instance.cpp:688). When idle-by-tail / `CLAP_PROCESS_SLEEP`
skips `process` (hosted_plugin.cpp:96-102), a plugin that asks to be woken (GUI gesture events to flush, a sample
finished loading) is not called until audio or notes arrive, so editor edits do not reach the document. Fix: an atomic
`wake_` in HostedPlugin set by the pump on `kProcess | kParamFlush`, cleared in `run` (resets `sleeping_` /
`quietFrames_`).

**M6 — The interchange oracle (VP.5) proves only the trivial case. CONFIRMED.** tests/app/test_pitch_out_link.cpp:169
uses Degree notes in 31-EDO with consecutive Keys input: every key is 60 + degree, offset 0, so the Key resolver
returns the same double as the Degree path and MPE / Tuning send `nearestKey(hz)` in both (Q334). The curve / vibrato /
pressure cases (:212, :268) never convert. Uncovered: non-zero offsets, Ratio (reference- and note-anchored), Cents, JI
groups / warps, .kbm and TwelveTet maps, Hz input, tuning signals — exactly where H2, H3, M7, M8, M9 live. Fix: run the
same stream comparison on test_clip_mode.cpp's fixture (Ratio-anchored, Cents, below key 0, a curve, a group) under a
TwelveTetNearest map and a .kbm; compare float32 Hz first, then the streams (≤ 1 LSB on bend values if not identical).

**M7 — MPE MIDI export sends a Key note's own key, which Q334 rejected for pitch out; 53-EDO clamps the bend.
CONFIRMED.** midi_export.cpp:156-159 bends from the Key note's key to its Hz: in 31-EDO key 91 gets −19 st, in 53-EDO
key 127 sits ~52 st below its 12-TET pitch, beyond ±48, so `mpeBend` clamps and the note exports out of tune silently;
an Hz clip and its MIDI copy export different MPE files. Fix: `nearestMidiKey(*np.hz)` for Key notes in MPE export
(as pitch out does); keep the own key in the Degrees / 12edo modes.

**M8 — Raw pitch out and internal `voice.key` differ between an Hz clip and its MIDI copy. CONFIRMED.** Hz clip:
`midiKeyOf` = 60 + absolute degree (or the .kbm key), nearest 12-TET for Ratio / Cents (midi_key.cpp); MIDI copy: the
key `nearestKey` picked in the track's input map (clip_mode.cpp). 31-EDO with the TwelveTetNearest map: degree 18 →
key 78 vs 67; a 386 ¢ Cents note on the consecutive map → 64 vs 70. Drum samplers / key zones hear different keys.
Fix: Hz → Midi picks the `midiKeyOf` key when it is mapped (residual as offset), else the nearest; or document Raw as
mode-dependent in D2 / the device's menu tooltip.

**M9 — Consolidating a looped MIDI clip leaves the originals' anchors pointing at the first pass. CONFIRMED.**
edit_clips.cpp:431-433 copies `NoteConverted::original` as is; the `noteMap` remap (:440-447) touches only
`notes[k].pitch`, which are Keys in a MIDI clip. After Midi → Hz a second-pass member joins the first pass's group.
Fix: remap `noteAnchorOf(original)` through `noteMap` like the pitches.

**M10 — Live MPE expression is never coalesced; at MPE rates it overflows the track's event buffer. PLAUSIBLE.**
live_input.cpp:488-546 queues every bend / pressure / CC 74 message as its own Pending event; `voice.pressure` /
`voice.timbre` are param-rate (read at the block end), so all but the last per (note, kind) per block are wasted. Ten
fingers × 3 dimensions × ~1 msg/ms ≈ 300 events per 512-frame block > `kTimelineEventsPerTrack` (256): the buffer's
overflow rule drops the newest — the values the voice should end on (a pressure release to 0 can be lost). It also
inflates `numPending_`, which every slot task's `emit()` scans (:786). Fix: in `queue()`, replace an undone Pending of
the same (slot, noteId, kind) instead of appending (keep its frame, ramp from there).

**M11 — Expression records can push note-offs out of the record ring. PLAUSIBLE.** live_input.cpp:268-284, :507-545:
Bend / Pressure / Timbre records share the 4096-entry ring with On / Off; a ~300 ms UI stall at MPE rates fills it and
`tryPush` drops the next record — possibly an Off, so the recorded note runs to the end of the pass. Fix: headroom for
On / Off (drop expression records above ~3/4 full), or a separate ring.

**M12 — MTS-ESP tables are recomputed in the serial preamble with ~2k `exp2` per block while a tuning param moves.
PLAUSIBLE (CPU).** mts_tables.cpp:298-325 from `Engine::onHook`: 128 keys × up to 16 tables, one `exp2` (+ sometimes
`tuningCoefficients`) per Degree key per image block, ~20 – 40 µs on the single-threaded part (≈ 2 – 3 % of a 64-frame
block, no parallelism); VP.11's 1.26 µs measures one table. Unchanged params cost a memcmp (fine). Fix: one `exp2` per
distinct degree mod n per table × the period ratio per octave, or recompute every N-th block while moving (the master
pushes at ~1 ms anyway); bench row for 16 moving tables.

**M13 — Offline renders (export / freeze / bounce) with MtsEsp plugins: the plugin hears the LIVE master's table.
PLAUSIBLE.** An offline link has its own `MtsOutput` (project_link.h:1037) and computes its own tables for the key
choice, but only the live link's master pushes to LIBMTS.dll, and a real MTS-ESP client reads the system-wide table.
With automated / modulated tuning, an export plays keys chosen from the render-time table on a plugin tuned to the live
(stopped) table. Also: offline pools are never pumped (no `on_main_thread`, timers or restart handling for export /
freeze instances: `ProjectLink::pumpPlugins` pumps only `plugins_`), so a CLAP that finishes loading through
`request_callback` renders wrong. Fix: during an offline render with MtsEsp plugins, have the master push the render's
tables (or refuse / warn "MTS-ESP plugins render with the live tuning"); pump offline pools through `onMain` every N
blocks.

## Low
- **L1 — `stop_processing` on the main thread while `is_audio_thread` and `is_main_thread` are both true** (Q325,
  clap_instance.cpp:444-449). No data race (slot suspended); plugins with per-audio-thread state or "not main"
  asserts may misbehave. Improvement: a stop flag the next `process` honours when audio runs, the current path only
  when the device is closed / offline.
- **L2 — Preset state loaded into a live instance concurrently with `process`** (project_link.cpp:728). Legal for VST3
  and CLAP, fragile in practice; wrap in `slot().suspend()` / `resume()` (one block of pass-through).
- **L3 — Small data races (UB, benign today):** `HostRequests::setWaker` writes two plain fields after the plugin is
  active (host_requests.h:76, plugin_pool.cpp:126/180) while the plugin's threads may `raise()` → `wake()`;
  `dropped_` counters `++`'d on audio and main (clap_instance.cpp:166, 663; EventListImpl / ParamChangesImpl);
  `slots_[k]` plain pointers written on main, read by the compile worker (plugin_pool.cpp:225, image_host.cpp:870).
  Fix: waker passed at create (or one atomic pointer), relaxed atomics, `std::atomic<PluginSlot*>`.
- **L4 — `ClapInstance::getParam` lazily builds `paramTable` while active** (clap_instance.cpp:655; unreachable today).
  Remove the lazy build.
- **L5 — `kReloadComponent` / `kIoChanged` only re-activate**; bus counts and `desc_` (mainIn / noteIn) are not re-read
  (hosted_plugin.cpp `run` keeps the old layout).
- **L6 — `graveyard_` grows for the session** (plugin_pool.cpp:192): each retired HostedPlugin keeps its event table
  and crossfade cache. Free entries when their slot index becomes reusable (10 s).
- **L7 — A plugin device moved to another track** (MoveDevice keeps the id → the same slot) is called by two units'
  tasks in the fade block(s): the old unit's fading image (`pluginTwin`) and the new unit's new image — two process
  calls in one block or a contended silent block, and the twin-cache fields read across tasks
  (plugin_slot.cpp:30, :52). PLAUSIBLE, brief. Fix: a moved plugin's old image passes through (the slot remembers the
  owning unit / image epoch), or drop the old unit's fade for plugin ops.
- **L8 — Null deref risk in idle detection:** hosted_plugin.cpp:127 reads `c.out[ch][f]` without the null check :99
  has. Guard it.
- **L9 — Hot-swapping to a plugin ROW (not a preset) without a Defaults preset is refused** with "a plugin device keeps
  its plugin's description": `hotSwapDevice` builds `makeDevice(patch)` with no `PluginRef` (library_load.cpp:285;
  checks.cpp:587). Build it with `catalogPlugin(ctx, patch)` as `addCatalogDevice` does (and fix H1 first).
- **L10 — "Tuning" is offered in the Pitch out menu for plugins without it and refused on pick** (doc_target.cpp:787-792;
  VP.5 "not done"). Disable the item with the reason instead.
- **L11 — Control-feedback ring full drops the NEWEST value** (live_input.cpp:691): the gesture's end can be lost and
  the document disagrees with the engine. Keep a per-mapping latest value + dirty flag.
- **L12 — Two mappings on one target share a `ControlState`** (project_link_input.cpp `controlDescs`): Pickup / Scale
  state mixes. Key it by mapping.
- **L13 — Control-write dedup is a linear search** (live_input.cpp:684-688), ≤ 256 compares per mapped message. Per-slot
  block stamps.
- **L14 — A new engine leaves stale MTS output tables "used"** (mts_tables.cpp:224) after a rate change when the new
  image lists fewer tables. Initialise `state_[k].used` from `out_->used(k)`.
- **L15 — `MtsEspMaster` thread setup not checked** (mts_esp.cpp:138, 173-177, 235): null event / timer handles make
  `run()` spin and `disable()` hang on join. Check handles, treat WAIT_FAILED as stop; and it wakes 1000 ×/s while on
  even with nothing changed — signal on publish or poll every 2 – 5 ms.
- **L16 — The seqlock reader spins without `_mm_pause`** (mts_tables.cpp:186).
- **L17 — The capture ring holds ~4 s of MPE history** (live_input.h `kCapturePoints` 65536, 1.5 MB per MIDI track):
  Capture MIDI of an older phrase loses its curves silently. Thin points per block, or size / report it.
- **L18 — Paste into a MIDI clip probes only the target's curves / groups** (clip_mode.cpp:122): a pasted member whose
  anchor has a curve or warp gets its key from the plain start pitch.
- **L19 — Unmapped .kbm keys**: Up/Down / Shift-drag can land notes on unmapped keys (silent, the uniform roll hides
  it); Midi → Hz turns such a silent note into its frozen 12-TET pitch (input_map.cpp:147). Mark unmapped rows in the
  keyed roll.
- **L20 — Duplicated work per resolve** (pitch_resolve.cpp `keyMapFor`): `buildInputPitchMap` repeats `findTrack`,
  `effectiveTuningRef` and `buildTuning` for a tuning already built, then 128 resolves, per MIDI clip per
  `resolveClipPitches` (arrangement model, every lowering, export, MOS wheel). Not RT; an overload taking the built
  Tuning.
- **L21 — Internal instruments play a MIDI copy differently under tuning signals and JI warps** (pitch_resolve.cpp:149-152,
  :180: a Key note takes the map's follow; `findWarped` skipped for MIDI clips). By design but not stated: narrow the
  D1 claim to "identity round trip and the plugin stream at note-on" or document the limit.
- **L22 — UI (goldens):** (a) browser Plugins rows put the VST3 / CLAP badges under the "BPM" / "Rate" headers and in a
  per-row order (default first: `CLAP VST3` / `VST3 CLAP`), and the Dur / BPM / Rate filter chips stay active in the
  Plugins category — a fixed badge order with the default highlighted, and hide the sample columns / chips there;
  (b) plugin panel: "Pitch out" is a ~7 px label + menu floating at the top right of the knob column while the knobs
  stack in a narrow column, leaving most of the 210 px frame empty — lay the menu out as a row of the panel like other
  settings; the title "+" next to the preset slot reads like "add device"; (c) MIDI prefs → MTS-ESP: a button labelled
  "On" above a status line "Off" — make it a toggle in the Track-button style (lit = on) with the status beside it;
  (d) keyed roll: the detune tick is 1 – 2 px and hard to see at 100 % (pianoroll-midi: notes on 2.1 / 2.2); unmapped
  keys are not marked.
- **L23 — UI coverage:** no golden for MIDI Map mode, the device-title "ED" / "WIN" button (the plugin-panel scene has no
  `pluginEditors`, so it is not drawn) or a node editor face; "ED" is a cryptic two-letter label (an editor glyph, as
  the node's pop-out button has, would match). `EditorFace::paintLive` calls `setPlacement` from paint
  (editor_face.cpp:80): a side effect in paint.
- **L24 — Docs drift:** ARCHITECTURE "Plugin hosting" ends with "Not yet: the browser / panel polish (VP.7)" (line 1193,
  done); the Pitch out list (line 1105) names 1 – 3 and adds MTS-ESP later; nothing says `kParamsChanged` /
  `request_process` are ignored or that offline pools are not pumped; "AudioThreadScope answers is_audio_thread" should
  say "inside `process` (and `stop_processing`)"; VP.md D2 says the MPE allocator takes the "least-recently-released"
  channel, mpe.h is round-robin.

## Checked and sound
- **Slot handshake** (plugin_slot.cpp:120-164): `busy_.exchange` then `suspended_` load vs `suspended_` store then `busy_`
  wait, all seq_cst — after `suspend()` returns no call is inside and none starts; `restart` / `shutdown` / destruction
  all suspend first. Crossfade: the NEW image calls first with `pluginCache`, the old one gets the copy
  (project_program.cpp:2041, :2063; program_host.cpp:274) — one process call per block within a unit.
- **RT exception scope**: `PluginCallGuard` (call_guard.h) = `RtTrapSuspend` + MXCSR save / restore around exactly
  `processor->process` / `start_processing + process` (vst3_instance.cpp:606-610, clap_instance.cpp:578-583); our event
  list / param queue callbacks open `RtScope` (clap_instance.cpp inSize / inGet / outPush); everything before and after
  (event translation, buffers, PitchOut) runs trapped. VP.3's test showed 0 allocations on our side over 1000 blocks.
- **pluginKernel** (image_host.cpp): fixed records built off-thread (`pluginInfos_` reserved, ids decoded from const
  pairs, splat buffers preallocated), per block: ≤ 4 silence scans + changed params; `validate` refuses the op per
  voice and in loops.
- **PitchOut**: fixed tables (256 notes, free list, dense held / moving lists), no allocation, static notes cost nothing
  per block, event-table reserves for notes / offs; `nearestTableKey` 128 compares per MtsEsp note-on only.
- **Thread affinity** (every call site traced): VST3 factory / initialize / connect / setupProcessing / activateBus /
  setActive / setProcessing / setState / getState / createView / attached / removed / onSize / content scale and CLAP
  entry / create / init / activate / deactivate / destroy / state / gui / params.flush (inactive) / timers all on the
  main thread (offline pools via `MainThreadCalls`, whose waiters drain the queue: no deadlock); `process` /
  `start_processing` on audio / render workers; component handler / host callbacks from any thread go to atomics or the
  MPSC edit queue. OLE STA per loading thread (VP.6b). Editors close before instances (`setBeforeShutdown`); images keep
  slot pointers into the graveyard, so a fading image never reaches a freed instance. Device restart closes the output
  first (audio_manager.cpp:230).
- **MtsOutput seqlock**: writer odd → release fence → relaxed atomic data → release even; reader acquire → copy →
  acquire fence → re-check; every field `std::atomic` (no torn double); written only in the serial preamble, read by
  units after it (contract item 3); the master never calls LIBMTS on the audio thread, joins before deregistering,
  unloads after.
- **Live input**: untrusted MIDI bounded (source / channel / 7-bit masks, MCM member count clamped, zones cannot overlap,
  RPN state machine), loops bounded, no allocation; route / mapping images by pointer + epoch, freed on the UI thread
  after the audio thread saw a newer epoch (no ABA); control writes applied in the preamble right after
  `LiveInput::process` (contract item 3).
- **Sizes**: PitchId 24 B, document Note 64 B, Sounding 64 B, NoteEvent 60 B — all static_asserted; every
  `switch (PitchKind)` has a Key case; `SetClipMode` is atomic and one undo step; consolidating mixed modes refused;
  the sequence cache keys MIDI clips on NoteInput.
- **CPU**: slot overhead ≤ 0.36 µs / instance (bench/RESULTS.md, VP.4, ship); PitchOut 64 static notes ~10 ns / block, 16
  moving ~1.9 µs / 256 frames; MtsTables unchanged ~17 ns; nothing per sample was found that should be per block.
- **Honesty**: every PROGRESS entry lists its "NOT done" items (Ctrl+K, mappings as modulation, roll not drawing
  pressure / timbre, MIDI export of expression, freeze key without plugin state, OpenGL editors → Window); no TODO /
  stub / placeholder in the VP code; the changed test assertions are FD.11's renames and re-justified tolerances, VP.4's
  two atom rules (optional variadic, `plugin` a side-effect atom with outputs) and VP.11's pitch-out mode count 4 → 5 —
  each explained. Overclaims: "interchange cleanly" (M6) and "lossless" (H3) as above; VP.11 not tried with a real
  LIBMTS / client and VP.7 not tried in the running app (both stated).

## -Full (this worktree, dcbd1858)
`./scripts/build.ps1 -Full` (check preset, default + slow, CMAKE_BUILD_PARALLEL_LEVEL=6, CTEST_PARALLEL_LEVEL=4): **94 / 94 passed**, 0 failures, 1062 s; no re-runs needed. (A release `pqdaw` was built and run before it, closed before the suite.)

## Fix list (VP.13)
1. **Plugin state keyed by identity** (H1): `stateCache_` / `seedStates` / the VP.7 seed carry `format:uid`; foreign
   blobs never reach `loadState`; undo / redo of A ↔ B keep each one's state; hot-swap to a plugin row builds the
   PluginRef (L9). Test with pq_test_synth ↔ pq_test_fx.
2. **Overdub / Capture into a MIDI clip** (H2): `notesForClip` on the added notes; test.
3. **`pruneJi` in MIDI clips** (H3) and **consolidate anchors of `original`** (M9); test split / consolidate round trips.
4. **Latency-change restart loop** (M1): drain flags raised by activate, restart only on a real change, once per pump;
   a test-plugin mode that announces latency in every activate.
5. **CLAP tuning-expression detection** (M2): default MPE unless the scan child verified a tuning expression; cache
   the verdict.
6. **VST3 controller sync** (M3): Output edits → `setParamNormalized`; host-side value changes of exposed params → the
   controller at UI rate.
7. **Param rescans / value changes** (M4) and **`request_process` / flush wake-up** (M5).
8. **Interchange oracle widened** (M6) + **MPE export key** (M7) + **Raw key choice on Hz → Midi** (M8) + document L21.
9. **Live MPE expression coalescing** (M10), **record-ring headroom for On / Off** (M11), capture ring (L17).
10. **MTS-ESP**: table compute per distinct degree / decimated (M12), offline renders' tables + pumping offline pools
    (M13), stale tables on a new engine (L14), master thread checks / wake rate (L15), `_mm_pause` (L16).
11. **Host-protocol hygiene**: deferred `stop_processing` (L1), suspend around live `loadState` (L2), atomics for the
    waker / counters / slots (L3), remove CLAP lazy `buildParamTable` (L4), reload / IoChanged re-describe (L5),
    graveyard release (L6), moved-plugin fade (L7), null guard (L8), disabled "Tuning" item (L10).
12. **Control mappings**: newest-value feedback (L11), per-mapping state (L12), stamp dedup (L13).
13. **UI pass** (L22, L23): browser plugin badges / columns / chips, plugin panel Pitch-out row, MTS-ESP toggle, detune
    tick + unmapped rows in the keyed roll, goldens for MIDI Map mode / the ED button / a node editor face, an editor
    glyph for "ED"; paint without side effects.
14. **Docs** (L24): ARCHITECTURE "Plugin hosting" (stale "Not yet", Pitch out list, ignored requests, offline pumping,
    is_audio_thread wording), VP.md D2 allocator wording; L18 – L20 as small follow-ups.
