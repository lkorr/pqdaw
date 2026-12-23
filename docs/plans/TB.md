# TB · Project tabs (draft plan)

Written from the code of main at 3d26b6b33, by reading only: nothing was built, run or measured. "Not verified" marks what
I inferred. Line numbers will move: `task/AQ-merge` and `task/AF.2-merge` (over 300 files each) change `shell_app`,
`project_link`, `commands.cpp`, `midi_input` and `view_context.h`. **Start TB after those two are on main.**

Short names: `SA` = src/app/src/shell_app.cpp, `PL` = src/app/src/project_link.cpp, `PLR` = src/app/src/project_link_record.cpp,
`PLA` = src/app/src/project_link_audio.cpp, `AO` = src/app/src/audio_output.cpp, `AM` = src/app/src/audio_manager.cpp,
`VC` = src/views/src/view_context.cpp, `VCH` = src/views/include/pq/views/view_context.h, `MODEL` =
src/document/include/pq/document/model.h, `CMD` = src/app/src/commands.cpp.

Agreed with the user: every open tab stays fully loaded; only the front tab is on the audio device; a switch stops playback;
strip in the menu bar's row after Help; Ctrl+Tab / Ctrl+Shift+Tab; Open opens a new tab. Targets: < 50 ms per switch without
plugin windows; background tabs cost RAM, close to no CPU.

## 1. The design

**Chosen: B, one complete set per tab, each with its own `UiTree`.** A `ProjectTab` holds {UiTree, ProjectLink, ViewContext,
Shell} and the services that belong to one project. The app keeps one of what belongs to the machine: window, audio output,
MIDI ports, MTS-ESP, plugin scanner, watchdog, indexer, preferences, clipboard. A switch changes which tree the window draws
(`WindowApp::ui`, CMD:131), points the app-wide services at the new tab, and swaps the engine under the running audio stream.

| | A: one ViewContext + Shell, state parked | **B: one full set per tab** | C: one process per project |
|---|---|---|---|
| What breaks silently | Every per-project member of ViewContext (about 110 members mixed with per-app ones, VCH:1263-1435) and every view's cache keyed by ids. Ids restart per project (PL:1612), so a missed one shows another project's data instead of failing | The app-wide services, about 15, nearly all wired in one function (SA:219-590). A missed one is mostly visible: wrong tab's sound, title, window | Nothing inside the app |
| Switch time | Attaching a different document is a Reset (PL:825). It resets the plugins (PL:1601), drops the meta slots (PL:1614) and frozen renders (PL:1630), clears waveforms (VC:480). Far over 50 ms with plugins | One full layout + paint (13 ms at a cold start, docs/plans/PX.md:112) + the engine swap, 5 ms fade + about one device buffer, off the UI thread | Window switch, but ASIO is exclusive: driver restart |
| Memory | One widget tree, one link per tab | Adds a widget tree + context per tab (not measured; building the views took 1 ms on an empty project, PX.md:110) | A whole process each |
| Idle threads | 17 per link (section 3) | 17 per link + 3 to 13 per tab | More |
| To change | ViewContext split in two, every view told to save / restore | ShellApp split in two; engine swap; events carry a tab | Clipboard and samples across processes |

A only saves the widget trees, and pays with the kind of bug this code is most exposed to. C fails on ASIO and on the
clipboard. Two smaller reasons for B: the roughly 40 lambdas in `create` that capture the link or the context stay correct as
they are, and scroll / zoom / selection / focus need no code, because a tree that is not updated keeps them and runs no
timers (UiTree::update, src/ui/src/ui_tree.cpp:304).

**What already helps.** EditorHosts are a list (editor_host.cpp:39). `AudioOutput::engine_` is an atomic read once per block
(AO:301, 342, 466) and the muted state returns before touching the engine (AO:308). The JIT compiler and its cache are per
process (project_link.h:340). Opening is cheap: engine 12 ms, session project + 41 ms load + 19 ms attach (PX.md:109-110),
then units compile in the background as today.

### The switch, in order (UI thread)
1. `front.shell.cancelInteraction()` (cancels open gestures; shell/shell.cpp:180), release computer-keyboard
   notes, stop browser preview, patch preview and tone.
2. Stop the transport; if a take is running, finish it now (section 2, "Recording").
3. `output.swapEngine(new)`: asynchronous, the UI does not wait.
4. MIDI target, MTS-ESP, input use, watchdog unchanged; old tab's plugin windows hidden, new tab's shown.
5. `WindowApp::ui` = new tree: `setViewport`, `invalidateAll`, cursor, text input state, window title.
6. `old.link.park()`. As built (TB.4): `new.link.unpark()` comes BEFORE step 3: its tail run must have ended when the
   audio thread takes the engine.

### The engine swap (new; the riskiest piece)
Today's only way is `close()` (AO:126, blocks) → `rebind()` (AO:134) → `reconfigure()`: driver restart plus at least 0.25 s of
pre-roll (audio_output.h:129). Restarting the driver is also what clicked on FL Studio ASIO (comment, SA:838-841).
New: `AudioOutput::swapEngine(Engine& next)`, run on the control thread:
1. Prepare `next`: `setWorkers(workers_)`, live-input latency and record latency as openDevice does (AO:667-673).
2. Request the 5 ms fade **always**. `fadeOut` returns early when nothing sounds (AO:541-549), and then there is no handshake
   while the audio thread still calls the old engine.
3. The audio thread, once muted, takes `next` itself at the top of `onDevice`, calls `audioOnline()` (allowed there,
   engine.h:27-28), arms the fade-in, resets the BlockAdapter FIFO and publishes "taken".
4. Only after "taken": old engine `setWakeHook(nullptr)`, `setWorkers(nullptr)`, then its tail run (below) and `audioOffline()`.

Cases it must cover, each a test: stopped transport; suspended stream (AO:859: swap directly, nothing runs); active
pre-roll (AO:278-305 calls `audioOnline` on the engine at its end); null device; rate-mismatch silence; an ASIO reset racing it
(`onStreamChanged`, AO:485, on the driver's control thread; claim `fade_` by CAS as AO:551 does); a driver that stopped calling
back (bounded wait, then stop the stream and swap); two swaps queued (latest wins). The control loop's 200 ms wait (AO:875) must
also wake on the request. Closing a tab **waits** for "taken" before the engine is destroyed: that is the use-after-free guard.
Whether `setWorkers` on one engine is safe while the other still runs blocks on the same pool: not verified (engine.cpp:149
passes the pool to the program).

**Ghost tail.** An engine taken offline in the middle of a reverb tail continues that tail when its tab comes back; I found
only a per-unit state reset (project_program.h:489) and `panic` (engine.h:203). Proposal: after the swap run the old engine
into a discard buffer on its link's worker until `asleep()`, capped at 30 s of audio. Cost not measured; plugins processed
from that thread: not verified.

## 2. Everything that assumes one project

"Per tab" = moves into ProjectTab unchanged. Closing a tab destroys its parts in the order `~ShellApp` uses today (SA:592-660).

| What | Switch | Open / close a tab | Quit |
|---|---|---|---|
| UiTree, Shell, ViewContext (CMD:131, SA:309) | Tree pointer | Created with the window's viewport, resources and clipboard (CMD:698-711) | Each destroyed. `UiTree::setRoot` destroys the old root (ui_tree.cpp:58), so trees are swapped, never roots |
| ProjectLink (SA:242) | park / unpark | Close: swap away first, then destroy; the destructor waits for a running JIT compile (PL:716). Do it on a worker, or the UI can hang for the length of a compile | All closed |
| AudioDeviceManager: `link_` reference used in about 20 places (AM:96-496) | New `retarget(link)`: input-use listener, available inputs, engine rate | Close of the front tab: retarget to the neighbour first | As today |
| Device settings changed | — | `open()` rebuilds only its own link (AM:258-268). Background links are rebuilt at the same moment, one by one; else their first switch blocks on a full recompile | — |
| Input channels | Tabs that use different inputs would reopen the driver at each switch (`onInputUse`, AM:154-161): request the maximum over all tabs | Recomputed | — |
| MIDI input (`Ctx{rings, link}`, midi_input.cpp:207, read on WinMM's thread at 115-127) | The callback target becomes one atomic pointer with an in-use flag (the handshake of `setExtraSource`, AO:215). Then All Notes Off into the old rings, `setLivePorts` to the new link and empty to the old. Not close + reopen: that took 57 ms (PX.md:246) | Same | As today |
| Recording | The take ends and is committed to **its** project: cancel gestures (an open gesture defers the take, PLR:384-390), then `finishRecording()` directly, as `setEngine` does (PL:627). Polling is not enough: `pollRecording` waits for the engine's report (PLR:334-346), and that engine no longer runs | Close: commit, then the unsaved prompt | Same |
| Export (`ExportService`, one job, SA:267) | Goes on in the background; it has its own private link | Close: asks "Export running: cancel it?" Today the destructor cancels and joins | Same question, once |
| Flatten / bounce / consolidate (`RenderEditService`, SA:289) | Goes on; the result lands in its own tab as an undo step | Close cancels (files deleted, render_edits.h:65) | Same |
| Freeze / auto-flatten | Freeze renders finish (own thread, below normal priority). Auto-flatten (AF) starts nothing new in a background tab | Close cancels, joins | Same |
| Offline jobs' plugin calls | Run on the main thread through the link's pump (`pluginMain_.drain`, PL:861), so a background tab with a job must still be pumped, else the job hangs | — | — |
| Autosave (SA:364, one folder `<session>/autosave`) | Per tab; `pollAutosave` ticks every tab (an idle tick is a few compares, autosave.h) | Close = clean close of that autosave | Deleted per tab when its answer allowed it |
| **Session folder** (PLR:39, 96-103) | — | **Two links in one process get the same folder** `Unsaved/<pid-time>/1`: the session name is per process, the counter per link. Discarding one untitled project would delete the other's recordings: the check looks only at its own store (VC:569, PLR:108). Fix below | — |
| Crash recovery (SA:362, findStaleUnsaved, recording.cpp:160) | — | One entry per tab of the dead run; each recovered document opens in its own tab. Recovery only goes into a new untitled project today (VC:683) | — |
| Plugin pump (`kPluginPump`, `kPluginPoll`, SA:747-783) | Front: 50 ms poll as today. Background: on a plugin's request, else 1 s | One `PluginWake` per tab; events carry the tab id | — |
| Plugin editor windows (`EditorHost`, SA:505) | New `setFront(bool)`: Window-mode windows hidden, captures paused, restored on return. `appKey` (SA:488) must reach the tab keys too | `~EditorHost` closes them while the instances live, as today | Same |
| PluginWatchdog (SA:504) | App-wide, one thread. It reads process-wide "who is busy" state (instance.h:151), so it already covers every tab | — | As today |
| Floating windows, popups, circuit window, visualizer window | In the tab's own overlay: disappear and return with it | Gone with the tab | — |
| VisualizerService (SA:433, one worker) | Per tab; `look(false)` on park, `look(true)` on return if its window is open. Prints stay | Per tab | — |
| Browser preview (`PreviewService`, SA:424, reads the link's pool) | Per tab; `setOutput(nullptr)` for the old, `setOutput(out)` for the new (both exist, preview_service.cpp:39) | Per tab | — |
| Patch preview, tone (SA:416, 430) | App-wide, stopped at a switch; every shell gets the same player | — | — |
| MTS-ESP | `disable()` then `enable(new.mtsOutput())`: `enable` returns early while registered (mts_esp.cpp:124). Connected plugins may see a short gap; better a `setOutput`. Background links get `setMtsMaster(nullptr)` | Same | As today |
| F12 (`BugReporter` holds shell, context, link by reference, bug_reporter.h:112-114) | App-wide with a new `retarget`. An open panel closes, the draft stays. The report names the tab and lists the others | — | — |
| Window title (SA:702) | Set from the front tab | — | — |
| Full screen, focus lost / gained, display scale (SA:907-930) | Front tab; `setDisplayScale` to all editor hosts, viewport and scale at activation | — | — |
| Theme (CMD:517-533), view preferences | A theme change calls `invalidateAll` on the front tree; others at activation. The saver writes the **whole** struct (SA:262-265), so a stale tab would overwrite newer settings: broadcast each change to all contexts (`setViewPrefs` is a no-op when equal, VC:2009) | A new context starts from the app's copy | — |
| Library: tags.json, usage.json, folders (SA:510-534, one store per context, library.cpp:31) | — | One store shared by all contexts; two stores on one file lose each other's changes. Only the Project place is per tab (library.cpp:33-47). `indexChanged` goes to every tab (SA:540) | — |
| Dialog results, posted functions (`kRunOnUi`, SA:725) | — | Posted functions may outlive a closed tab. The tab's poster wraps each one: run only if the tab id still exists. This one rule covers all of them | — |
| Timers (`startTimer` packs type and code only, SA:103) | — | Add a tab id | — |
| Unsaved-changes prompt (`guardUnsaved` VC:1027, `confirmQuit` VC:1109) | None | Close asks for that tab. New / Open / Import no longer ask: they make a tab | Each changed tab is brought to the front and asked in turn. Any Cancel stops the quit, and **nothing may be discarded before the last answer**: `confirmQuit` deletes an untitled project's recordings at once today (VC:1110-1113), so split it into ask and leave |
| `--project` (cli.cpp:169) | — | First tab. Several `--project` flags: not in the first version. No single-instance rule exists; a second start is a second app, as today | — |
| Dropping a project file | — | Not handled today: counted as "other", status line "Only audio files, MIDI files, Live Sets and folders…" (file_drop.cpp:60-86). New: one `project.pqd`, or a folder that contains one, opens in a new tab, wherever it is dropped (checked before the tree sees the drag, SA:950) | — |
| Browser: a project in it | — | No project item exists (library_load.cpp `libraryItemOf`). Out of scope | — |

**Session folder fix.** Give tab k of a run the name `<pid>-<start time + k>`, not a new pattern. The parser accepts exactly
`<pid>-<number>` (recording.cpp:173, PLR:161), and a run counts as alive only if the number is at most 600 s after the
process start (recording.cpp:154). The time a tab was opened must therefore **not** be used: after ten minutes another pqdaw
would take the live folder for a crashed one and offer to delete it. With this, autosave, recovery and sweeping work per tab
without other changes. Limit: under 600 tabs per run.

**Same project twice.** Opening a folder that is already open brings its tab to the front. Save As into another tab's folder is
refused. Two tabs on one folder would overwrite each other's file, plugin states and frozen renders.

**Empty tab.** Open replaces the front tab if it is an untitled project with no changes and no undo steps. Closing the last
tab leaves a new untitled one; the window closes only by its own button.

**Ctrl+Tab is taken.** It moves the keyboard focus today (ui_tree.cpp:863-869; docs/HOTKEYS.md:184; tested by
tests/views/test_keyboard_audit.cpp:460). The tab keys win, handled before the tree like F12 (CMD:542), so they also work in
text fields. Focus traversal moves to F6 / Shift+F6 (free in ableton.json), and that test follows it.

**Tab strip.** The menu bar is 20 px high and lays titles from the left (menu_bar.cpp:38, 53): tabs start
after the last title. Per tab: name, a dot when changed, close button; middle click closes. New action `file.closeTab`; Ctrl+W
is taken (ableton.json:22). Ctrl+F4 is the proposal. The strip reads an app-owned list through a small port, as the other
services do.

## 3. Threads and memory

### Threads a ProjectLink starts at once (16 hardware threads)
| Thread | Count | Where | Idle |
|---|---|---|---|
| Sample disk | 1 | sample_pool.cpp:708 | blocks (sample_pool.cpp:798) |
| Sample loader, impulse prep | 2 | PL:440-441 | loader blocks (PLA:234). Impulse prep polls while an image waits for the audio thread (PLA:685) |
| JIT workers | 6 | min(6, hw − 2), background_compile.cpp:19-31 | block (:104) |
| Table builder | 1 + 5 | table_builder.cpp:40-62, kMaxHelpers table_builder.h:116 | block (:50, :300) |
| Recording writer | 1 | recording.cpp:261 | blocks (:287) |
| Compile worker | 1 | PL:511 | blocks, **with the exception below** |
| **Sum** | **17** | | |

Only when used: freeze (freeze_service.cpp:891), plugin prefetch (plugin_pool.cpp:108), offline render workers.
Per tab beside the link: note preview, visualizer, browser preview loader (note_preview.cpp:15, visualizer_service.cpp:141,
preview_service.cpp:25) from the start; analysis (devices/analysis.cpp:60), autosave, file probes (2 to 8, file_probes.cpp:57),
export and render jobs when used. Five tabs are about 100 to 150 threads, nearly all blocked: address space and a little
memory, no CPU.

### Leaks of CPU in a background tab, all to be closed by `ProjectLink::park()`
1. **The compile worker polls every 20 ms** while compiled images wait to be published (PL:1889-1903). With no audio thread they
   can never be published: JIT results are parked (PL:3319) and each try spins up to 30 ms and calls `engine_->wake()`
   (PL:2040-2055), which would also wake the audio output. It happens whenever the user switches away while a project compiles,
   that is, often. Parked: no retry, block on the condition variable; `unpark` notifies and the images publish at once.
2. Impulse prep polls while an image waits (PLA:685): same rule.
3. Plugin poll every 50 ms (project_link.h:933): 1 s in the background.
4. Spectrum feeds may keep looking slowly while "watched" (analysis.cpp:1300-1314): stop the hub on park. How feeds behave in a
   tree that is no longer updated: not verified.
5. Plugins' own threads and timers: ours to accept.

JIT compiles of a tab the user left go on to the end (low priority, PL:453), so it is ready on return. With several projects
opened in a row the JIT threads of all of them run at once. Sharing one compiler is not a small change: `want()` replaces the
whole queue (background_compile.cpp:45-72), so it needs a queue per link. First version: threads stay per link; measure; share
the JIT and table workers only if the numbers ask for it (TB.11).

### Sample memory: one budget
`budgetBytes` is 2 GiB **per pool** (sample_pool.h:69) and only `enforceBudget` reads it (sample_pool.cpp:645-669). Beyond
that, two things keep a background tab's memory resident: samples its last image plays are marked in use and never demoted
(PLA:1005-1010, sample_pool.cpp:658), and a Sampler's samples are pinned (sample_pool.h:26-30).

Design: a `media::PoolBudget` shared by all live links' pools (`std::shared_ptr` in PoolConfig): total bytes and limit. A load
that would pass the limit first demotes in background pools, least recently used first, then in its own. On park the "in use"
mark is cleared, so those samples may be demoted. A demoted sample is not lost: it streams from disk with a resident head, so
coming back needs no reload. Pinned samples stay. Reclaiming works while parked: `audioOffline`
takes the engine's readers offline (timeline.h:388-389, project_program.h:559), so they hold nothing up. The
same file in two tabs is loaded twice; sharing one pool would need per-link in-use sets and is not worth it at first. Private
links of exports and freezes keep their own pools, as today.

Memory per tab is not measured. TB.4 records it (empty and session project) before anything is optimised.

## 4. Copy and paste between projects

### The clipboards that exist (from a search for "clipboard" over src)
| Clipboard | Where | Ids of the source project in it |
|---|---|---|
| Blocks, devices, racks, modules | `blockClipboard_`, VCH:1309; written device_chain.cpp:1630, project_patch/view.cpp:2657; pasted device_chain.cpp:1647, view.cpp:2722 | DeviceId, WireId and panel bindings are **remapped** (edit_blocks.cpp:102-132). Not remapped: SampleId in Sampler / Convolver data (samples.cpp:137), the return track named by Send X / Return X (setting `bus`, MODEL:1141), plugin state (names a file in the project's `plugins` folder, MODEL:915). Paste also reads block sizes by the copied id from the target's view state (view.cpp:2737-2741) |
| Arrangement clips | `Clipboard` of ClipSlots, arrangement/internal.h:636-645, :903 | SampleId (MODEL:654), TuningId (MODEL:459, 676), source TrackId. Clips hold no groove: it is on the track (MODEL:1467) |
| Piano roll notes | roll_state.h:1312-1315 | Note ids, remapped by `ops::addNotes`. Degrees are read in the target clip's tuning. Safe |
| Groove sections (groove strip) | groove_strip.h:291-315 | None: by value. Safe |
| Groove block | `grooveClipboard_`, VCH:1353; view.cpp:2662-2694 | A GrooveId, looked up at paste. The Master groove has the **same id in every project** (ids.h:47): pasting a copied Master would silently link the target's own Master |
| Panel elements | a process-wide static, panel_window.cpp:1529-1536 | DeviceId bindings, cleared unless allowed in the target group (:1562-1564). An equal id there would bind to the wrong block |
| Text | the OS clipboard | None |

No separate automation clipboard and no track clipboard exist.

### Design
**One app-owned `views::Clipboards`** shared by all contexts (the static and the per-editor members move into it), so copy in
one tab is paste in another. Each entry carries:
- `source`: a process-wide serial of the document, new at every store Reset. Equal at paste: today's behaviour, ids unchanged.
- `Carry` (new, document module), filled at copy: SampleRefs with **absolute** paths, TuningSlots, GrooveSlots by value, plugin
  state per DeviceId, block sizes.

`ops::adopt(target, ids, carry) → {commands, id map}` builds the missing entries; the paste applies the map and puts everything
into its one Batch, so one undo removes it all.

| Carried | Rule in another project |
|---|---|
| Samples | Same content hash and size already in the target's table: use it. Else the same file path. Else `AddSample` with the absolute path, as a dropped file gets today. Collect All and Save copies it in later |
| Samples in an **unsaved recordings folder** | Closing, discarding or first saving the source moves or deletes them (VC:586, VC:778), and the "in use" check sees only its own tab (VC:569). So: at **copy**, each such file is hard-linked into the clipboard's own folder in this run's session; at **paste**, linked from there into the target's `samples/recorded` (or its unsaved folder). A link costs no time or space on one drive; else a copy on a worker, and the paste lands when it is done. Assumes finished takes are never rewritten in place: not verified |
| Tunings | A clip's own tuning: use the project's tuning with the same definition, else add it under its name (the rule of library_load.cpp:451). A clip that inherits: as a library clip does, it keeps sounding as it did unless the target track already has that definition (question 2) |
| Grooves | Compared by value, else added (`ops::newGroove`, edit_notes.h:345). A linked paste links to that copy |
| Plugin states | Taken at copy with `pluginStateOf` (VCH:477), given to the new instances with `seedPluginState` (VCH:478). Needs old → new device ids: `remapBlocks` can return them (edit_blocks.cpp:130); `pasteBlocks` and `pasteDevices` must pass them on |
| Send X / Return X | The bus is cleared (the block then only passes its input) and the status line says so. Never matched by number |
| Automation | Today a clip takes envelopes along only when pasted on the track it came from (editing.cpp:1569-1577). In another project it is always another track, so none, by the same rule. Block copies carry none today either |
| Panel elements | Pasted unbound when the source differs |

**Found on the way, a bug today (by reading, not run):** copying a plugin device inside one project does not carry its current
state. The only callers of `seedPluginState` are the preset and Ableton import paths (library_load.cpp:93, 230, 365;
als_import.cpp:70), so the copy starts from the state of the last save, or from the default. The Carry fixes it for both cases.

### Helpers to reuse
`ops::remapBlocks` (edit_devices.h:144), `remapPanel` (panel.h:243), `metaSamplesOf` and the types' `sampleRefs` (type.h:262;
a matching "write the ids" hook is missing), `loadClipItem` (library_load.cpp:401: find or add sample and tuning in one Batch; the
model for `adopt`), `absoluteSamplePath` / `storedSamplePath` (samples.h:55-57), `ops::addMainTuning` (edit_tracks.h:71),
`ops::newGroove`, `ops::placeClip`.

## 5. Does paste already misbehave after opening another project?

**Yes, by reading the code; not reproduced.** Opening replaces the document in the same ViewContext, and nothing clears the
clipboards: `afterLoad` (VC:466-488) does not touch them, and the arrangement's `clipboard_` is only written by copy
(editing.cpp:1532). What then happens:
- **Audio clip:** `pasteAt` keeps the SampleId (editing.cpp:1564-1567). Unknown in the new project: refused, "unknown sample id"
  (checks.cpp:122), nothing is pasted. Known: **another file plays, without a message.** Likely between versions of one song.
- **Clip with its own tuning:** same (checks.cpp:53-57). "Tuning A" is the first id of every new project (model.cpp:1227), so a
  clip assigned to it silently takes the new project's Tuning A.
- **Envelopes:** `e.track == track` (editing.cpp:1570) compares ids across projects. Equal ids are likely for the first tracks of
  similar projects; the paste then copies the **new** project's automation from the old clip's position.
- **Blocks:** a Sampler with an unknown sample id is kept as data; whether it is silent or refused: not verified. A known id
  plays another file. Groove block: section 4.

With tabs this goes from rare to normal, so the guard (TB.1) comes before tabs.

## 6. Build order

Every task leaves main working. Test names are from tests/CMakeLists.txt. "RT row" = `-Affected -Slow`, per CLAUDE.md.

| Task | What | Files | Tests that would catch it | Risk |
|---|---|---|---|---|
| **TB.1** Paste guard | Document serial on every clipboard; a paste from another document is refused with a message when it names that document's samples or tunings (as built: the rest pastes as before). Copied plugins keep their state inside one project | view_context, arrangement/editing + internal, project_patch/view, device_chain, panel_window, edit_blocks / edit_devices | pq_tests_views, pq_tests_document; plugin state: pq_tests_playback (test_plugin_link) | Low |
| **TB.2** Engine swap | `swapEngine` + tail run; no caller in the app yet | audio_output.{h,cpp} | pq_tests_audio with a fake device, two engines: every case of section 1, output step bound, RtScope trap, destroy right after "taken". RT row | **High**: use-after-free, clicks. Real ASIO needs the user |
| **TB.3** Split ShellApp | `ProjectTab` + app parts, exactly one tab, no change in behaviour | shell_app.{h,cpp}, new project_tab.{h,cpp}, commands.cpp | pq_tests_app (test_shell_app, test_autosave, test_plugin_editors) | Medium: destruction order; large diff |
| **TB.4** Several links in one process | Session folder per link; `park` / `unpark`; plugin poll rate; tab id in events, timers and posted functions; record memory and idle CPU per link | project_link*.{h,cpp}, recording.cpp, project_tab, shell_app | pq_tests_playback: two links, discarding one keeps the other's takes, a parked link makes no wakeups, images publish after unpark. pq_tests_app: a posted function after close does not run. RT row | **High** for the folder (data loss), medium otherwise |
| **TB.5** Open, switch, close | Several tabs without a strip: New / Open / Import make a tab, Ctrl+Tab, Ctrl+F4, focus keys to F6; retarget audio, MIDI, MTS-ESP, F12; shared preferences and library stores; prompts on close and quit; recording ends at a switch | project_tab, shell_app, commands, audio_manager, midi_input, mts_esp, bug_reporter, editor_host, library, view_context, ableton.json | pq_tests_app (new: open two, switch, close, quit with Cancel on the second discards nothing), pq_tests_audio, pq_tests_views (keyboard audit), pq_tests_playback (test_recording_link) | **High**: widest. Can go as two commits, audio + MIDI first |
| **TB.6** Tab strip | 👁 Strip after Help, dot, close, middle click, tooltip with the path, overflow; drop of a project file | shell/menu_bar, shell_widgets.h, file_drop, shell_app | pq_tests_views, golden `shell` | Low |
| **TB.7** Recovery of several documents | One entry and one tab per document of a crashed run | recover_recordings, view_context, project_tab | pq_tests_app (test_autosave), pq_tests_views | Medium |
| **TB.8** One sample budget | `PoolBudget` | sample_pool.{h,cpp}, project_link_audio | pq_tests_media, pq_tests_playback. RT row | Medium |
| **TB.9** Paste blocks across projects | `Clipboards`, `Carry`, `adopt`; blocks, plugin states, samples, sends | document (new carry.{h,cpp}), meta type hook, view_context, device_chain, project_patch/view | pq_tests_document (ids that collide on purpose), pq_tests_views, pq_tests_playback | Medium |
| **TB.10** Paste the rest | Clips with samples and tunings, notes, grooves, panel elements; hard links for unsaved takes | arrangement/editing, roll_state, groove_strip, panel_window, view_context | pq_tests_document, pq_tests_views, pq_tests_app (source closed between copy and paste) | Medium: files |
| **TB.11** Measure | Switch time, idle CPU with 1 / 3 / 5 tabs, RAM per tab, in `ship`; share JIT / table workers only if needed. A live check on the user's ASIO device | bench, maybe background_compile | bench/RESULTS.md | Low |

TB.1 and TB.2 are independent of each other and of the rest. TB.3 to TB.7 run in order. TB.8 needs TB.5; TB.9 needs TB.1 and
TB.5.

Where the 50 ms go (estimate, not measured): full layout + paint up to 13 ms, hide / show and retargeting a few ms, engine swap
5 ms + one buffer beside it. Known ways over it: a tab first shown after a device change (section 2), a different number of
input channels, finishing a take, many plugin windows.

## 7. Questions for the user

1. **A clip from a saved project A pasted into B: reference A's audio file, or copy it into B's folder?** Default: reference, as
   for every dropped file; Collect All and Save copies. Recordings of an unsaved project are always brought along.
2. **A clip that follows its track's tuning, pasted into another project: keep how it sounded (its tuning comes with it), or
   follow the target track?** Default: keep how it sounded, as clips from the library do. Inside one project nothing changes.
3. **Ctrl+Tab moves the keyboard focus between panels today. Is F6 / Shift+F6 fine for that?** Default: yes.
4. **Reopen the last session's tabs at the next start?** Default: no; start as today, add it later if wanted.
