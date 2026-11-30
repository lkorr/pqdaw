# SW.A: UI / user-experience audit (2026-11-30)

Scope: every user-facing surface (arrangement, patch view incl. FD.11/FD.12 lane tabs / All / Spread, circuit editor,
piano roll, mixer, device panels and faces, browser, tuning menus, clip popups, menus, hotkeys, undo). Base: origin/main
a88315a5, branch task/SW.A-ui-audit. Audit only: no product code changed.

## How it was checked

- **Idle cost, live:** `pqdaw --scene <s> [--project <fixture>] --idle-check 3` (release build, own settings dir,
  `PQ_NO_MIDI=1 PQ_NO_PLUGIN_SCAN=1`) over 56 view scenes. Raw table: `docs/reviews/SW-A/idle.txt`.
- **Root causes, live:** a temporary env-gated trace in `UiTree::requestFrame / damageWidget / update` (timers) and
  `ProjectLink::live`, printing the widget path of every frame request, damage and timer. Not committed.
- **Interaction cost:** the views perf suite (`pq_tests_views -ts=perf -s`) plus two temporary measurement cases
  (not committed): mixer volume events with the audio clip view shown, and a track rename in the 64-track patch view.
  Numbers say which preset they come from: `check` is /O2 with asserts, `release` has asserts off.
- **Tests:** default tier of `pq_tests_ui` and `pq_tests_views` (check preset): all pass (2/2 executables). No flakes
  seen.
- **Code reading:** three read-only passes (arrangement/roll/clip/recording; patch view/circuit/device chain/mixer;
  panels/faces/browser/menus/text input). Every claim from them was re-checked against the code before it went in here.
  Five were dropped or downgraded after checking (see the end).
- **Live UI driving:** `PQ_BUGREPORT_SCRIPT` (click / dclick / key / F12 / submit) on a pqdaw started from this
  worktree, with screenshots taken by F12. The user's own pqdaw window was never touched.

Severity: crash > bug > perf > ux > polish. Entries are sorted by value: severity × how often a user hits it.
"core-structure: no" means the fix changes no data model, no hierarchy and not what a container is. That holds for every
entry except SW-A-25, which needs a product decision.

---

### SW-A-01 · perf · Arrangement / mixer strips · every audio track makes the idle app redraw at the display rate, forever
- **Repro:** open any project with an audio track and leave it idle. The arrangement shows the track header's mixer
  strip, with its line-2 input section.
- **Evidence (measured, release):** `--idle-check 3` on `tests/views/fixtures/audio` draws 300 frames in 3 s, i.e. the full
  100 Hz refresh. The UI thread spends 91–185 ms per 3 s, which is 3–6 % of a core, plus the GPU's present work. The idle target is
  0 frames. Every scene on that fixture fails the same way: shell, arrangement-audio, -warp, -takes, clip-view-audio,
  audio-clip-warp-markers, clip-menu-beats, browser-panel and browser-plugins. Bisecting the fixture: an audio track with no clips and no
  samples is enough. A MIDI-only copy draws 0 frames. With the trace, every frame shows the same single damage:
  `…/arrangement/tracks//track[0]/mixer/strip/audio-channel`.
- **Cause:** `src/views/src/mixer/strip.cpp:696-697` (and again in the vertical layout at `:736-737`).
  `name(audioChannel_, …)` goes through `at()` (`:672`), which calls `setVisible(true)` when the cell fits. The next line
  then calls `setVisible(false)` because no channel chooser is shown. `Widget::setVisible` (`src/ui/src/widget.cpp:180-190`)
  damages and calls `invalidateLayout()`, so the next frame lays out again and repeats. The default Audio From
  (no channel) is exactly the hidden case, so every audio track hits it.
- **Fix:** call `name(audioChannel_, …)` only when `audioChannelShown_`. Otherwise hide it once
  (`if (audioChannel_->visible()) audioChannel_->setVisible(false)`). Do the same at `:736`. Add a views test that
  counts damage over two idle `step()`s with an audio track header shown. Also point `pqdaw_idle_shell`
  (tests/CMakeLists.txt:339) at a fixture with an audio track: today it uses `empty`, which is why this passed CI.
- **Size:** S · **core-structure:** no

### SW-A-02 · bug · Text input (all views) · a focused text field passes Ctrl+Z, Ctrl+D, Up/Down and other chords to the view behind it
- **Repro:** start a device rename in the Device view (double-click the title) and press Ctrl+D: the device is
  duplicated. Up/Down moves the chain selection. Ctrl+Z undoes the last document edit while the field stays open. The same
  happens in the browser search field, a track rename (Ctrl+R) and a panel number being typed.
- **Evidence:** `TextBuffer::handleKey` returns false for Up/Down, Ctrl+Z/Y/D and anything with Shift+Ctrl
  (`src/ui/src/text_edit.cpp:192`: `if (!ctrl || shift) return false;`). `UiTree::dispatchKey` then runs the field's
  ancestors, the key scopes and the global bindings (`src/ui/src/ui_tree.cpp:697-713`). Only printable keys are
  swallowed (`:698`). The keymap binds `devices` Ctrl+D / Up / Down (`assets/keymaps/ableton.json:107,120-121`), the arrangement's
  and roll's Up/Down / Ctrl+D (`:45-46,67,81,85,93`), and global Ctrl+Z. The code itself notes "a text field's own Ctrl+Z handling (none yet)"
  (`src/views/src/view_context.cpp:1710`). `NumberField` editing does the same (`src/ui/src/controls.cpp:627-629`).
  `ValueControl` type-in holds every key (`:489`), so the two already behave differently.
- **Fix:** while a text-entry widget has focus, `dispatchKey` returns `TextSwallowed` for any chord the field
  didn't take. Keep a short pass-through list: Esc, Enter, Tab, F-keys, Ctrl+S, Space only if wanted. Optionally add a
  field-local undo. Add a real-dispatch test: rename + Ctrl+Z / Ctrl+D / Down changes nothing in the document.
- **Size:** S · **core-structure:** no

### SW-A-03 · bug · Knobs / faders / radial menu (wheel) · Ctrl+Z right after a wheel does nothing; a drag within 0.4 s joins the wheel's undo step
- **Repro:** wheel a knob, then press Ctrl+Z within 0.4 s: nothing happens and no status appears. Or wheel the clip
  popup's gain, then drag a fade handle within 0.4 s: Ctrl+Z then undoes both together, labelled with the wheel's name.
- **Evidence:** a wheel run holds a store gesture for `kWheelGestureSeconds = 0.4`
  (`src/ui/include/pq/ui/controls.h:253`, timer `src/ui/src/controls.cpp:444`; `src/ui/src/radial_menu.cpp:36,1490`).
  `edit.undo` is disabled while any gesture runs (`src/views/src/view_context.cpp:1712`), so the chord falls through
  silently. `DocumentStore::beginGesture` refuses a second gesture (`src/document/src/store.cpp:132`), and the callers
  ignore the error (`(void)ctx_.store().beginGesture(...)`: `arrangement/editing.cpp:940`,
  `audio_clip/clip_menu.cpp:40`, `audio_clip_view.cpp:1277,1745`). Every dispatch inside the open gesture then merges into it
  (`store.cpp:83-87`).
- **Fix:** a store-level "commit a pending wheel gesture" that Ctrl+Z and every `beginGesture` call first, which also
  commits the wheel step early. Callers report a refused `beginGesture`.
- **Size:** M · **core-structure:** no

### SW-A-04 · perf · Project patch view · a rename / colour / panel stretch re-lowers the whole project on the UI thread
- **Repro:** with the patch view shown in a 64-track project, rename a track, change its colour, or drag a group panel's edge
  (stretch).
- **Evidence (measured):** a temporary case on `buildWideProject(64)` with the view shown, dispatching `RenameTrack` + one
  frame. Release: wall time median 108 ms, view rebuild 52 ms, of which lowering 26.6 ms (check preset: 104 / 52 / 26.6;
  `docs/reviews/SW-A/measure.txt`). That is about 6 dropped frames at 60 Hz per rename. The perf suite's structural edit
  (device on/off) costs the same: model + scene 25.4 ms plus lowering 26.5 ms. Cause: `view.cpp:842` rebuilds on `kChangeMeta`, and `:581`
  `needLower = … (built_ != snap && !tapOnly_)` lowers again (`doc::lower` at `:588`). The playback link lowers on its
  own worker (`project_link.cpp:1720`), so only the patch view pays this on the UI thread. A stretch drag is a meta edit
  per pointer move (`group_panel_face.cpp:994` → `setGroupPanel`), so each move pays the lowering.
- **Fix:** a meta-only ChangeSet keeps `lowered_` (as `tapOnly_` does) and only re-lays out the touched band or panel.
  Longer term, structural edits in the view take the link's lowering (PF.2 already does this when hidden) or lower
  off-thread and show the old graph for one debounce.
- **Size:** S (meta) / M (structural) · **core-structure:** no

### SW-A-05 · bug · Patch view lane tabs (FD.10–FD.12) · a lane tab outlives its lane: knob edits then go to a lane nothing plays
- **Repro:** on a 16-lane module, click lane 12's tab. Set the cable to N 8 with the chip, or remove the lane cable. Drag
  a knob of the module: it moves, writes `value__l11`, no tab is lit, and nothing changes in the sound.
- **Evidence:** `ViewContext` drops `laneTab_` only when the module itself disappears
  (`src/views/src/view_context.cpp:261-263`). `DocTarget` takes `lane_ = t->lane` with no check against the module's N
  (`src/views/src/panel/doc_target.cpp:665`). `setLaneParam` only refuses `lane >= kMaxLaneTabs`
  (`src/document/src/edit_lanes.cpp:213`), not lanes past the module's own count.
- **Fix:** in the same store handler, reset `laneTab_` / `spreadTool_` when `laneOwner(module).lanes <= lane`. Make
  `setLaneParam` refuse `lane >= laneOwner(block).lanes`. Add a test: tab 12, N → 8, knob drag → All edited, or refused
  with a status message.
- **Size:** S · **core-structure:** no

### SW-A-06 · bug · Patch view lane tabs / Spread column · they take presses meant for blocks and ports drawn over or under them
- **Repro:** place a block just above a 16-lane module, whose tab strip is two rows of about 22 px each. Press the visible lower part
  of that block: a lane tab is selected instead. Or press an orbiting input port, or the previous block's output, under the 23 px
  Spread column at the module's left: a spread button fires. The cursor shows the block's cursor in both cases.
- **Evidence:** `canvas.cpp:1257-1258` runs `laneTabPointer` / `spreadColumnPointer` before nodes, pins and faces, but
  the tabs are painted in the underlay, under the blocks (`canvas.cpp:389`). Block push bodies
  (`node_menu_edits.cpp:405`) don't reserve the tab or column extents, and `pressCursor` (`canvas.cpp:2100`) doesn't know
  either hit area.
- **Fix:** hit-test the tabs and the column after blocks and pins (matching paint order), or reserve their extents in
  `collectBodies`. Show the column only for the selected or hovered module.
- **Size:** M · **core-structure:** no

### SW-A-07 · bug · Group panel / free rack (embedded patch canvas) · lane tabs and Spread column are drawn but don't react
- **Repro:** open a group panel holding a module on a lane cable. Its tabs and spread buttons are drawn, but a click falls
  through to whatever is under them.
- **Evidence:** both pointer handlers return false when `v.embedded()` (`canvas.cpp:939`, `:1084`). The paint calls
  (`:389`, `:520`) have no such check.
- **Fix:** either allow the presses when embedded, or don't paint them there.
- **Size:** S · **core-structure:** no

### SW-A-08 · bug · Circuit editor · Esc doesn't cancel a wire or node drag, and can close the editor mid-drag
- **Repro:** drag a wire from a pin, press Esc, release on a pin: the wire connects. Drag nodes and press Esc: the
  selection clears but the drag goes on. With nothing selected and nothing unsaved, Esc closes the editor during the drag.
- **Evidence:** `EditCanvas` (`src/views/include/pq/views/circuit/circuit_editor.h:66-117`) overrides neither `onKey`
  nor `onInteractionCancelled`. `UiTree` sends Esc to the captured widget first (`ui_tree.cpp:686`), but the base
  `CircuitCanvas::onKey` only clears a selection (`circuit_canvas.cpp:3381-3384`), so Esc falls through to
  `CircuitEditor::onKey` → the popover.
- **Fix:** `EditCanvas::onKey` resets `drag_`, calls `clearNodeDrag()` and consumes Esc while a drag runs. Add a
  real-dispatch test.
- **Size:** S · **core-structure:** no

### SW-A-09 · crash · Arrangement ruler · Ctrl+Z during a locator drag indexes past the locator list
- **Repro:** add a locator, press on it and start dragging, press Ctrl+Z (removing that locator) with the button still
  down, then move or release.
- **Evidence:** `src/views/src/arrangement/ruler.cpp:456` (`(*p.locators)[grab_.locator].tick`), `:490`, `:503` read the
  saved index against the current snapshot without a bounds check. `ArrangementView::onDocument`
  (`arrangement_view.cpp:412-468`) never cancels a ruler drag, and undo isn't disabled because the ruler drag isn't a store
  gesture.
- **Fix:** cancel the ruler drag in `onDocument` when locators or the loop changed, or re-find the locator by id at each
  use.
- **Size:** S · **core-structure:** no

### SW-A-10 · crash · Patch view ↔ arrangement morph · a document change during the 0.36 s morph paints with stale node indices
- **Repro:** toggle the patch view and press Ctrl+Z (removing a block) within 0.36 s, or have a recording commit land during the
  toggle.
- **Evidence:** the morph paint reads `patch_.nodes[g.node]` (`src/views/src/project_patch/view.cpp:519-520`),
  `patch_.bands[c.band]` (`:532`) and `morph_.nodes[band.source]` (`:536`) with indices captured before the morph. `onDocument`
  → `rebuild()` (`:869`) replaces `patch_` while `morph_` still holds them, and only `c.band` is range-checked, against
  `morph_`.
- **Fix:** `finishMorph()` (or capture again) when a rebuild happens during a morph, or bounds-check all three.
- **Size:** S · **core-structure:** no

### SW-A-11 · ux · Arrangement / roll / sample display · the plain wheel does a different thing on each time ruler
- **Evidence:** the arrangement ruler scrolls on the plain wheel and zooms with Ctrl (`arrangement/ruler.cpp:507-512`). The roll
  ruler zooms on the plain wheel (`piano_roll/roll_input.cpp:1071-1072`). The sample display zooms on the plain wheel and scrolls with Shift
  (`audio_clip/audio_clip_view.cpp:1237-1250`). The arrangement ruler sits right above the clip view's ruler, so wheeling
  down the screen flips the behaviour.
- **Fix:** one rule for all time rulers (suggested: plain wheel zooms about the pointer on rulers, Ctrl+wheel zooms
  on content).
- **Size:** S · **core-structure:** no

### SW-A-12 · ux · Arrangement / roll / automation / sample display · no temporary snap bypass; the sample display's Shift snaps to a hard-coded 1/16
- **Evidence:** clip moves and resizes (`arrangement/editing.cpp:1032`), note moves (`piano_roll/roll_input.cpp:204,230`) and
  automation drags (`arrangement/automation_edit.cpp:888`) only check `snapping()`. The sample display uses Shift = free
  and otherwise `kPpq / 4`, ignoring the user's grid (`audio_clip_view.cpp:1280-1281`).
- **Fix:** one held modifier that bypasses snapping in every time view, and the sample display uses `ctx.grid()`.
- **Size:** M · **core-structure:** no

### SW-A-13 · ux · Piano roll · row zoom is 1 px per wheel notch, does nothing on precision touchpads, and drifts
- **Evidence:** `piano_roll/roll_input.cpp:533` (also `:862`, `:928`): `setRowHeight(rowPx + lround(dy))`, over a 3–160 px
  range (`roll_state.cpp:39-41`), which takes about 157 notches end to end. A fractional `dy` rounds to 0, and the overload
  used has no anchor, so the pitch under the pointer moves.
- **Fix:** multiplicative steps (`rowPx * 1.15^dy`), fractional deltas accumulated (as `audio_clip_view.cpp:1482` does),
  and the anchored overload.
- **Size:** S · **core-structure:** no

### SW-A-14 · ux · Panels / faces · double-click means "reset" on most controls, but types, zooms or deletes on others
- **Evidence:** knobs, faders and panel value elements reset (`panel/elements.cpp:592,782`; `ui/controls.cpp:776,854`;
  `panel/rich_elements.cpp:761`). The panel Number element starts typing (`elements.cpp:919`), after its first click has
  already started a drag (`:924`). The sampler waveform zooms out (`meta/sampler_face.cpp:961`), and a double-click on a slice
  deletes it (`:1101`), which is destructive and unlike anywhere else.
- **Fix:** double-click = default everywhere. Typing goes on Enter or Ctrl+click. Slice delete goes on Delete or the context menu.
- **Size:** S · **core-structure:** no

### SW-A-15 · bug · Text fields · Shift+Backspace / Shift+Delete delete nothing
- **Repro:** type in the browser search with Shift still held and press Backspace: nothing is deleted, and the key reaches the
  scopes (SW-A-02).
- **Evidence:** `src/ui/src/text_edit.cpp:180-189` (`if (shift) return false;`).
- **Fix:** treat them as plain Backspace / Delete. **Size:** S · **core-structure:** no

### SW-A-16 · bug · Forms (preferences, number fields) · Shift+Tab never moves focus backwards
- **Evidence:** `Shift+Tab` is a global binding to `view.toggleClipDevice` with no enabled predicate
  (`assets/keymaps/ableton.json:17`, `view_context.cpp:1718`). Global bindings run before focus traversal
  (`ui_tree.cpp:711-716`), and the fields' Tab handlers return false "so traversal continues"
  (`controls.cpp:480,620`). The result: the detail view flips and focus stays put.
- **Fix:** run Tab / Shift+Tab traversal before global bindings while a form or text widget has focus, or disable
  the action then. **Size:** S · **core-structure:** no

### SW-A-17 · bug · Arpeggiator panel · the last step stays lit after Stop, and the panel's readout timer keeps running (unmeasured)
- **Evidence:** `ticking()` is `open() && status && (playing_ || lit_ >= 0)` (`panel/arp_elements.cpp:665`), and
  `lit_ = st.lane[l]` (`:1005`). The engine writes lane positions per step (`engine/src/arp.cpp:1498` → `writeStep`,
  `core/include/pq/core/note_stage_status.h:64`) and never writes −1 on stop. `PanelHost` re-arms
  `requestReadoutTimer()` every tick while `ticking()` (`panel/group_panel_face.cpp:1138-1140`). That is a 30 Hz wake with
  the transport stopped, and a stale "playing" outline (`arp_elements.cpp:472`).
- **Fix:** gate `lit_` on `playing_ || held_ > 0`, as the note and pulse elements do (`:1513`, `:2152`), or have the arp write
  −1 lanes on stop. **Size:** S · **core-structure:** no

### SW-A-18 · bug · Browser · rename acts on a row index that a re-sort can move, and doesn't sanitise the name
- **Repro:** start a rename while a search result or an index rescan lands. Enter then renames whichever file is now at that
  row. The field is also placed over the new row.
- **Evidence:** `browser/browser_parts.cpp:626` saves `renameRow_`, and `:666-677` resolves it at commit.
  `BrowserPanel::applyResult` rebuilds and re-sorts `rows_` without cancelling the rename (`browser_panel.cpp:406-414`).
  `beginRename` indexes `rows()[row]` without an upper bound (`:628`). The new name is joined raw
  (`src.parent_path() / text`, `:671`): `..\x.wav` moves the file, and `sub/x` fails. `user_library.cpp:60-80` already has a
  sanitiser.
- **Fix:** keep the entry path at begin, cancel or re-find it on `applyResult`, reject separators and reserved names with the
  existing sanitiser, and bounds-check. **Size:** S · **core-structure:** no

### SW-A-19 · perf · Device view · modulation rings cost O(wires × devices + targets²) per 30 Hz poll and per knob-drag step (unmeasured)
- **Evidence:** `DeviceChainView::refreshRings` (`device_chain/device_chain.cpp:2168-2258`) walks every wire of the
  project. Each one pays `frameFor` (a `findDevice` per group level, `:116-125`) and a linear dedupe over `ringTargets`. A
  second pass calls `findDevice` per Travel wire. It runs from `pollRings` at the readout rate while modulation is live
  (`:2396-2404`), and on every param-only edit whenever any non-main wire exists (`:1213-1215`), i.e. every knob-drag step.
- **Fix:** filter wires to the shown frames first (as PF.2 did for `wiring.cpp`), build an id → device index once per
  snapshot, dedupe with a map, and on a poll only refresh the sweeps. **Size:** M · **core-structure:** no

### SW-A-20 · perf · Heavy views (perf suite numbers) · three perf checks over budget in release
- **Evidence:** `pq_tests_views -ts=perf -s`, release preset (check preset numbers within 10 %), on a machine shared with
  another build (`docs/reviews/SW-A/measure.txt`).
  - S-drag step at 64 tracks: median 9.38 ms, max 11.0, against the 8.33 ms 120 Hz budget
    (`test_project_patch.cpp:3051`). The re-layout alone is 7.2 ms (39 rescales, 425 panels).
  - 64-track fitted full frame: 4.03 ms, against its own 2 ms check (`:2344`).
  - 16 wavetable faces: live layer 1.59 ms (budget 1.5, `test_meta_wavetable_face.cpp:854`).
  - Also notable, without a check: 32-band EQ first paint 84–191 ms (load-sensitive); the Reverb N 8 → 16 click takes
    19.9 ms to a settled view; the Stereo Spectrogram 3D view takes 6.6 ms per frame while the camera moves.
  - The Collect All 1 GiB check failed once on check (one 106 ms frame) but took a 2.5 ms max in release: a load stall,
    not counted.
  - These perf checks may already have failed on main under load. They are labelled `perf` and only run with `-Perf`.
- **Fix:** look at the S-drag re-layout (it re-lays out every panel per step: lay out only the scaled block's band).
  Re-measure the fitted frame and the faces on a quiet machine in OP.8 before acting.
- **Size:** M · **core-structure:** no

### SW-A-21 · bug · Arrangement · any non-mixer document change silently drops a clip move or resize in progress
- **Repro:** drag a clip while a MIDI-mapped knob, a recording commit or another view's edit changes the document: the
  drag is gone with no status message.
- **Evidence:** `arrangement/editing.cpp:456`: `if (drag_.kind == Move || Resize) drag_ = {};` for every change that isn't a
  track mixer param.
- **Fix:** drop the drag only when a dragged clip's track changed or rows changed shape. **Size:** S · **core-structure:** no

### SW-A-22 · polish · Arrangement · Esc on a range drag reverts the selection but leaves the start marker moved
- **Evidence:** `editing.cpp:789,832` call `placeStart(...)` on press, and `abortDrag` (`:1188`) restores only the selection.
- **Fix:** keep the marker from the press and restore it on abort. **Size:** S · **core-structure:** no

### SW-A-23 · polish · Arrangement · pressing Alt mid-drag turns a clip move into a copy only on the next pointer move
- **Evidence:** `editing.cpp:1036` reads Alt only in `dragTo`, and `LaneCanvas::modsChanged` (`lanes.cpp:537-542`) only
  updates hover. Releasing without moving moves the clip instead of copying it. The roll fixes copy at press time
  (`roll_input.cpp:98`), so the two views differ.
- **Fix:** re-run the drag on modifier change, and use one rule in both views. **Size:** S · **core-structure:** no

### SW-A-24 · ux · Patch view · Alt-drag panning on empty canvas drops the lane page
- **Evidence:** `canvas.cpp:1261-1263`: the "a press on empty canvas ends the lane tab" test has no Alt check, and Alt +
  left press is pan. **Fix:** add `!(e.mods & kAlt)`. **Size:** S · **core-structure:** no

### SW-A-25 · ux · Patch view · S-resize can't be undone, but a group panel's edge stretch can
- **Evidence:** block scale and lane height are view state (`project_patch/view.cpp:2512-2524`, outside undo per Q15). The
  DT.3 stretch is a store gesture (`canvas.cpp:1308`). Two resize gestures on one canvas behave differently under Ctrl+Z.
- **Fix:** a product decision (view state undoable, or the stretch made view state). Needs a Q. **Size:** M ·
  **core-structure:** yes (moves data between view state and the document)

### SW-A-26 · polish · Browser → track drop · dropping several devices takes one undo step per device
- **Evidence:** `file_drop.cpp:216` (comment: "one undo step each"). **Fix:** one store gesture, "Add Devices". **Size:**
  S · **core-structure:** no

### SW-A-27 · polish · Face type-ins (panel number, arp, tempo slider, sampler root) · Backspace splits UTF-8; no caret, arrows or paste
- **Evidence:** `text_.pop_back()` in `panel/elements.cpp:627,954`, `panel/arp_elements.cpp:607`,
  `panel/rich_elements.cpp:449`, `tempo_slider.cpp:455`, `meta/sampler_face.cpp:1273,1284`. The sampler root accepts
  the tuning's pitch names (`sampler_face.cpp:1250-1262`), so ♯/♭ are plausible input. `radial_menu.cpp:1564-1567`
  already backspaces UTF-8 correctly.
- **Fix:** back them all with `ui::TextBuffer`. **Size:** M · **core-structure:** no

### SW-A-28 · perf · Tunings / MOS circle · repaints every frame while a note is held (unmeasured)
- **Evidence:** `mos_wheel/mos_circle.cpp:1211-1219` marks dirty and requests a frame while `glowing`. `stepGlows`
  returns true for any held glow (`:1204`), at a constant `kGlowSustain` (`:1189`), so it redraws without change. A lost
  note-off keeps it going.
- **Fix:** request frames only while an envelope moves, and repaint on the hold → release edge. **Size:** S · **core-structure:**
  no

### SW-A-29 · perf · Arrangement while recording MIDI · the recording overlay is rebuilt from every recorded event each frame (unmeasured)
- **Evidence:** `app/src/project_link_record.cpp:608-683` walks every `LiveNoteRecord` since the pass began, per frame
  (`songEnd` moves every frame, so the early-out never fires). The view copies the notes vector
  (`arrangement_view.cpp:1212`), and `paintRecording` loops over all notes twice per row (`lanes.cpp:1003-1020`). The cost grows with
  take length × frame rate. A long MPE take is the worst case.
- **Fix:** an incremental overlay (records processed so far, the held-note map) and per-track note lists. **Size:** M ·
  **core-structure:** no

### SW-A-30 · perf · Arrangement · a clip-content edit re-lays out every row (unmeasured)
- **Evidence:** `arrangement_view.cpp:440-448`: a ChangeSet with `clips` is neither param-only nor meta-only, so
  `rebuildRows(false)` runs. That is O(tracks + lanes), headers re-synced, a layout pass and a full lane repaint (`:488-628`), on every frame
  of a roll live drag and every arrangement fade or gain drag move. The mixer path was given the cheap `rebindTrackNodes`
  for this reason (comment at `:421-424`: 93 µs at 256 tracks). Related: the fade / gain / sample-display drags dispatch on
  every pointer move (`editing.cpp:943-1011`, twice per move on a crossfade at `:996,1000`;
  `audio_clip_view.cpp:1295-1340`) instead of once per frame, as `roll_live` does.
- **Fix:** with only clip changes and unchanged row shape, rebind and damage the changed rows. Coalesce the drags to
  one dispatch per frame. **Size:** M · **core-structure:** no

### SW-A-31 · perf · Patch view · smaller per-rebuild and per-paint scans (unmeasured)
- **Evidence:**
  - The rebuild's lane loop runs `findDevice` + `moduleLaneOffsets` (which builds a whole-list `DeviceIndex`) per lane node
    (`project_patch/view.cpp:757-762`). An opened 16-lane Reverb makes every inner atom a lane node, each with its own
    tab strip and Spread column, which also clutters the view.
  - The z⁻¹ markers do a linear `modelEdge` scan per delayed edge on every paint (`canvas.cpp:667-671`).
  - Lane-aware knob paint redoes `laneSpread` / `laneOwner` (2 × `findDevice`) per paint (`panel/doc_target.cpp:475-492`).
- **Fix:** one id → device map per rebuild, cache per (snapshot, device), and clip-test before the scans. **Size:** S ·
  **core-structure:** no

### SW-A-32 · polish · Menus · a menu taller than the window is clipped and can't scroll; item rects are O(n²)
- **Evidence:** `Menu::contentExtent` sums every item, and `placeRect` clamps to the viewport without any scroll path
  (`src/ui/src/overlay.cpp:99-101,372-388`). `itemRect(i)` sums items 0..i, and both paint and `itemAt` (every pointer move) call it
  per item (`:391-405`). Today's longest menu (Edit in the arrangement) is 23 rows: about 500 px at 125 %
  (`docs/reviews/SW-A/edit-menu-125.png`, a 1280 × 640 window at `--scale 1.25`, fits). It is clipped only in windows
  shorter than about 530 px at that scale.
- **Fix:** cap the height at the viewport, add a wheel / arrow scroll offset, and precompute item offsets in `arrange`. **Size:** M ·
  **core-structure:** no

### SW-A-33 · polish · Sampler editor · the view is clamped inside paint
- **Evidence:** `meta/sampler_face.cpp:1295` calls `setView(...)` from `paintEditor`. A click between a scale change and the next
  paint hit-tests against the old view. **Fix:** clamp on scale change or in `prepare`. **Size:** S · **core-structure:** no

### SW-A-34 · polish · Arrangement selection · selecting k clips dedups in O(k²), and each document change re-finds every selected clip by linear search
- **Evidence:** `arrangement/editing.cpp:353` (`any_of` inside the loop) and `:462-463` (`findClip` per selected clip per
  non-param change, including every roll live frame). Only matters at thousands of selected clips. **Fix:** sort + unique
  (as `clipsMeeting` does) and resolve tracks once. **Size:** S · **core-structure:** no

### SW-A-35 · bug (unconfirmed) · App start · SIGSEGV before the first frame in 3 of 56 scripted launches under build load
- **Evidence:** `device-meta-stereo`, `device-meta-spectrogram` and `device-free-rack` exited with 139 with an empty stdout (before
  the first-frame line) while a test build ran alongside. Quiet re-runs: 0 of 16 (10 of the same scenes with
  `--idle-check`, 6 with `PQ_STARTUP_EXIT=1`). No minidump was written (no new file in `%LOCALAPPDATA%\CrashDumps`), so the
  crashing thread is unknown. It is probably the known NVIDIA driver-thread flake, but that was only listed for the test
  executables, not for the app's own start.
- **Fix:** enable WER LocalDumps for pqdaw.exe (or an in-process minidump writer) so the next one leaves a stack.
  **Size:** S · **core-structure:** no

### SW-A-36 · polish (tooling) · `--idle-check` · settle ignores readout timers, so any project with meters reports FAILED for 2 s of post-load meter polling
- **Evidence:** every `--project` scene without an audio track drew 0 frames but spent 5–10 ms UI-thread per 3 s, and
  was judged FAILED (target < 0.1 %). Tracing shows the cause: `MixerView`'s 30 Hz meter timer
  (`mixer/mixer_view.cpp:166-169`) runs for about 2–3 s after load (engine awake, `kSignalWakeSeconds = 2`) and then stops,
  but the settle loop (`app/src/shell_app.cpp:708-716`) counts only frames and SDL events. This is not an idle leak. It also
  hides real problems: `pqdaw_idle_shell` uses the `empty` fixture, so SW-A-01 never reached CI.
- **Fix:** settle until the tree has no pending timers due within 1 s (or wait out `kSignalWakeSeconds`), and add an
  idle test on a fixture with audio, MIDI and meters. Also: opening `tests/views/fixtures/audio` in the app writes
  `cache/waveforms/` into the source tree (untracked, not git-ignored).
- **Size:** S · **core-structure:** no

---

## Checked and fine (or dropped after checking)

- **Idle:** all patch-view, device-view, panel, analyser, tuning, MOS, mixer, browser-without-audio, menu and prefs
  scenes draw 0 frames idle (`docs/reviews/SW-A/idle.txt`). Analysers let go of their feeds when silent or hidden.
- **Mixer meter polling** stops about 2 s after the engine sleeps (traced: `asleep=1 lit=0` → the timer ends).
- **Audio clip view refresh per document event** (a read-only pass flagged it): measured with the view shown vs hidden over
  200 mixer volume events. Median dispatch + frame is 18–20 µs shown vs 15–18 µs hidden (check preset): negligible. Dropped
  as a perf finding.
- **"Arrangement ruler keeps dragging after losing capture"** (read-only pass): wrong. `Ruler` overrides
  `onCaptureLost() { cancelDrag(); }` (`arrangement/internal.h:959`). Dropped.
- **"Edit menu has ~36 entries, clipped on a 1080p laptop at 150 %"** (read-only pass): wrong. The entries are per
  scope, at most 23 rows (see SW-A-32). Downgraded to polish.
- **Keymap:** no duplicate (scope, chord) pairs among the 118 bindings.
- **Mixer drags:** gestures with Esc cancel (`ValueControl::cancelGesture`). One step per drag is tested.
- **Tests:** `pq_tests_ui` and `pq_tests_views` default tier pass (check preset, after the release build). Perf-suite
  failures are listed in SW-A-20.

## Not covered

- Plugin UIs and the VP.14 follow-ups that need real plugins (press-follow drags, Pigments / Swarm redraw, MiniMeters
  hang, the Poly Flanger dialog). They were run with `PQ_NO_PLUGIN_SCAN=1`. The VP.14 UI items not tied to a plugin
  ("device drop below the last track creates a track", "pressure / timbre lanes in the roll") are feature gaps, already
  listed there.
- GPU time per frame (only CPU and UI-thread numbers here). High-DPI and multi-monitor moves. Real MIDI or audio input during
  recording.
