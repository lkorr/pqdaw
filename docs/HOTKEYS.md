# pqdaw hotkeys

The default keymap is data: [`assets/keymaps/ableton.json`](../assets/keymaps/ableton.json) (format in `src/ui/include/pq/ui/keymap_file.h`). It copies Ableton Live 12's shortcuts (SPEC §6.1) onto pqdaw action ids. A binding is either `implemented` (its action must be registered when the keymap is applied, or loading fails) or `deferred:M<n>` (the chord is reserved for the milestone that implements it and does nothing until then). `tests/ui/test_controls.cpp` checks that every chord parses, that no chord is bound twice in one scope, that every implemented action resolves, and that every binding is listed below.

Scopes: `global` (always active, consulted last), `arrangement` (focus inside the arrangement view), `pianoroll` (focus inside the clip view's note editor), `devices` (focus inside the Device view, T4.1; shelved since SV.1, so no `devices` key does anything: the circuit view has its own copy, paste, delete …). A focused text field takes printable keys first (Q27), so `B` while renaming types a "b". Chords match the layout key (Q27). Windows key names; on macOS Ctrl would read Cmd.

The "Live 12 manual section" column names the subsection of the Live Reference Manual's *Live Keyboard Shortcuts* chapter that lists the shortcut. The subsection names follow that chapter's layout as of Live 11/12 and were written from memory: check them against the installed Live 12 manual (QUESTIONS.md, Q48).

| Action | Keys | Scope | Live 12 manual section | Status |
|---|---|---|---|---|
| `transport.playStop` | `Space` | global | Transport | implemented (T3.7) |
| `transport.continue` | `Shift+Space` | global | Transport | implemented (T3.7) |
| `transport.record` | `F9` | global | Transport | implemented (T6.6: the Record button: count-in (the metronome menu) then play from the start marker; a press while counting in cancels; capturing inputs is T6.7) |
| `transport.panic` | `Ctrl+Shift+Space` | global | — (pqdaw; Live has no binding) | implemented (T6.x-fix-rec, M6 review L16: all notes off on every instrument, held live notes released, every MIDI source's pitch bend and sustain reset) |
| `transport.captureMidi` | `Ctrl+Shift+C` | global | Transport | implemented (T6.9: Capture MIDI, also the control bar's button: what the armed / monitored MIDI tracks played without recording becomes a clip, one undo step; playing: at the song ticks it was played on; stopped: tempo inferred, looped at the insert marker's bar) |
| `edit.undo` | `Ctrl+Z` | global | Editing | implemented (T3.7) |
| `edit.redo` | `Ctrl+Shift+Z` | global | Editing | implemented (T3.7) |
| `edit.redo` | `Ctrl+Y` | global | Editing | implemented (T3.7) |
| `file.new` | `Ctrl+N` | global | Accessing Menus (File) | implemented (T3.7) |
| `file.open` | `Ctrl+O` | global | Accessing Menus (File) | implemented (T3.7) |
| `file.save` | `Ctrl+S` | global | Accessing Menus (File) | implemented (T3.7) |
| `file.saveAs` | `Ctrl+Shift+S` | global | Accessing Menus (File) | implemented (T3.7) |
| `file.closeTab` | `Ctrl+F4` | global | — (pqdaw) | implemented (TB.5: closes the project shown, asking about unsaved changes; the last one leaves a new untitled project) |
| `file.nextTab` | `Ctrl+Tab` | global | — (pqdaw) | implemented (TB.5: the next open project; works in a text field too; playback stops) |
| `file.previousTab` | `Ctrl+Shift+Tab` | global | — (pqdaw) | implemented (TB.5) |
| `file.collectAllAndSave` | — | global | Accessing Menus (File) | T5.8: File menu only (Live has no chord): copies every used sample from outside the project into `samples/imported/`, then saves |
| `file.relinkSamples` | — | global | — | T5.8: File menu (enabled while samples are missing): pick a folder, every missing sample found in it (by name; size and hash checked) is relinked |
| `file.exportAudio` | `Ctrl+Shift+R` | global | Accessing Menus (File) | implemented (EX.2: the Export Audio window; also File > Export Audio…) |
| `view.toggleClipDevice` | `Shift+Tab` | global | Showing and Hiding Views | shelved (SV.1, 2026-12-24: the key is free while the Device view is switched off, `pq/views/shelved.h`; T3.7) |
| `view.toggleClipWindow` | `Shift+E` | global | — (pqdaw) | implemented (HK.1: one hand; the menus show this one, `Ctrl+Alt+E` works too) |
| `view.toggleClipWindow` | `Ctrl+Alt+E` | global | — (pqdaw; ZW.6) | implemented (ZW.6: closes the clip editors' window, the sample window or the floating piano roll, and keeps it closed; again: opens it for the clip selected last. Open, it stays up whatever is selected or dragged; also View > Clip Editor Window, a double-click on a clip opens it. Disabled while both editors are Docked) |
| `view.toggleDetail` | `Shift+D` | global | — (pqdaw) | implemented (HK.1: one hand; the menus show this one, `Ctrl+Alt+L` works too) |
| `view.toggleDetail` | `Ctrl+Alt+L` | global | Showing and Hiding Views | implemented (T3.7) |
| `view.toggleBrowser` | `Shift+B` | global | — (pqdaw) | implemented (HK.1: one hand; the menus show this one, `Ctrl+Alt+B` works too) |
| `view.toggleBrowser` | `Ctrl+Alt+B` | global | Showing and Hiding Views | implemented (T5.10; also View > Browser) |
| `browser.search` | `Ctrl+F` | global | Browser | implemented (T5.10; shows the browser and puts the cursor in its search field) |
| `view.toggleMixer` | `Shift+X` | global | — (pqdaw) | shelved (SV.1, 2026-12-24: the key is free while the mixer view is switched off, `pq/views/shelved.h`; HK.1) |
| `view.toggleMixer` | `Ctrl+Alt+M` | global | Showing and Hiding Views | shelved (SV.1, as `Shift+X`; T3.10: the mixer view takes the track area while shown, Q89) |
| `view.togglePatch` | `Ctrl+W` | global | — (pqdaw; SPEC §15 2026-10-24) | implemented (T4.13; the project patch view takes the track area while shown, morphing from the arrangement and back; View > Circuit; CI.1: where it shows is View > Circuit Opens: In place / Floating / In track; In device is shelved with the Device view, SV.1) |
| `view.trackCircuit` | `Shift+C` | global | — (pqdaw) | implemented (HK.1: one hand; the menus show this one, `Ctrl+Alt+C` works too) |
| `view.trackCircuit` | `Ctrl+Alt+C` | global | — (pqdaw) | implemented (T5.x-circuit-chain; T5.x-one-circuit: the project patch view with the selected track's band opened; View > Track Circuit, the track header's menu) |
| `view.toggleVisualizer` | `Shift+V` | global | — (pqdaw) | implemented (HK.1: one hand; the menus show this one, `Ctrl+Alt+V` works too) |
| `view.toggleVisualizer` | `Ctrl+Alt+V` | global | — (pqdaw; VS.1) | implemented (VS.1; the Visualizer: every track's sound in its colour, printed along the song as it plays; again: closes it; View > Visualizer) |
| `view.toggleFollow` | `Ctrl+Shift+F` | global | Arrangement View Commands | implemented (T3.8; bug-roll-playhead: the context's switch (`ViewContext::follow`, default on, View > Follow shows it checked): the arrangement, the project patch view's lanes and the piano roll page when the playhead leaves them — the roll not while a gesture runs or after you scrolled away from the playhead) |
| `grid.narrow` | `Ctrl+1` | global | Arrangement View Commands; MIDI Note Editor | implemented (T3.11) |
| `grid.widen` | `Ctrl+2` | global | Arrangement View Commands; MIDI Note Editor | implemented (T3.11) |
| `grid.toggleTriplet` | `Ctrl+3` | global | Arrangement View Commands; MIDI Note Editor | implemented (T3.11) |
| `grid.toggleSnap` | `Ctrl+4` | global | Arrangement View Commands; MIDI Note Editor | implemented (T3.11) |
| `grid.toggleFixed` | `Ctrl+5` | global | Arrangement View Commands; MIDI Note Editor | implemented (T3.11) |
| `edit.toggleDrawMode` | `B` | global | Editing | implemented (T3.11) |
| `track.newMidi` | `Ctrl+Shift+T` | global | Commands for Tracks | implemented (T3.10; after the last selected track; Live 12's chord since T3.x-fix-look, user confirmed 2026-10-24: was Ctrl+T) |
| `track.newAudio` | `Ctrl+T` | global | Commands for Tracks | implemented (T5.3; after the last selected track, empty chain; also in the track context menu and Create menu) |
| `track.newReturn` | `Ctrl+Alt+T` | global | Commands for Tracks | implemented (T3.10) |
| `track.solo` | `S` | global | Commands for Tracks | implemented (BR22.A; tapped: solos the selected tracks, unsoloing the others; all of them soloed: unsolos them. From any view. It runs at the key's release, and not when S was held for a drag: `S` + drag resizes a block in the circuit. With the computer MIDI keyboard on, S plays its note) |
| `tuning.openMosWheel` | `Shift+W` | global | — (pqdaw) | implemented (HK.1: one hand; the menus show this one, `Ctrl+Shift+W` works too) |
| `tuning.openMosWheel` | `Ctrl+Shift+W` | global | — (pqdaw; Q15 provisional) | implemented (T3.14; the MOS wheel for the clip in the clip view, else the project's default tuning (TU.3: it edits the named tuning the clip resolves to); pressed again: closes it, keeping the change) |
| `view.toggleFullscreen` | `F11` | global | Showing and Hiding Views | implemented (FS.1: the window covers its display without a border, View > Full Screen; again to leave) |
| `view.fillWindow` | `Shift+F` | global | — (pqdaw) | implemented (NV.2: the floating window used last covers the app's window; again: where it was, as large as it was; View > Window as Large as the App, a double click on its title bar) |
| `view.toggleTunings` | `Shift+T` | global | — (pqdaw) | implemented (HK.1; the Tunings panel, View > Tunings) |
| `view.hotkeys` | `F1` | global | — (pqdaw) | implemented (HK.1: the hotkey sheet, every key as it is bound now; again: closes it; Help > Hotkeys) |
| `view.menuBar` | `F10` | global | Accessing Menus | implemented (SW.U1: opens File with its first item highlighted; in a menu Left / Right open the neighbouring menu, wrapping; Up / Down / Enter / Esc as in any menu) |
| `app.preferences` | `Ctrl+,` | global | Accessing Menus (Options → Preferences) | implemented (T3.18; the preferences window: Audio tab, and the Library tab (T5.x-library-prefs); pressed again: closes it) |
| `macro.toggle` | `Ctrl+CapsLock` | global | — (pqdaw; SPEC §6.2) | implemented (T8.1: macro mode, also the control bar's MACRO lamp; Caps Lock pressed with Ctrl / Alt / Super is a chord key, alone it is not) |
| `mapping.toggleMidiMap` | `Ctrl+M` | global | Key/MIDI Map Commands | VP.9 (implemented) |
| `mapping.cancel` | `Escape` | global | Key/MIDI Map Commands | MM.2 (implemented: cancels a pending MIDI Learn, else ends MIDI Map mode; otherwise Esc goes on as before) |
| `mapping.toggleKeyMap` | `Ctrl+K` | global | Key/MIDI Map Commands | M8 |
| `arrangement.zoomToSelection` | `Z` | arrangement | Arrangement View Commands | implemented (T3.8; the time selection, T3.9, else the whole arrangement) |
| `arrangement.zoomBack` | `X` | arrangement | Arrangement View Commands | implemented (T3.8) |
| `arrangement.zoomIn` | `=` | arrangement | Zooming, Display and Selection | implemented (T3.8; Live's `+`, unshifted) |
| `arrangement.zoomOut` | `-` | arrangement | Zooming, Display and Selection | implemented (T3.8) |
| `arrangement.markerLeft` | `Left` | arrangement | Arrangement View Commands | implemented (T3.x-fix-look; the insert marker one grid cell earlier, the selected tracks kept; T4.16b: with clips selected, not a range, the clips one grid cell earlier instead, one undo step) |
| `arrangement.markerRight` | `Right` | arrangement | Arrangement View Commands | implemented (T3.x-fix-look; one grid cell later; T4.16b: the selected clips likewise) |
| `arrangement.nudgeFineLeft` | `Alt+Left` | arrangement | Arrangement View Commands | implemented (T4.16b; the selected clips a 1/128 note earlier, off the grid; one undo step) |
| `arrangement.nudgeFineRight` | `Alt+Right` | arrangement | Arrangement View Commands | implemented (T4.16b; a 1/128 note later) |
| `arrangement.extendLeft` | `Shift+Left` | arrangement | Zooming, Display and Selection | implemented (T4.16b; the time selection's end one grid cell earlier, never before its start) |
| `arrangement.extendRight` | `Shift+Right` | arrangement | Zooming, Display and Selection | implemented (T4.16b; the end one grid cell later; from the insert marker it becomes a range over the selected tracks, selecting the clips it touches) |
| `arrangement.deselect` | `Escape` | arrangement | — (pqdaw; Live has no binding) | implemented (T4.16b; drops the clip, time and breakpoint selection, the tracks stay; a running drag is cancelled first by the view) |
| `arrangement.trackUp` | `Up` | arrangement | Commands for Tracks | implemented (T3.x-fix-look; selects the track above, scrolled into view. T4.17: with clips selected (not a range), moves them to the nearest track above that takes every one of them — MIDI clips onto MIDI tracks, audio clips onto audio tracks, groups skipped — same start, one undo step) |
| `arrangement.trackDown` | `Down` | arrangement | Commands for Tracks | implemented (T3.x-fix-look; selects the track below. T4.17: with clips selected, moves them down as Up does) |
| (T6.10) `Up` / `Down` with a comp selection | — | arrangement | Comping | the comp selection's range comped from the take above / below (before clips and the track selection; breakpoints still first); see "Take lanes and comping" below |
| `arrangement.markerHome` | `Home` | arrangement | Arrangement View Commands | implemented (T4.17: the insert marker to the arrangement's start, scrolled into view; the selected tracks stay) |
| `arrangement.markerEnd` | `End` | arrangement | Arrangement View Commands | implemented (T4.17: the insert marker to the end of the last clip) |
| `arrangement.pointsUpFine` | `Shift+Up` | arrangement | Automation (fine) | implemented (T4.17: the selected breakpoints' value up by a thousandth of the lane's range, one undo step) |
| `arrangement.pointsDownFine` | `Shift+Down` | arrangement | Automation (fine) | implemented (T4.17: down by a thousandth) |
| (T4.17) `Left` / `Right` / `Up` / `Down` with breakpoints selected | — | arrangement | Automation | the selected breakpoints one grid cell earlier / later (from the earliest), their value up / down by a hundredth of the lane's display range; one undo step each (breakpoints take the arrow keys before clips and the marker) |
| `track.group` | `Ctrl+G` | arrangement | Commands for Tracks | implemented (T3.10; any parents, nesting allowed) |
| `track.ungroup` | `Ctrl+Shift+G` | arrangement | Commands for Tracks | implemented (T3.10) |
| `arrangement.rename` | `Ctrl+R` | arrangement | Editing | implemented (T3.10; the selected track's title, Enter commits, Esc cancels) |
| `arrangement.toggleActive` | `0` | arrangement | Commands for Tracks | implemented (T3.9; Q15: deactivates / reactivates the selected clips, else toggles the selected tracks' activators = mute since T3.10, a Param. BR.E: with a time range only the part inside it — MIDI and audio clips crossing its edges are split there first; one undo step) |
| `arrangement.reverse` | `R` | arrangement | Arrangement View Commands (Reverse) | implemented (BR.E: each selected audio clip plays backwards, a reversed one forwards again; with a time range only the part inside it, split at its edges first; MIDI clips untouched; one undo step. Also in the clip menu and the audio clip view's Reverse button) |
| `arrangement.clipMenu` | `Ctrl+Space` | arrangement | (pqdaw) | implemented (SX.6: hides / shows the clip popup — every control of the clip panel around the clip — which opens by itself whenever the selection is exactly one audio clip; Esc also hides it until the selection changes, a second Esc then deselects) |
| `arrangement.transform` | `Ctrl+Q` | arrangement | (pqdaw) | implemented (TF.1: with MIDI clips selected, the note transform menu over all their notes; see `pianoroll.transform`) |
| `arrangement.transformRepeat` | `Ctrl+Shift+Q` | arrangement | (pqdaw) | implemented (TF.1: the last transform again on the selected MIDI clips, one undo step) |
| `arrangement.toggleAutomationMode` | `A` | arrangement | Commands for Breakpoint Envelopes | implemented (T3.15; the chosen parameter's envelope over every track's clips, Live's Automation Mode) |
| `arrangement.openGroove` | `G` | arrangement | (pqdaw) | implemented (GU3: groove mode: the lines on the rows and the window on the selected tracks x time range, nothing selected: the whole song; again: closes both. In the mode Ctrl+C / X / V and Delete work on grooves) |
| `arrangement.toggleGrooveMode` | — | arrangement | (pqdaw) | implemented (GU3: View > Keep Groove Lines Visible: the lines stay on the rows with the window closed) |
| `arrangement.selectAll` | `Ctrl+A` | arrangement | Editing | implemented (T3.9) |
| `arrangement.copy` | `Ctrl+C` | arrangement | Editing | implemented (T3.9; BR25.B: with track headers clicked: the tracks) |
| `arrangement.cut` | `Ctrl+X` | arrangement | Editing | implemented (T3.9; BR25.B: with track headers clicked: the tracks) |
| `arrangement.paste` | `Ctrl+V` | arrangement | Editing | implemented (T3.9; BR25.B: with track headers clicked: the tracks) |
| `arrangement.duplicate` | `Ctrl+D` | arrangement | Editing | implemented (T3.9; BR25.B: with track headers clicked: the tracks, right after the last of them, once per press; BR22.A: held, it goes on duplicating clips and ranges, as in the note editor and the devices) |
| `arrangement.delete` | `Delete` | arrangement | Editing | implemented (T3.9) |
| `arrangement.split` | `Ctrl+E` | arrangement | Arrangement View Commands | implemented (T3.9) |
| `arrangement.consolidate` | `Ctrl+J` | arrangement | Arrangement View Commands | implemented (T3.9) |
| `arrangement.loopSelection` | `Ctrl+L` | arrangement | Loop Brace and Start/End Markers | implemented (T3.9; BR17.C: a clicked clip's span counts as the selection; again on the same selection: loop off) |
| `arrangement.insertMidiClip` | `Ctrl+Shift+M` | arrangement | Arrangement View Commands | implemented (T3.9) |
| `arrangement.insertTime` | `Ctrl+I` | arrangement | Arrangement View Commands | implemented (T3.9) |
| `arrangement.duplicateTime` | `Ctrl+Shift+D` | arrangement | Arrangement View Commands | implemented (T3.9) |
| `arrangement.deleteTime` | `Ctrl+Shift+X` | arrangement | Arrangement View Commands | implemented (T3.9; BR25.B: the key of Live's Cut Time, which pqdaw does not have: the clipboard stays as it is) |
| `pianoroll.selectAll` | `Ctrl+A` | pianoroll | MIDI Note Editor | implemented (T3.11) |
| `pianoroll.copy` | `Ctrl+C` | pianoroll | Editing | implemented (T3.11) |
| `pianoroll.cut` | `Ctrl+X` | pianoroll | Editing | implemented (T3.11) |
| `pianoroll.paste` | `Ctrl+V` | pianoroll | Editing | implemented (T3.11) |
| `pianoroll.duplicate` | `Ctrl+D` | pianoroll | Editing | implemented (T3.11; BR17.B: by the time range a rubber band left, else the notes' span on the grid; the selection and the range move to the copy) |
| `pianoroll.loopSelection` | `Ctrl+L` | pianoroll | Loop Brace and Start/End Markers | implemented (BR17.C: the clip's loop brace = the time range, else the selected notes' span on the grid, loop on; again: loop off) |
| `pianoroll.delete` | `Delete` | pianoroll | Editing | implemented (T3.11) |
| `pianoroll.quantize` | `Ctrl+U` | pianoroll | MIDI Note Editor | implemented (T3.11) |
| `pianoroll.quantizeSettings` | `Ctrl+Shift+U` | pianoroll | MIDI Note Editor | M10 (quantize settings) |
| — (sample display, not a keymap action) | `Ctrl+U`, `Ctrl+Shift+U` with the focus on the waveform (a click in it) | audio clip view, sample window | Clip View Sample Editor | implemented (QZ.1: Quantize — the transient nearest to each line of the grid onto it, by warp markers, the highlighted part or the whole clip, an Off clip warped first; Quantize Settings — the lines (Grid, 1/4 … 1/32, 1/8T, 1/16T) and Amount, previewed live. Both in the waveform's right-click menu) |
| — (note editor, not a keymap action) | click the `?` button left of Fold / Scale (the right end of the clip box's title bar) | pianoroll | — (pqdaw; user 2026-11-14) | implemented (KB.help: the help panel over the roll — every control and command for notes, bends, pitch curves and vibrato, detune, harmonics, tuning and JI, grouped, gesture beside description; the keys shown are read from the loaded keymap ("unbound" when an action has none). KB.help2 (user 2026-11-15): a floating window over the main window that the roll keeps working under (clicks and keys outside it reach the roll; a click outside does not close it): drag its title to move it, an edge or corner to resize it; its place, size and section are kept for the session. A second click on `?` or its `×` closes it, `Esc` too while it has the focus (after a click in it); the wheel scrolls it, and with the focus `Up` / `Down`, `Page Up` / `Page Down`, `Home` / `End`; a click in its section list jumps. Text: `src/views/src/piano_roll/roll_help_content.cpp`) |
| `pianoroll.stepUp` | `Up` | pianoroll | MIDI Note Editor (microtonal: SPEC §6.1) | implemented (T3.11) |
| `pianoroll.nudgeLeft` | `Left` | pianoroll | MIDI Note Editor | implemented (T3.x-fix-look; the selected notes one grid cell earlier, one undo step) |
| `pianoroll.nudgeRight` | `Right` | pianoroll | MIDI Note Editor | implemented (T3.x-fix-look; one grid cell later) |
| `pianoroll.nudgeFineLeft` | `Alt+Left` | pianoroll | MIDI Note Editor | implemented (T4.16b; the selected notes a 1/128 note earlier, off the grid; one undo step) |
| `pianoroll.nudgeFineRight` | `Alt+Right` | pianoroll | MIDI Note Editor | implemented (T4.16b; a 1/128 note later) |
| `pianoroll.shorten` | `Shift+Left` | pianoroll | MIDI Note Editor | implemented (T4.16b; the selected notes' ends one grid cell earlier, measured at the earliest note's end; the shortest keeps at least one cell; one undo step; bug-ji-input: repeats while held, as every arrow-key step does — Up / Down, Left / Right, Prev / Next; in macro mode the key is the next note's length) |
| `pianoroll.lengthen` | `Shift+Right` | pianoroll | MIDI Note Editor | implemented (T4.16b; one grid cell longer) |
| `pianoroll.deselect` | `Escape` | pianoroll | — (pqdaw; Live has no binding) | implemented (T4.16b; with nothing selected Esc falls through) |
| `pianoroll.zoomIn` | `=` | pianoroll | Zooming, Display and Selection | implemented (BR22.L; holds the selected notes, else the play start) |
| `pianoroll.zoomOut` | `-` | pianoroll | Zooming, Display and Selection | implemented (BR22.L) |
| `pianoroll.stepDown` | `Down` | pianoroll | MIDI Note Editor (microtonal: SPEC §6.1) | implemented (T3.11) |
| `pianoroll.equaveUp` | `Shift+Up` | pianoroll | MIDI Note Editor (octave → equave) | implemented (T3.11) |
| `pianoroll.equaveDown` | `Shift+Down` | pianoroll | MIDI Note Editor (octave → equave) | implemented (T3.11) |
| `pianoroll.toggleActive` | `0` | pianoroll | MIDI Note Editor | implemented (T3.11) |
| `pianoroll.glide` | `Ctrl+G` | pianoroll | — (pqdaw; SPEC §3.1, M7 A3) | implemented (T7.6; T7.14: each selected note glides out into the next selected one — the earliest start after its own, the nearest in pitch when several start together — over one grid step: a bend that names that note (`doc::NoteBend`), so it follows it when either moves; also "Glide into Next" in the notes' menu. Only with two or more notes selected; `Ctrl+G` groups tracks / devices in their own scopes) |
| `pianoroll.tuneToJi` | `Ctrl+Shift+J` | pianoroll | — (pqdaw; M7 R3) | implemented (T7.14: a switch — the selected notes become one JI group read as the best proportion (the lowest note frozen, the others exact ratios to it; the same notes: selection, lengths, curves stay), and the chooser of the other readings opens under the frame's header (click / `Up` `Down` + `Enter` picks, `Esc` keeps); on notes that already are one tuned group: back exactly to what was written. Also "Tune to JI" / "Back to Tuning" in the notes' menu. Only with a selection) |
| `pianoroll.flattenArp` | `Ctrl+Alt+F` | pianoroll | — (pqdaw; AP.7) | implemented (AP.7: Flatten to Clip — the clip's track's note devices (the Arpeggiator) written into its clips as notes with exact identities and glides as curves, the devices switched off; one undo step; also the roll's Arp row and the device's menu) |
| `pianoroll.legato` | — | pianoroll | Legato (Live: the clip view's Legato button) | implemented (BR.AK: each note to the next later start; the selection or the whole clip; the clip box's Legato button and the note menu) |
| `pianoroll.doubleTime` | — | pianoroll | ×2 (Live: the clip view's ×2 button) | implemented (BR.AK: time × 2 from the earliest start, curves / bends / vibrato / JI warps too; the whole clip also its loop) |
| `pianoroll.halveTime` | — | pianoroll | ÷2 (Live: the clip view's ÷2 button) | implemented (BR.AK: as ×2, time ÷ 2) |
| `pianoroll.arpeggiate` | — | pianoroll | — (pqdaw; BR.AK) | implemented (BR.AK: each chord → one cycling voice, Up, at the clip box's ÷ step: Grid or 3 … 16 per beat) |
| `pianoroll.walkUp` | `Alt+Up` | pianoroll | — (pqdaw; M7 R5) | implemented (T7.14: every harmonic number of the active JI group + 1 with the frozen note's pitch fixed (4:5:6 → 5:6:7); also "Walk Up" in the notes' menu. Only while a group is active (a note of it selected)) |
| `pianoroll.walkDown` | `Alt+Down` | pianoroll | — (pqdaw; M7 R5) | implemented (T7.14: every number − 1; refused at the first harmonic) |
| `pianoroll.proportionTool` | `J` | pianoroll | — (pqdaw; M7 R5) | implemented (T7.14: arms the proportion tool for one box — drag a box in the note area, type a proportion such as `8:9:10:12:15`, `Enter`: regular notes in one JI group over the box, the lowest frozen on its bottom row. `J` again or `Esc` disarms. With the computer MIDI keyboard on, `J` plays a note: use "Insert Proportion…" in the empty-space menu) |
| `pianoroll.transform` | `Ctrl+Q` | pianoroll | (pqdaw; Live 12 Transformations) | implemented (TF.1: a ring of note transforms at the pointer; a pick previews it on the selection (or the whole clip) with its controls in a popover beside the notes; `Enter` / `Q` / Apply keeps it as one undo step, `Esc` / a click elsewhere reverts. BR17.A: the inner ring (×2, ÷2, Legato, Reverse, Invert) applies at a click and the menu stays open. Also the clip box's Transform button) |
| `pianoroll.transformRepeat` | `Ctrl+Shift+Q` | pianoroll | (pqdaw) | implemented (TF.1: the last transform again with its remembered settings, one undo step) |
| — (note editor, not a keymap action) | `Alt` + drag a note's left / right edge | pianoroll | — (pqdaw; M7 A3) | implemented (T7.6; T7.14: bend between notes — the edge stays, the note glides in from the note before it / out to the note after it over the dragged length. The neighbour is, of the notes that end (start) within one grid step of the nearest, the nearest in pitch that is not at the note's own pitch; it is outlined while dragging and the bend follows it afterwards. An `Alt` drag that ends on the edge removes the bend. The modifier is read while dragging, so releasing it turns the gesture back into a resize) |
| — (note editor, not a keymap action) | `Shift` + drag a note's body | pianoroll | — (pqdaw; SPEC §3.1) | implemented (T7.6; T7.14: free detune — past a 6-px vertical dead zone the selected notes move in cents, not rows, and become Cents notes; the status line reads "Detune +12 ¢"; time still snaps. `Shift` + click, also one that slips, only toggles the note in the selection) |
| — (note editor, Draw Mode `B`) | drag on a note · `Alt` + drag · `Ctrl` + click | pianoroll | — (pqdaw; SPEC §3.1) | implemented (T7.6; T7.14: the pen on an existing note — a drag draws its pitch curve from there on (a drag under 8 px is a click), `Alt` + drag sets the note's vibrato over the dragged span (depth = the stroke's height, a flat stroke repeats the last depth; the note's vibrato property, nothing baked), `Ctrl` + click adds a breakpoint and drags it. A click deletes the note. `Alt` / `Shift` on EMPTY space still draw Cents / Ratio notes.) |
| — (note editor, not a keymap action) | drag / `Shift` + drag / double-click a breakpoint | pianoroll | — (pqdaw; SPEC §3.1) | implemented (T7.6: the breakpoints of the selected notes' curves — a drag snaps to the rows, the harmonic guides and the note's own pitch, and in time to the grid; `Shift`: free; a double-click deletes the point; the diamond between two points bends that segment) |
| — (note editor, not a keymap action) | drag the `~` grip above a note's right end · drag the squares under a vibrating note | pianoroll | — (pqdaw; M7 V1–V3) | implemented (T7.14: vibrato by dragging, nothing typed — the `~` of the hovered / selected note: up / down = depth in cents (0 = off), left / right (past 8 px) = rate (right: longer waves); `Shift` = fine; double-click removes; a selection changes together. The four squares under a vibrating note are its envelope's corners (onset, end of the fade-in, start of the fade-out, end): drag sideways, grid snap, `Shift` free; the inner two can meet) |
| — (note editor, not a keymap action) | a JI group's frame: header · bottom corners · warp diamond · round grip | pianoroll | — (pqdaw; M7 R4, R6) | implemented (T7.14: a click on the header selects the group's notes (on a tuned group's proportion: the chooser of readings); dragging a bottom corner inward adds a warp (left: tempered up to there, then a glide into JI; right: back to the tuning); a warp's diamond drags to move it, its round grip sets the glide's length, a click selects it (`Delete` removes it), right-click: Straight / S-Curve / Remove Warp. The frame itself takes no clicks. bug-ji-input: the frozen note (the anchor) dragged or stepped without the rest of its group moves alone, as a member does — on the group's harmonics; the other notes keep their pitch, the lowest of them becomes the frozen note; in time alone the warps stay put — while the whole group selected (the header click) moves as a chord) |
| `device.delete` | `Delete` | devices | Editing | implemented (T4.1: deletes the selected devices) |
| `device.copy` | `Ctrl+C` | devices | Editing | implemented (T4.1) |
| `device.cut` | `Ctrl+X` | devices | Editing | implemented (T4.1) |
| `device.paste` | `Ctrl+V` | devices | Editing | implemented (T4.1: after the selected device, else at the end) |
| `device.duplicate` | `Ctrl+D` | devices | Editing | implemented (T4.1) |
| `device.toggleActive` | `0` | devices | Editing (Activate/Deactivate) | implemented (T4.1: the device activator) |
| (gesture) double-click a device's title | — | devices | — | T4.4-fix1: Open in Circuit View (also in the device's context menu, with Revert to Stock); the triangle folds |
| `device.group` | `Ctrl+G` | devices | Editing (Group) | implemented (T4.8: the selected devices of one chain into a new rack; with the instrument: an Instrument Rack. T4.16c: a selection of two or more devices of one list says so in the status line) |
| `device.ungroup` | `Ctrl+Shift+G` | devices | Editing (Ungroup) | implemented (T4.17: a rack with one chain becomes its devices in place, which become the selection; its macro mappings go, wires stay; a rack with several chains is refused with a status message; also in the rack's context menu) |
| `device.rename` | `Ctrl+R` | devices | Editing (Rename) | implemented (T4.17: a field over the selected device's title; Enter renames (one undo step, saved with the set), Esc cancels, an empty name keeps the old one; also in the device's context menu) |
| `device.addInstrumentRack` | — | devices | Create menu | implemented (T4.x-fix-ui, M4 review UI item 6: Create > Insert Instrument Rack, an empty rack after the selected device of the shown track, else at the end) |
| `device.addAudioEffectRack` | — | devices | Create menu | implemented (Create > Insert Audio Effect Rack, likewise) |
| (gesture) type a number into a focused knob / fader | digits, `.`, `-` | any | — | T4.17: a type-in over the knob's value row (a fader: across it); Enter sets the value (one undo step), Esc cancels, focus loss commits, an unparsable entry reverts |
| `device.selectPrev` | `Left` | devices | Device View (Live: arrow keys select devices) | implemented (T4.16c: the previous device in display order — out of a rack's chain to the rack, then on to the devices before it; nothing selected: the last; scrolled into view) |
| `device.selectNext` | `Right` | devices | Device View | implemented (T4.16c: the next device in display order — a rack, then the devices of the chain it shows (not when folded), then what follows the rack; nothing selected: the first) |
| `device.extendPrev` | `Shift+Left` | devices | Device View (Shift: extend the selection) | implemented (T4.16c: adds the previous device of the lead device's own list, or steps back out of the selection; then Ctrl+G groups it) |
| `device.extendNext` | `Shift+Right` | devices | Device View | implemented (T4.16c: adds the next device of the lead device's own list, or steps back) |
| `device.selectFirst` | `Home` | devices | Device View | implemented (T4.16c: the first device of the selected device's list — a rack chain is its own list — else of the track's chain) |
| `device.selectLast` | `End` | devices | Device View | implemented (T4.16c: the last device of that list) |
| `device.moveLeft` | `Ctrl+Left` | devices | — (pqdaw; Live moves devices by dragging only, Q142) | implemented (T4.16c: the one selected device a step left along its list, one undo step; the instrument stays first) |
| `device.moveRight` | `Ctrl+Right` | devices | — (pqdaw, Q142) | implemented (T4.16c: a step right) |
| `device.chainUp` | `Up` | devices | Device View (Live: the chain list's Up / Down) | implemented (T4.16c: the selected rack, or the rack around the selected device, shows its previous chain; a device inside hands the selection to the first device of the chain shown; a focused knob takes Up / Down first) |
| `device.chainDown` | `Down` | devices | Device View | implemented (T4.16c: the next chain) |
| (gesture) double-click a chain's name | — | devices | Rack chain list | T4.16c: rename the chain in place (also its right-click menu's Rename); `Enter` commits, `Esc` cancels, one undo step |

## Handled by controls, not the keymap (T3.2, implemented)

These keys belong to the focused control and never reach a keymap while it has focus:

| Control | Keys | Effect |
|---|---|---|
| Number box (drag box), knob, fader | `Up` / `Down` (`Shift`: fine) | step the value (Live: Adjusting Values) |
| Number box, knob, fader | `Delete` / `Backspace` | return to the default value |
| Number box | `Enter`, `Ctrl`+click | type a value; `Enter` commits, `Esc` cancels, focus loss commits |
| Number box | double-click | return to the default value; the song tempo and a clip's BPM: type a value |
| Number box, knob, fader | a digit, `.` or `-` (no modifiers; the keypad's too) while focused | T4.16a: the type-in opens with that character (Live: click the tempo, type `128`, `Enter`); a focused box takes these keys before the keymap (`0` and `-` included) |
| Number box, knob, fader | mouse wheel over it (`Shift`: fine; `Ctrl` / `Alt` pass it on) | T4.16a: one key step per notch; a run of notches is one undo step (ends 0.4 s after the last notch, or when the pointer leaves); `Esc` during the run cancels it. The arrangement headers' boxes leave the wheel to the track scroll |
| Knob, fader | double-click | T4.16a: return to the default value (one undo step) |
| Knob, fader | `Ctrl`+click | type a value, as the number box |
| Response display (EQ, filter band: panel element `response`) | double-click empty space; drag a node (`Shift`: fine); wheel / `Alt`+wheel over a node; double-click a node; right-click a node; click a node, then `Delete` / `Backspace` | EQ.4: add a bell there (an EQ); frequency (x) and gain (y; Q for the gainless types); Q (a run of notches is one undo step) / one Stage per notch; gain to 0 dB; Type, Stages, Bypass, Solo, Delete; select it (its strip column lights up), then remove it. The chips: SPEC (analyser), IN (input spectrum), ±dB (zoom 6 / 12 / 24 / 48) |
| Visualizer's spectrogram (Flat, 3D, Front) | drag with the right button (`Shift`: move); drag with the middle one; double-click the middle one; wheel in 3D and Front; `Alt`+wheel, `Ctrl`+wheel, `Ctrl`+`Alt`+wheel, `Shift`+wheel there | VS.22: turn it (out of Flat too), whatever tool is in hand; move it; back to how the view opens (Flat: the whole song); zoom towards the pointer; scroll in frequency, zoom in time, zoom in frequency, go through the song. A right click without a drag is the tool's or the band's. The left button is the tool's; with Find it draws a highlight, on the land as well |
| Phase display (panel element `phase`) | click its PHASE / DELAY chip | EQ.4: unwrapped phase ↔ group delay |
| Text field | `Left` / `Right` (`Ctrl`: by word, `Shift`: select), `Home` / `End`, `Backspace` / `Delete` (`Ctrl`: word), `Ctrl+A` / `C` / `X` / `V` | editing; `Enter` commits, `Esc` reverts |
| Button, toggle | `Space` / `Enter` | press / flip |
| Dropdown | `Up` / `Down` change the item; `Space` / `Enter` open the list | |
| Menu | `Up` / `Down` / `Home` / `End` move, `Right` / `Enter` open a submenu, `Left` / `Esc` close one level, `Enter` / `Space` choose | modal while open |
| Popover | `Esc` | dismiss |
| any | `Tab` / `Shift+Tab` | focus traversal (T3.1) when no binding takes the chord |
| any | `F6` / `Shift+F6` | SW.U4 (TB.5: it was `Ctrl+Tab`, the project tabs' now): focus traversal everywhere, also where a view keeps plain `Tab` for itself (the arrangement's sample picker, the project patch's node menu) and `Shift+Tab` is the Clip / Device toggle |
| any | `Menu` (the Apps key) / `Shift+F10` | SW.U4: the context menu, as a right-click where the focus says: the arrangement's first selected clip, else its first selected track's title; the project patch's selected block; elsewhere the focused widget's middle. The menu takes the keys at once (`Down` highlights its first entry) |
| Module panel control (a panel on the project patch, in the Device view, a panel window) | `Tab` / `Shift+Tab` | SW.U4: KEYBOARD FOCUS through the panel's controls in reading order (rows top to bottom, each left to right; an embedded child panel's controls in its place), the focused one ringed in accent.focus. Tab into a Device-view panel lands on its first control (Shift+Tab: its last); past the last control Tab goes on to the next widget. On the project patch it wraps |
| Keyboard-focused panel control | `Up` / `Down` (`Shift`: fine), `Enter` / a digit, `Delete`, `Space`, `Esc` | step it (a toggle on / off, a menu or tabs one item); type a value (knob, number box) — on a control without a type-in, `Enter` / `Space` press it as a click would (a button fires, a menu opens, a fold folds); reset to the default; press it; give the keys back (the next `Esc` is the view's) |
| Code editor (the circuit editor's text pane, T4.4) | arrows (`Ctrl`: by word), `Home` / `End` (`Ctrl`: of the text), `Page Up` / `Page Down`, `Shift` selects; `Backspace` / `Delete` (`Ctrl`: word); `Enter` keeps the indent; `Tab` / `Shift+Tab` indent / outdent; `Ctrl+A` / `C` / `X` / `V` | editing; `Ctrl+Z` / `Ctrl+Y` go to the editor's one history |

## Pointer affordances: arrangement, piano roll, automation (T4.16b)

Every part shows the cursor of what a press there does (the same hit test the press uses), and the part a press would grab is highlighted, as in Live. Modifier changes with the pointer still re-evaluate it (Alt over an envelope).

| Part | Cursor | Hover highlight | Press / drag |
|---|---|---|---|
| Note body | Move | note brightened | select, drag moves (Alt copies) |
| Note start / end (4 px) | ↔ | note brightened + the edge marked | drag resizes that edge; with Alt the note bends in from the previous note / out to the next (T7.6) |
| Curve breakpoint (selected notes) | Move (the diamond between two: ↕) | — | drag moves the point (rows / guides; Shift: free), double-click deletes; the diamond bends the segment (T7.6) |
| Note area, empty | Arrow | — | selection rectangle; double-click adds a note |
| Note area in Draw Mode (B) | Crosshair | note body | click adds a cell's note / deletes the note under it; a drag on a note draws its pitch curve (Alt: vibrato, Ctrl + click: a breakpoint) (T7.6) |
| Velocity / chance stem | ↕ | — | drag changes the selected notes' values |
| Keys | Pointer | — | click auditions, selects the row (horizontal drag zooms: ↔ while dragging) |
| Clip ruler: start / end flag, loop brace ends | ↔ | — | drag moves it |
| Clip ruler: loop brace | Move | — | drag moves the loop |
| Clip ruler: scrub strip (the thin bar between the brace strip and the numbers) | hand | — | bug-paused-playhead, Live's scrub area: a press plays from there (playing: jumps there; snapped to the roll's grid, `Alt` unsnapped; mapped into the clip's song time, a looped clip's current pass); a drag scrubs (the transport follows the pointer, cell by cell). Stopped, the roll's playhead line stays where playback stopped / was placed |
| Clip ruler: numbers (and the brace strip off the brace / flags) | ↕ | — | drag up / down zooms, sideways scrolls; a click does nothing |
| Clip title strip | Move | strip brightened | drag moves (Alt copies) |
| Clip start / end | ↔ | the edge marked | drag trims |
| Clip body, empty lane | Arrow | — | a time selection (Live) |
| Beat ruler: loop brace ends | ↔ | — | drag moves the loop start / end (one undo step; Esc cancels) |
| Beat ruler: loop brace | Move | — | drag moves the loop |
| Beat ruler: locator flag | ↔ | — | drag moves the locator; click jumps there |
| Beat ruler: numbers / elsewhere (also the project patch view's compact lane rulers) | ↕ | — | bug-roll-playhead, Live's scrub area: click plays from there and moves the start marker (playing: jumps there; snapped, `Alt` unsnapped); a drag that starts sideways scrubs; one that starts up / down zooms (then sideways scrolls). A click in an empty lane only moves the start marker (TL.4); `Space` plays from it, `Shift+Space` continues where playback stopped |
| Overview | Move | — | click / drag moves the view |
| Track header, mixer strip title | Arrow | — | BR25.B: click selects the track, `Shift`+click all from the one clicked before to it, `Ctrl`+click one more or less (the names in the Visualizer too, with Follow on; in the circuit a track's header, where a plain click also folds, and its title strip) |
| Track header / lane header bottom edge | ↕ | — | drag resizes the row / lane |
| Fold triangle, lanes toggle, parameter choosers, lane + / −, Re-enable Automation | Pointer | (their own) | click |
| Breakpoint | Move | handle enlarged | drag moves the selected points |
| Envelope line | Pointer | — | click adds a breakpoint (dragged on from there) |
| Envelope segment with Alt | ↕ | — | drag bends it |
| Lane / automation band elsewhere (or Shift / Ctrl on the line) | Arrow | — | a time selection |
| Audio clip: fade-in / fade-out handle (top of the body, at the fade's end; T5.6) | ↔ (Alt: ↕) | handle lit | drag = fade length; Alt-drag = its curve; past the clip's edge onto an adjacent audio clip = that boundary's crossfade (centred, length 2 × the distance); one undo step; Esc cancels |
| Audio clip: gain handle (top centre of the body; T5.6) | ↕ | handle lit | drag = clip gain (0.2 dB per px, Shift 0.02); double-click = 0 dB; one undo step |
| Audio clip edges (T5.6) | ↔ | the edge marked | drag trims; stops at the file's ends (warp Off; Re-Pitch without a loop), a looped Re-Pitch clip extends through its loop |
| Audio clip view: the waveform (WF.1) | Arrow | — | wheel zooms about the pointer, down to single samples (64 px per sample: the curve and a dot per sample); `Shift`+wheel (or a sideways wheel) scrolls; `Alt`+wheel is passed on. View state: no undo step, another clip starts whole |
| Audio clip view: the time ruler (WF.1) | ↕ | — | drag sideways scrolls, up / down zooms about the press (down: in); double-click shows the whole sample |
| Sampler editor: the waveform and ruler (WF.1) | Arrow / ↕ on the ruler | — | wheel zooms about the pointer (to 64 px per sample), `Shift`+wheel scrolls; a drag on the ruler scrolls sideways and zooms up / down; double-click the ruler (no warp markers shown) or the strip under the waveform: the whole sample. A Start / End flag out of view waits at the editor's edge; a handle dragged past the edge scrolls the view. View state: no undo step, not saved |
| Audio Clip View: start marker (ruler strip, T5.6) | ↔ | — | drag = where the clip starts in the file (warp Off: frames; Re-Pitch: 1/16 notes, Shift free); one undo step. WF.2: zoomed in, a marker / brace / warp marker held past the display's side scrolls the view under it (by how far past, at most a tenth of the view per 1/60 s) |
| Audio Clip View: Re-Pitch loop brace / its ends (T5.6) | Move / ↔ | — | drag the loop (1/16 notes, Shift free); one undo step |

## Circuit editor (T4.4, handled by the editor window, not the keymap)

T4.4-fix1 (SPEC §15 2026-10-26): the editor works on the project's devices — right-click a device > Open in Circuit View, or double-click its title (the fold triangle folds the panel). Options > Developer > Open Patch File in Circuit View… opens a loose `.pqp` file (canvas left, text right). These keys work while the editor has focus (the canvas ones while the canvas has it); they are not keymap entries because the editor is a modal full-window popover.

| Keys | Where | Effect |
|---|---|---|
| `Ctrl+Z` / `Ctrl+Shift+Z`, `Ctrl+Y` | editor | undo / redo (one history over canvas and text); on a project device: the project's undo / redo (one history with the Ableton view) |
| `Ctrl+S` | editor | save (the drawn layout spliced into the file); a project device has no file (File > Save Set saves it) |
| `Ctrl+Enter` | editor | play / stop the shown patch (edits hot-swap while it plays); a project device plays in the project |
| `Esc` | text pane / editor | back to the canvas; closes the editor (twice when there are unsaved changes) |
| drag a pin to a pin | canvas | connect (a loop with no delay gets a z⁻¹) |
| drag a node | canvas | move the selection |
| double-click empty space, `N` | canvas | add a node from a spec (`tanh`, `0.5`, `440Hz`, `*`, `svf`, `param x = 1`, `in x : audio`, `out y`, `export e`) |
| double-click a node, `Ctrl+R` | canvas | rename (a subcircuit opens instead on double-click) |
| `Delete` / `Backspace` | canvas | delete the selected nodes and wires |
| `Ctrl+G` | canvas | make a subcircuit of the selection |
| `P` | canvas | turn the selected constant into a param pin |
| `Enter` / double-click | canvas, a subcircuit selected | open it; `Backspace` with nothing selected goes back |
| `F`, `=` / `-`, wheel, `Ctrl+wheel`, middle-drag | canvas | fit, zoom, scroll, zoom at the pointer, pan (T4.2) |

## Cross-device wiring (T4.7, handled by the cable layer, not the keymap)

| Keys / gesture | Where | Effect |
|---|---|---|
| drag a jack onto a knob | Device view | wire the export to the param (one undo step); hover a track row in the arrangement first to reach another track's devices (the list scrolls at its edges) |
| `Esc` | while dragging a cable | cancel |
| drag the badge up / down (`Shift`: fine), double-click | a cable's badge | the wire's amount (−100 … +100 %, one undo step); back to 50 % |
| `Delete` / `Backspace` | a selected badge | delete the wire (also `wire.delete`, and the badge's right-click menu) |
| View > Cables | menu | `view.cycleCables`: Show → Fade → Hide (no default chord); shelved with the Device view (SV.1) |

## Project patch view (T4.13, handled by its canvas, not the keymap)

`Ctrl+W` (View > Circuit) shows the whole project as one circuit in the track area (or in its own window, or only the selected device's circuit inside its frame / under its track's row: View > Circuit Opens). These keys and gestures work while its canvas has focus; navigation (wheel, `Ctrl`+wheel, middle / `Alt` drag, `=` / `-`) is the circuit canvas's.

| Keys / gesture | Where | Effect |
|---|---|---|
| `F`, `Esc` (nothing selected), double-click outside the bands | canvas | zoom to the whole project (animated) |
| `Esc` (nothing selected), `Backspace` (nothing to delete) | canvas, Islands layout | IS.5: Zoom out, one layer (from a group to its track, to its group, in the end the whole song), as the button in the path bar (`Esc` also while the keys are the arrangement's, with the pointer over the circuit); `F` is the whole song at once |
| double-click a name on an island's line | canvas, Islands layout | IS.8: rename the opened group or the track there: `Enter` renames (one undo step), `Esc`, a click elsewhere or an empty name leave it |
| double-click inside an opened group | canvas, Islands layout | IS.5: zoom onto the group |
| `Left` / `Right` / `Up` / `Down` | canvas (no control holding the keys) | SW.U4: select the nearest block in that direction (nothing selected: the one nearest the view's middle), panned into view when it is not |
| `Enter` | canvas, one block selected | SW.U4: its panel's first control takes the keys (ringed; `Tab` / `Shift+Tab` walk the panel, wrapping; `Esc` gives the keys back, the block stays selected). `Menu` / `Shift+F10`: the block's menu |
| double-click a band (its empty space or name) | canvas | zoom onto the band (FD.9: it opens nothing — a group opens only from its menu's Open Group) |
| double-click a device or rack block | canvas | open it to its atoms in place (a rack to its chains) |
| double-click inside an opened device / on its title strip | canvas | edit its circuit (the circuit editor; in a rack: the device under the pointer) / close it (T5.x-one-circuit) |
| wheel / `Ctrl`+wheel over a lane window (a MIDI / audio source) | canvas | scroll its time (⅛ of the span per notch) / zoom its time about the pointer (×1.25 per notch; zoomed out the windows widen, the chains move right). All windows share one time window (T5.x-one-circuit) |
| double-click a clip in a lane window | canvas | open its editor: a MIDI clip's piano roll, an audio clip's Clip View (T5.x-one-circuit) |
| drag / click / right-click in a lane window's body | canvas | TX.lane-edit: the arrangement's own editing on that track (one selection with the arrangement): a drag on empty lane or a clip's body selects time (across windows: over those tracks), a clip's title strip moves it (`Alt`: copy; onto another window of its kind: that track), its edges trim it, an audio clip's handles set fades / gain; right-click: the arrangement's edit menu plus Automation Mode and Draw Automation ▸ (the parameter drawn over the clips) |
| the `arrangement` scope's edit chords after a press in a lane window | canvas | TX.lane-edit: `Ctrl+Shift+M` (Insert MIDI Clip on the time selection — the bug report guessed `Ctrl+Shift+T`, which is New MIDI Track everywhere), `Delete`, `Ctrl+C` / `X` / `V` / `D`, `Ctrl+E` / `J` / `L`, `Ctrl+I`, `Ctrl+Shift+D`, `Ctrl+Shift+X`, `0`, `Ctrl+A`, arrows (`Alt`, `Shift`), `Esc`, `A` (automation mode: the chosen parameter's envelope over the windows' clips; click the line adds a breakpoint, drag moves, double-click deletes, `Alt`-drag bends) — the arrangement's bindings, looked up in its scope (a rebinding follows); a press on a block or empty canvas gives the canvas its own keys back |
| double-click a mixer strip | canvas | expand it (each send's level beside its pin) / collapse |
| drag an export pin (right side of a device, under its output) onto a device or a param pin | canvas | modulation wire (a menu of the device's params when dropped on its body); one undo step |
| drag a mixer's `out` pin onto a group's, return's or the master's Σ | canvas | route the track there (a return: its send to 0 dB); one undo step |
| drag a send pin (A, B …) onto its return | canvas | turn the send on (0 dB) |
| drag a device block along its band or onto another band | canvas | move it (reorder / to that track); one undo step. In the Islands layout (IS.7a): onto a cable or a block's half into the path, onto another track's island, into an opened group or out of it; the island that takes it is lit; dropped where nothing changes it goes back to its place |
| `Ctrl`+drag a block, a selection or an opened group's title strip | canvas, Islands layout | IS.7a: a copy goes there (Classic, shelved: moves the block without rewiring it); one undo step |
| drag a track by its island's name | canvas, Islands layout | IS.7a: into the group whose island it is over, onto the master's ground out of its group, over or under another track to that place in the order (a bar marks it); one undo step |
| `Delete` / `Backspace` | a selection | delete the selected devices; wires: a modulation wire is removed, a send goes to −∞, a route becomes Sends Only (one undo step for all) |
| `Ctrl+X` | the cable under the pointer, else a selection | CX.1: as `Delete` (the neighbours joined; one undo step), and the blocks stay for `Ctrl+V` |
| `0` | selected devices | toggle their activators |
| click M / S on a mixer strip (`Ctrl`: additive solo) | canvas | the track's activator (mute) / solo |
| drag a mixer strip's volume bar / pan / send bar sideways (`Shift`: fine) | canvas | volume / pan / send level (one undo step per drag; `Esc` cancels) |
| drag a band's title strip, `Ctrl`+drag a device block | canvas | nudge the layout (view state, saved with the project, not undoable); band menu: Reset Layout (positions only: blocks keep their sizes) |
| hold `S` over a device block (face, panel or plain block; not an opened one) and drag (`Shift`: steps of 25 %) | canvas | TX.resize: the cursor shows ⤡; the drag scales the block uniformly, its top-left kept, its bottom-right corner on the pointer (0.5× … 3×, a detent at 1×); the blocks after it make room; `Esc` cancels; view state like a nudge (saved, not undoable). `S` + double-click, or the block menu's Reset Size: its own size. `S` is held for the tree wherever the focus is (`UiTree::keyHeld`), so no click on the canvas is needed first; while a text field (a face's or panel's type-in) has the focus, `S` types |
| `Ctrl+G` | selected blocks of one band | TX.groups: group them — one capsule in the chain where they were (contents placed freely between its In and Out, the series kept as wires: it sounds the same); free devices move in as they are; one undo step; refused with the reason (another band, a gap in the series, the instrument / the device the notes reach, a rack, a group, a switched-off or unplugged device inside the series, a loop whose 1-sample delay would move). The Device view's `Ctrl+G` still makes a rack (T4.8) |
| `Ctrl+R` | one selected block or opened group | SV.1b: rename it, typed over its title: `Enter` renames (one undo step), `Esc`, a click elsewhere or an empty name leave it; also in its right-click menu |
| `Delete` in MIDI Map mode | a picked control | SV.1b: removes its mapping, never a block; a press anywhere else lets go of the control |
| `Ctrl+Shift+G` | a selected group (or a device inside one) | TX.groups: ungroup — the exact inverse (the series from In to Out back into the chain at the group's place); refused when its wiring is not one series from In to Out |
| click a capsule's frame / title strip; double-click its title strip; double-click a closed group | canvas | select the group (drag: move it in the chain, `Ctrl`+drag: nudge) / close it (one block with a miniature of its contents) / open it again (view state of the session) |
| drag a block inside a capsule; out of it; a free block into a capsule | canvas | move it there (a nudge) / it leaves the group (stays free) / it joins that group (from the series: it leaves the series); one undo step each |
| right-click a band / a block / a wire | canvas | Add Device ▸, Zoom to Band / Project, Reset Layout; Group, Ungroup, Close / Open Group, Take Out of Group, Delete, Activate, Open to Atoms, Open in Circuit View (framed on it; nothing opens), Wrap in Lanes / Merge (a lane module on a stereo cable), Edit Device Circuit, Reset Position, Reset Size, Output ▸; Delete Wire / Send to −inf / Sends Only |

## Open in Circuit View (T5.x-one-circuit: one circuit view)

A device's "Open in Circuit View" (its menu, a double-click on its title, the project patch view's block menu), the circuit editor's Track button and `Ctrl+Alt+C` (`view.trackCircuit`, View > Track Circuit, the track header's menu) open the project patch view framed on that device or band (FD.9: no group is opened by it), framed on the device (outlined) or the band; zooming out (`Ctrl`+wheel) continues to the rest of the project, `F` / `Esc` close the band. The separate Track-level view of T5.x-circuit-chain is gone.

| Keys / gesture | Where | Effect |
|---|---|---|
| double-click inside a device's boundary, `Enter` (a node of it selected, else the focused device), the title bar's Device | canvas | the Device level: that device's circuit editor (editable; this view closes) |
| the circuit editor's Track button | editor title bar | back to the Track level, focused on that device |
| `Esc` (nothing selected), Close | view | close |

## Drops and the browser (T5.7, T5.10; handled by the widgets, not the keymap)

| Where | Input | Does |
|---|---|---|
| Arrangement lanes | drop files (Explorer) or browser items | onto an audio track: the first file there at the snapped tick, one new audio track per further file; onto a MIDI / group track: new audio tracks after it; below the tracks: new tracks at the end; one undo step |
| Arrangement lanes | hold `Ctrl` while dropping | every file on one track, one after another |
| Arrangement / browser | drop a folder | adds it to the browser's Places |
| Browser sidebar | right-click the PLACES header or a place → Add Folder… | the folder picker; the folder becomes a place (an added folder's menu also has Remove from Places). Preferences (`Ctrl+,`) → Library lists the same folders (Add Folder… / Remove) and moves the User Library (Browse…) |
| Browser (focus inside) | `Up` / `Down` | select the previous / next item (a sample previews while Preview is on) |
| Browser | `Right` / `Left` | unfold a folder or enter it / fold it or go to its folder |
| Browser | `Enter`, double-click | load: a sample becomes a clip at the start marker on the selected audio track (else a new one); a folder folds. T5.11: a device (Instruments / Audio Effects), preset or user device goes at the end of the selected track's chain (a new device with its default preset); a tuning becomes a new main tuning; a clip lands at the start marker on the selected track (or a new track of its kind); in hot-swap mode Enter loads in place and leaves the mode |
| Browser (hot-swap) | `Up` / `Down`, click | loads the selected preset / tuning in place (one undo step each) |
| Browser chips | click / right-click | a filter chip (Dur, BPM, Rate, Ch) steps to its next range / back to Any; a tag chip toggles that tag |
| Browser right edge | drag, double-click | resizes the browser / back to the default width |
| Browser | `Esc` | stops the preview; T5.11: leaves hot-swap mode |
| Browser | a printable key | goes to the search field |
| Browser list | drag | carries the item (drop it on the arrangement; T5.11: a device, preset or user device on a device chain; T5.12: out of the window, a file goes to Explorer) |
| Device title bar | click on the preset slot | hot-swap: the browser lists the device's presets (T5.11) |
| Device / tuning chip / tunings card | right-click | T5.11: Save Preset, Save as Default Preset, Save as New Device, Hot-Swap Presets…; Save to Library, Hot-Swap Tuning… |
| Arrangement clips | drag onto the browser | T5.12: saves them as .pqclip into the folder under the pointer (`Alt`: renders audio clips to WAV) |
| Arrangement clips | drag out of the window | T5.12: Explorer receives WAV files rendered as the clips play (MIDI clips: M11) |
| Browser preview | click in the waveform | plays from there (scrub) |

## Computer MIDI keyboard (T6.4, KB.1; the tree's key listener `views::ComputerKeyboard`, not the keymap)

While the keyboard button at the control bar's top right (action `keyboard.toggleComputerMidi`; no default key since KB.help, `M` before) has it on, these keys play notes into the armed MIDI
tracks that listen to All Ins or the Computer Keyboard, each track in its own tuning (Keys = degrees, Hz = their Hz):
the tuning of the clip open in the clip view when it is on that track, else of its clip under the playhead (stopped:
under the start marker), else the track's own tuning. MIDI keys from a port play in the same tuning.
With no track armed by hand, the selected MIDI track is armed automatically (Live's arm on select). It takes its keys
before the focused view (a focused patch canvas no longer eats `F`, `S`, `P`…) and before every key scope; a focused
text field still types them, and keys with `Ctrl`, `Alt`, `Shift` or `Win` pass through (`Ctrl+S` saves).

The layout follows that tuning for the keyboard's track (the auto-armed one, else the selected armed one, else the first
armed one):

**12 degrees per equave (or a 12-TET key map): Live's piano layout.** The white keys are the degrees the piano roll draws
white (0 2 4 5 7 9 11).

| Keys | What |
|---|---|
| `A S D F G H J K L ;` | the white degrees 0 2 4 5 7 9 11 12 14 16 above the equave offset |
| `W E T Y U O P` | the black degrees 1 3 6 8 10 13 15 |
| `Z` / `X` (or `Page Down` / `Page Up`) | equave offset down / up (−3 … +3) |
| `C` / `V` (or `End` / `Home`) | velocity −20 / +20 (1 … 127; 100 at start) |

**Any other size (a MOS, an EDO, a scale): the mos-explorer's keyboard** over the tuning's degrees per equave. Every
letter is a note here, so the shift keys are the navigation cluster.

| Keys | 1Row (default) | Continuous (the button's menu) |
|---|---|---|
| `A S D F G H J K L ; '` | degrees 0 … 10 | degrees 0 … 10 |
| `Q W E R T Y U I O P [ ] \` | degrees 0 … 12 an equave up | degrees 11 … 23 |
| `1 2 3 4 5 6 7 8 9 0 - =` | degrees 0 … 11 two equaves up | degrees 24 … 35 |
| `Z X C V B N , . /` | degrees 0 … 9 an equave down (`M`'s place plays nothing: it was the toggle's key until KB.help) | `/` = 1 below `A`, `.` 2, `,` 3, `N` 5 … `Z` 10 below |
| `Page Down` / `Page Up` | equave offset down / up (−3 … +3) | same |
| `End` / `Home` | velocity −20 / +20 | same |

| Keys | What |
|---|---|
| the control bar's keyboard button (click) | on / off (every held note ends); right-click or ▾: 1Row / Continuous, Equave, Velocity. `M` no longer toggles it (KB.help, user 2026-11-14) |

A release ends the note its press started. A note outside the keyboard's range (equave ±3) plays nothing.

## Macro mode (T8.1, SPEC §6.2; the tree's key listener `views::MacroMode`, not the keymap)

`macro.toggle` (`Ctrl+CapsLock`, or the MACRO lamp in the control bar) switches it. While it is on, a note clip is open
in the clip view and the clip view has the keyboard focus or the pointer, the keys below belong to it (T7.16b; elsewhere
they act as usual and the lamp, unlit with an accent outline, says "MACRO (click the notes)"); keys with Ctrl / Alt /
Super / Shift (except the length keys below), keys its preset does not bind (Space), a focused text field and an open
menu or popup are not touched.
During a pointer drag its keys are refused ("finish the drag first"), so nothing joins the drag's undo step.
`Ctrl+CapsLock` leaves the OS Caps Lock as it was (T7.16b: the app taps the lock back after any Ctrl / Alt / Win +
Caps Lock chord, `pq/ui/chord_lock.h`; bug-ji-input: the tap goes out when the chord's Caps Lock comes up, so every
press toggles macro mode). It takes the computer MIDI keyboard's place as
the key listener: turning one on turns the other off. The keys are data: `assets/macro/<preset>.json`, chosen in
Preferences → MIDI → Macro Mode (`trainer` = this table, the default; `ahk-numpad` = the AHK macro's keypad slots,
matched by scancode).

| Keys (preset `trainer`) | Does |
|---|---|
| `1 2 3 4 5 6 7 8 9 0` | multiply the composition by 2/1 3/2 5/4 7/4 11/8 13/8 17/16 19/16 23/16 29/16; the cursor moves and is auditioned |
| `Q W E R T Y U I O P` | multiply by the reciprocals (1/2 2/3 4/5 4/7 …) |
| `` ` `` | place a note at the cursor (length: the one set with `Shift+A` / `Shift+F`, else the anchor note's, else one grid step), clear the composition, return to the anchor; from a free cursor with nothing composed the new note becomes the anchor |
| `Tab` | place a note and make it the anchor (chaining) |
| `Backspace` | clear the composition; with nothing composed, delete the note at the cursor |
| `A` / `F` | cursor one grid step earlier / later (held: repeats) |
| `Shift+A` / `Shift+F`, `Shift+Left` / `Shift+Right` | the next note one grid step shorter / longer (bug-ji-input; held: repeats; shown by the cursor's box; kept for the session; at least one grid step, a 16th with the grid off). In macro mode these take the place of the roll's `pianoroll.shorten` / `lengthen` |
| `S` / `D` | cursor up / down: one row in the tempered layer, the next harmonic where the note would be just |
| `-` / `=` | macro undo / redo (the last macro step, with its document edit while the document is still as that step left it) |
| `G` | layer: Tempered ↔ JI |
| `B` digits `Enter` | "Is Harmonic N" on the anchor note (the next macro key also commits; no digits: the last number; at most four digits; Esc or a key macro mode does not bind cancels); on a member of a JI group the group is renumbered from that note (it becomes the anchor; every note keeps its pitch); `S` / `D` then step that series. `B` alone never removes anything (T7.16b) |
| `B` `0` `Enter` | remove the anchor note's JI group (its notes keep sounding where they are) |
| pointer onto a note, a single selected note | with nothing composed: that note is the anchor, the cursor at its start (only a real pointer move: a note a scroll slides under a resting pointer is not adopted, T7.16b) |
| click on empty space | a free cursor in that grid cell on that row |

Layers: **Tempered** (default; the lamp shows the tuning) places a Degree note on the tuning's step for the composed
interval from the anchor: an EDO by its val (the patent val; a preset may list another per EDO), a MOS / scale by the
nearest degree; the overlay shows the error (3/2 · 5/4 = 15/8 → 11 steps, −11.7 ¢ in 12-EDO). **JI** places an exact
Ratio anchored to the anchor note. In either layer, when the anchor is a JI note (a Ratio note, or the note declared a
harmonic) the placed note is a Ratio in that note's group. While macro mode is on in an EDO, the keys show the fewest
interval keys that reach each row from the anchor (the JI trainer's breadth-first search: prime limit 13, ≤ 6 presses,
±2 equaves).

## Metronome and Track Delay (T6.6, handled by the controls, not the keymap)

| Where | Gesture | What |
|---|---|---|
| Control bar, metronome | click | metronome on / off (one undo step) |
| Control bar, metronome | right-click, or click the ▾ beside it | Count-In None / 1 / 2 / 4 Bars, Level −18 / −12 / −6 / 0 dB, Play on Cue Output |
| Control bar, Record (`F9`) | click while stopped / counting in / playing | count-in then play / cancel the count-in / nothing yet (T6.7) |
| Control bar, CPU meter | hover | the info view adds the plugin delay compensation total |
| Mixer view strip, Track Delay | drag (`Shift`: fine), `Ctrl`+click to type, double-click or `Delete`: 0 | ms, −1000 … 1000; 0 |

## Take lanes and comping (T6.10, handled by the arrangement's take lanes, not the keymap)

| Where | Gesture | What |
|---|---|---|
| Track header, ▼ / ▶ (a track with takes) | click | shows / hides the track's take lanes (view state, not undoable) |
| Take lane | drag across | comps that range (snapped to the grid) into the main lane: the take's material there, the main lane's cut; audio edges get short crossfades. One undo step; the range becomes the comp selection. `Esc` cancels the drag |
| Take lane | click | swaps this take in for the main-lane clip under the click (its whole span; in a gap of the main lane, this take's clip within the gap). One undo step |
| Arrangement, a comp selection | `Up` / `Down` | the same range from the take above / below that has something there (one undo step each); `Esc` drops the comp selection (then `Up` / `Down` step the tracks again) |
| Take lane header, speaker | click | auditions the take: it plays instead of the main lane (lit; the main lane draws grey); again: the main lane. No recompile; one undo step |
| Take lane header, × | click | deletes the take lane (one undo step) |
| Take lane header | click elsewhere | selects the track |

## Bug report (T5.x-bugreport, handled by the window loop before the widget tree, not the keymap)

| Keys | What |
|---|---|
| `F12` | photographs the window as presented and opens the bug report panel (panel open: hides it, the draft is kept) |
| `Shift+F12` | after Add another / Esc: back to the panel without a new shot (otherwise as F12) |
| `Ctrl+D` (in the panel) | dictation on / off: speak, the words come at the caret |
| `Esc` / `Ctrl+Enter` in the panel | hide it keeping the draft / submit |

## Not bound yet

- Wiring (T4.7): `view.cycleCables` and `wire.delete` have no default chord (Live has none); the View menu and the badge run them.
- Computer MIDI keyboard (KB.help, user 2026-11-14): `keyboard.toggleComputerMidi` is a registered action without a default chord (`M` until then; Live's `M`); the control bar's keyboard button runs it.
- Piano roll (T3.11): `pianoroll.fold` (fold to used notes / scale) and `pianoroll.toggleScale` (scale highlighting) are registered actions without a default chord (Live has none); the clip view's Fold and Scale buttons trigger them.
- Live shortcuts outside M3–M10 scope (Session View, racks, plug-in windows) are not listed.
