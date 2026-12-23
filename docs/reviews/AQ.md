# AQ audit: CPU, speed and correctness of the whole code base

2026-12-21 / 22, on `main` e67b76617 … e76764116. Asked for: "look for bugs, optimizations, etc. audit it for correctness and
most importantly speed", CPU first.

**How.** 16 read-only readers, one per area (engine block, engine events and clips, graph compiler, JIT, oscillators and
filters, effects kernels, modules at rest, document, timeline views, circuit views, panels and faces, UI core, app and I/O,
lifetimes, numbers, session growth), each with the measuring tools of `bench/`. A second reader then tried to refute what
mattered: 116 of the 167 findings were read again or measured, 65 held as written, 51 with a smaller or different effect, none
was wrong altogether. The effects below are the corrected ones. "Estimate" is said where nothing was measured.

**What was held against the CPU numbers.** 1 % of a core at 48 kHz = 208 ns per frame. The songs are the ones attached to
the bug reports of 2026-12-21. Bounds of accuracy are audibility (about -60 dB for moving or extreme cases, no clicks, steps or
instability), as the user asked.

## What it did to the songs

`pq_bench_patch_cpu`, release build, % of one core. Before = `main` e67b76617, after = the whole chain on `main` e76764116 (so
with BR22.F, BR22.M and AF.0). Both programs ran at the same time, each on a core of its own, while other builds loaded the
machine: the ratios are sound, the last digit is not. One round, except the last row (two).

| Song (bug report) | Stopped | Playing | Dearest 1 % of the blocks, µs of 1024 frames |
|---|---|---|---|
| 21-30-26 | 0.08 → 0.08 | 4.69 → **1.07** | 1381 → 296 |
| 22-04-16 | 0.84 → 0.88 | 6.31 → **2.26** | 1793 → 558 |
| 22-14-19 | 0.18 → 0.19 | 4.94 → **1.51** | 1497 → 421 |
| 22-19-18 | 0.23 → 0.23 (1) | 5.23 → **2.65** | 1626 → 662 |
| 22-47-37 | 0.19 → 0.20 | 5.59 → **1.54** | 1520 → 434 |
| 17-23-18 | 3.13 → **0.20** | 3.64 → 3.33 | 1137 → 1017 |
| 18-03-31 | 0.04 → 0.04 | 0.36 → 0.26 | 131 → 118 |
| 08-29-01, two notes held | 2.01 → **0.18** | 1.87 → **0.21** | |
| 23-32-36, two notes held | 0.10 → 0.10 | 2.75 → 1.96 | |
| 21-47-30 (x8 oversampling, the ticket that asked for less than 5 %), two notes held | 0.14 → 0.07 | 27.4 → **4.4** (7.1 without AQ.27) | |

(1) 1.2 % for the first ten seconds after Stop: BR22.M goes on calling a hosted plugin until it was silent for ten seconds, on
purpose.

The output's RMS is the same in all but 21-30-26 (0.3191 → 0.3234), where a driven Fold sounds like the knob standing still now
(AQ.11). One more song (20-31-44) was not measured: no clip in the copy can sound.

**Kernels**, ns per frame: a stereo pair of filters whose cutoff moves at audio rate: lowpass, 1 section 71.5 → 32.2, 2 sections
79.2 → 44.3, 8 sections 280 → 151 (AQ.5; at worst -90.6 dB from the double design, none unstable). The same filter in a voice
group with two notes: 36 – 47 % less again, with one note 50 – 60 %, with four 5 – 40 %, the same samples (AQ.27). Delays whose
time moves 1.3 – 1.9 times as fast, their writing 3 times, the same samples (AQ.24).

**Silence.** In 122 saved projects 95 units in 58 projects stayed awake without a sound, 39 % of a core together (interpreted);
three quarters of that is gone with AQ.23 and AQ.25.

**Not measured:** a `ship` build (these are `release`), the app itself by hand, and the UI items' share in a live session: their
numbers below come from the benches and are marked where they are estimates.

## Fixed

Severity, id, what it did to the user, and the task that fixed it. Tasks without a mark are on main; `*`: on a pushed branch.

| | Finding | Kind | Effect before | Fixed by |
|---|---|---|---|---|
| high | app-io-1 | CPU, audio | Once a Wavetable's face has been shown, the fast generated frame of its feedback loop (SW.J2 and CP.4) stays off for the rest of the session. | AQ.1/AQ.2* |
| high | dsp-osc-filter-1 | CPU, audio | Any filter moved by an LFO or envelope is redesigned up to 1.1 times per frame; with look-ahead it is 0.06 to 0.16 (5 Hz: 1.13 to 0.063), so its cost falls to roughly that of a resting filter. | AQ.5* |
| high | graph-1 | CPU, audio | A MIDI track whose Auto Filter uses both LFO and Env Amount keeps computing filter, chorus and reverb after the sound has died away: 1.5 to 2 % of a core per silent track, under 0.1 % once it can sleep. | AQ.8* |
| high | graph-2 | CPU, audio | An Auto Filter with LFO or Env Amount costs about 1.3 to 1.4 % of a core while notes play (est. from 475 ns per frame in the check build); after the fix about 0.1 % (est.). | AQ.5* |
| high | jit-1 | CPU, audio | Same cost as dsp-osc-filter-1: 2-section low pass at 10 Hz 326 ns per frame for one lane and 2344 for 8 voices (check build); look-ahead with double vectors gives about 10-15 and 45-60 (est.). | AQ.5* |
| high | jit-2 | CPU, audio | A Phaser with Feedback inside an instrument costs about 1.3 to 1.6 % of a core per 8 voices even with one held note (est. from 480 ns per frame, check build); after the fix about 0.3 to 0.4 % (est.). | AQ.5* |
| high | modules-at-rest-1 | CPU, audio | The svf filter designs its coefficients from scratch for every sample, voice and channel whenever its cutoff moves along anything but a straight line. | AQ.5* |
| high | new-sleep-12 | CPU, audio | The ring display of a knob driven by an envelope or a voice signal keeps the effect and everything behind it awake for ever. A silent track with an envelope-driven Auto Filter, Chorus and Reverb costs 129 ns/frame (0.6 % of a core) instead of about 0; in the six saved projects of graph-1 it also blocks that fix (1.5 to 2 % of a core each). | AQ.8* |
| high | session-growth-1 | CPU, audio | The voice tap of every face ever shown stays watched until its device is deleted, and a watched tap forces a live Wavetable inside a feedback loop onto its slow path. | AQ.1/AQ.2* |
| high | ui-core-1 | CPU, audio | A face that was bound once keeps its voice tap wanted for the rest of the session, and a wanted tap switches off the audio fast paths of a Wavetable inside a feedback loop. | AQ.1/AQ.2* |
| high | views-circuit-1 | CPU, UI | While any audio track is not monitoring, every parameter change re-lowers the whole project and rebuilds the whole circuit view on the UI thread. | AQ.3 |
| high | views-timeline-1 | CPU, UI | While the transport plays, an open MOS wheel or an opened tuning block requests a frame on every loop turn without repainting anything, so the main loop spins with no wait. | AQ.3 |
| high | views-circuit-3 | crash | A block dragged out of an opened group, or into another circuit area, usually lands at its automatic place instead of where it was dropped; in a very large circuit (about 1,700 blocks) the app can crash. | AQ.7 |
| high | document-1 | data loss | A MIDI control mapping outlives its send or groove target because mappings are only cleaned after structural edits, and the saved project then refuses to load | AQ.4 |
| high | document-2 | data loss | Ungrouping a rack of two or more devices leaves chain links that belong to no group, and the saved project refuses to load | AQ.4 |
| high | document-3 | data loss | The Device view offers Knob Curve on a plugin's exposed knob and the command accepts it, although checks and loader forbid curves on plugins | AQ.4 |
| high | document-4 | data loss | Importing a MIDI file whose track name is not UTF-8 makes the project impossible to save | AQ.4 |
| high | views-panels-3 | data loss | Save Preset on any module or rack in the Device view says 'saved' but writes an empty group: all knob values are missing when the preset is loaded later. The circuit view's Save as Group Preset is right. | AQ.7 |
| high | views-panels-4 | data loss | Ctrl+D or copy/paste of a module in the Device view gives a copy with most knobs missing (the EQ keeps 3 of 34 panel parts); Ctrl+X, Ctrl+V gives an empty, silent module. In the circuit view both work. | AQ.7 |
| high | engine-events-1 | wrong sound | Streamed clips start every arrangement-loop pass with up to about 50 ms of silence, because their disk stream is claimed only at the wrap and the disk thread polls every 50 ms. | AF.0 |
| high | session-growth-3 | wrong sound | Undo after dropping a plugin instrument on a new MIDI track leaves the track silent; the next track you add then makes every later edit unheard until a restart, with no message. | BR22.M |
| medium | dsp-fx-1 | CPU, audio | Every 44.1 kHz audio clip at its own pitch costs 0.047 % of a core while it sounds instead of 0.003 %. In the user's songs that is about 0.05 to 0.25 % now, about 0.7 % with 16 stereo clips at once. | AQ.19* |
| medium | dsp-osc-filter-3 | CPU, audio | A Phaser with Feedback on a track pays about 30 ns of call set-up per channel and frame (check build), about 0.2 % of a core per device in ship (est.), all the time it runs. | AQ.5* |
| medium | engine-block-1 | CPU, audio | One changed project param anywhere makes every running unit copy and re-process all of its own params, four times per 256-frame block while an automation lane moves. | AQ.16* |
| medium | engine-block-2 | CPU, audio | ParallelGate keeps wall times and unit costs per block but compares them with limits scaled to the current block size, so a switch from 256 to 64 frames opens the worker pool at about 10 % serial load instead of 40 %. | AF.0 |
| medium | engine-events-2 | CPU, audio | Freezing an audio track leaves its own clips, warp engines and disk streams included, rendering every block into a slot nobody reads. | AF.0 |
| medium | graph-5 | CPU, audio | Every knob with a cable computes its moving ring for each voice while notes play, even with no panel open: about 8 of Operator's 64 ns/frame per track at 4 voices, 6 ns/frame per knob at 32 voices; near 0 after. | AQ.8* |
| medium | modules-at-rest-2 | CPU, audio | An svf inside a one-sample feedback loop repeats its whole per-call set-up for every sample, about 130 ns for a voice group and 15 to 20 ns for one lane. | AQ.5* |
| medium | modules-at-rest-3 | CPU, audio | Phaser-Flanger and Auto Filter compute the right channel a second time although it equals the left. | AQ.14* |
| medium | document-5 | CPU, UI | With very large tracks each mouse step of dragging a cable's depth or drawing automation rebuilds the Device view: about 1 to 4 ms per step in typical songs and 16 to 30 ms on the user's 2,000-device tracks now, 0.3 to 1.5 ms after (estimates). | AQ.6 |
| medium | dsp-fx-3 | CPU, UI | After a feedback patch once blows up to infinity, that track's meter stays full until the app closes, its cables glow and the window redraws 60 times a second even when stopped: about 4 to 6 % of a core (estimate) instead of 0. | BR22.M |
| medium | ui-core-3 | CPU, UI | While a song plays with the clip view open, the hidden Device view behind it keeps polling its displays and repaints parts of the clip view: estimated 0.6-1.8 % of a core now, 0 after. | AQ.9* |
| medium | ui-core-4 | CPU, UI | While playing, knob rings and ghosts look up thousands of inner cables per frame: estimated 0.65-0.8 % of a core in the user's latest song, about 0 after. Each step of dragging a cable's depth also costs 3-6 ms, under 0.1 ms after. | AQ.6 |
| medium | views-circuit-2 | CPU, UI | With a plugin of thousands of parameters (UVI Workstation: 2,209) every look-up costs about 1.4 ms: several per knob step, at least four per repaint of its automation lane. With the user's usual plugins (2 to 28) at most 0.02 ms each; after: under 0.001 ms. | AQ.6 |
| medium | views-circuit-4 | CPU, UI | While a song plays, the Device view asks 60 times a second about every cable inside the selected track's modules, even when hidden: 0.4 to 0.7 % of a core in the user's songs, about 2 % on a Reverb track; after: under 0.05 %. | AQ.6 |
| medium | views-circuit-5 | CPU, UI | When the clip view covers the Device view, or it is closed, while the song plays, its panels go on polling and repainting what lies over them, and each EQ in it keeps its spectrum running: about 1 % of a core per EQ; after: 0. | AQ.9* |
| medium | views-panels-1 | CPU, UI | While a note sounds, each visible Wavetable module is drawn 4 times per frame, 10 times when one of its knobs is modulated: 0.7 to 1.5 % (2 to 4 %) of a core too much; after the fix one drawing, about 0.25 to 0.5 %. | AQ.6 |
| medium | views-panels-2 | CPU, UI | With the clip editor open over the Device view, the hidden panels go on polling while notes sound and make the piano roll repaint under them: 0.3 to 1.8 % of a core now, 0 after. | AQ.9* |
| medium | views-panels-5 | CPU, UI | Notes that cross a table level (every 5.8 semitones, and each note after a pause) redraw the Wavetable stack and the whole circuit view: 0.2 to 0.45 % of a core, 9 to 15 % at worst with vibrato on a level edge; near 0 after. | AQ.6 |
| medium | views-panels-7 | CPU, UI | While any LFO or envelope modulates anything in the song, every visible panel with a modulated knob redraws all its displays 60 times a second: an estimated 1 to 2.5 % of a core for an open Sampler, 0 after if its own knobs rest. | AQ.6 |
| medium | dsp-fx-5 | CPU, background | While a Stereo Imager or Stereo Image panel is in view and sound plays, its analysis takes about 0.9 % of a core; about 0.35 to 0.4 % after the fix, with the same picture (estimates from a measured 11.9 ms per second). | AQ.6 |
| medium | new-document-io-15 | CPU, background | Every groove or tuning edit makes all frozen renders stale: the render document holds the project's whole groove and tuning lists. Turning any groove's knob or editing any tuning, also one a track does not use, makes every frozen track play live and renders it again; with auto-flatten the CPU load jumps back to that of the whole live project. Renaming a clip does it for its track. | AF.0 |
| medium | session-growth-2 | CPU, background | Scopes, spectra and EQ displays keep analysing after you scroll them away, close the circuit or cover the Device view: about 1.5-2 % of a core in the user's latest song (estimate), 0 after. | AQ.9* |
| medium | session-growth-7 | memory | Every edit that rebuilds a track keeps about 0.1-0.25 MB (estimate) for good, also after opening another project: about 5-8 % of the memory growth seen in the user's long session of 12-21, not most of it. | AQ.17* |
| medium | views-circuit-6 | latency | The first Tab (or cable menu) after the sample library changed freezes the window for roughly 0.3 to 0.7 s with the user's 123,000 samples and keeps 136 MB; each key typed on the Samples tab costs 10 to 25 ms. | AQ.13* |
| medium | new-circuit-20 | crash | A press that commits a typed equation goes on with an element index of the old panel: a deleted control gets the press. Typing a shorter equation into a Math module in the Device view and clicking another control of the same panel instead of pressing Enter can crash the app, or turn the wrong control. Read, not run. | AQ.7 |
| medium | ui-core-2 | crash | The app can crash when you rename a macro of a rack and then press another macro of it without Enter, or ungroup or delete a group inside a rack chain. None of the user's 245 saved projects has such a rack. | AQ.7 |
| medium | document-7 | data loss | After Save As and Collect All and Save, recordings that only a take lane uses stay in the old folder without a warning; delete that folder and those takes are gone. | AQ.7 |
| medium | new-panels-9 | data loss | 'Save Preset' on a rack saves only the empty group of its first chain. A rack saved as a preset in the Device view loses all its chains, devices, macros and mappings; the message says 'Preset saved'. | AQ.7 |
| medium | views-timeline-4 | data loss | If a Transform preview or a held knob is open when recording stops and you then cancel it (Esc), the take just recorded vanishes from the song and undo cannot bring it back; the audio file stays on disk. | BR22.M |
| medium | app-io-2 | wrong sound | A delay plugin that reports no tail (Valhalla Supermassive does here) plays its first echoes late or loses them when the input goes silent before them, also in exports; after Stop, echoes with gaps over 250 ms are cut for every plugin. | BR22.M |
| medium | app-io-3 | wrong sound | Polyverse Wider, the one installed plugin with a mono input, hears only the left channel: what is only on the right of a stereo signal is gone while it is on; a mono signal is not changed. | AQ.13* |
| medium | app-io-6 | wrong sound | Capture MIDI stores the heard note times without removing the track's groove, so the captured clip plays the groove twice. | AQ.20* |
| medium | app-io-7 | wrong sound | Frozen, bounced and flattened tracks ignore the project's feedback-loop oversampling setting. | AF.0 |
| medium | document-8 | wrong sound | On a track with a groove, flattened, bounced or recorded audio is moved by the groove a second time: with 67 % swing a phrase starting on an off-beat plays 59 to 83 ms late, and consolidated slices lose their swing. | BR22.M |
| medium | document-9 | wrong sound | Inserting, duplicating or deleting time moves clips, automation and tempo but not the groove sections, so the bars after the edit play with the wrong groove. | AQ.13* |
| medium | lifetimes-1 | wrong sound | While an audio track has Audio From on Resampling, a plugin on the master (or on that track's group) is bypassed in what you hear and in the export; an Imager with a curve or a Convolution Reverb there turns to garbage. | BR22.M |
| medium | lifetimes-2 | wrong sound | On a track with a Stereo Imager with a drawn curve (or a Convolution Reverb), each structural edit of that track while playing (a device, a cable, a compiled setting) makes a click; your main song has such an Imager on 1 MIDI. | BR22.M |
| medium | numbers-1 | wrong sound | An Envelope switched to Trigger with its default knobs never releases: each note drones at the sustain level until it is stolen or you press panic, and its voice keeps costing CPU. | AQ.13* |
| medium | numbers-2 | wrong sound | With OS set on a Sampler, Convolution Reverb or Imager, or on a group holding one, samples play an octave up per doubling, the reverb is half as long, the Imager acts at twice its frequencies and the Tuner reads an octave low. | BR22.M |
| medium | numbers-3 | wrong sound | When another program (Ableton Live, for example) talks to the Launchkey, its control port sends a note that pqdaw plays: a 16 Hz tone that stays until panic (Ctrl+Shift+Space) or until the port closes. | AQ.15 |
| medium | session-growth-6 | wrong sound | Adding, removing or re-routing any track while playing cuts a hole of about 10 ms into every plugin instrument and drops the reverb and delay tails behind it. | BR22.M |
| medium | app-io-5 | wrong behaviour | With the transport stopped, clicking keys, pads or a preset preview in a plugin's own window is silent, because the engine sleeps after 250 ms; while playing it is silent too for a plugin with a short tail that had gone idle. | BR22.M |
| medium | document-6 | wrong behaviour | Taking the first block out of a Ctrl+G series, or pasting its linked members outside a group, is refused because the copied link keeps its chain flag | AQ.4 |
| medium | dsp-fx-4 | wrong behaviour | After one infinite or not-a-number sample the Stereo Image on that track shows no width and the Phase Scope a flat line until the app restarts or an analysis option changes; the sound itself is fine. | AQ.13* |
| medium | new-images-16 | wrong behaviour | A failed compile or refused publish is never shown: the song keeps playing the old circuit without a message. After an edit the engine cannot compile, everything looks normal but that edit and the ones after it are not heard; 15 tickets of November carry such an error only inside the F12 text. | BR22.M |
| medium | new-images-17 | wrong behaviour | Two audio tracks on Resampling close a feedback loop that the loop check misses. With a second track on Resampling both master copies run sample by sample (model: 88 ns per frame instead of 24); with a plugin on the master the song stops following edits, without a message. | BR22.M |
| medium | new-panels-8 | wrong behaviour | Ctrl+D or copy/paste of a synth in the Device view puts a second synth in series behind the first. Duplicating an instrument module makes the track silent: the copy takes the first synth's sound as if it were notes and its envelope never opens. Pasting a synth on a track that has one does the same. | AQ.7 |
| medium | numbers-4 | wrong behaviour | After a MIDI device is plugged in or out, or Windows lists them in another order, learned knobs stop responding and port settings (off, MPE, bend range) fall back to their defaults. | AQ.15 |
| medium | views-circuit-7 | wrong behaviour | After selecting another track, or reopening the Device view, while the song plays, its automated knobs show their own value and stand still until the next play, stop, locate or edit; the sound is right. | AQ.6 |
| medium | views-panels-10 | wrong behaviour | In an expanded Sampler the waveform editor's playheads, grain dots and 'N live' text stand still while notes play, unless some modulation happens to move. | AQ.6 |
| low | dsp-osc-filter-4 | CPU, audio | An unmodulated Wavetable with one sounding voice reads its table for 8: 15 to 20 ns per frame instead of 4 to 5 (est.), about 0.06 % of a core per oscillator. | AQ.18* |
| low | dsp-osc-filter-5 | CPU, audio | A per-voice filter whose envelope rests at its sustain costs about 4 to 6 ns per frame more than needed, and about 60 ns (check build) inside x8 oversampling; after the fix 0.5 to 5 (est.). | AQ.5* |
| low | engine-events-5 | CPU, audio | A natural-speed clip split or trimmed off the sample grid is resampled: 0.047 % instead of 0.003 % of a core while it sounds. Today that is 1 Warp Off clip and up to 4 Re-Pitch clips in the user's projects. | AQ.19* |
| low | session-growth-9 | CPU, audio | One moving automation lane makes every track redo its parameter work: estimated 0.17 % of a core for 10 tracks, up to 0.9 % with very large racks; about 85 % less after. Only 6 of the user's 245 projects have a moving lane. | AQ.16* |
| low | ui-core-5 | CPU, audio | Every knob moved by a cable costs 4-6 ns per frame for its ring even when nobody looks: 0.03-0.05 % of a core in the user's usual projects, 0.3-0.6 % with 24 such knobs, about 0 after. | AQ.8* |
| low | app-io-10 | CPU, UI | Each right-click on a device's title bar or on empty space in the Device view copies all plugins' parameter lists three times: an estimated 10 to 20 ms before the menu shows now, under 0.5 ms after. | AQ.21* |
| low | app-io-11 | CPU, UI | Every document change, including each step of a knob drag, rebuilds the render document of every frozen track on the UI thread. | AF.0 |
| low | new-ui-kit-6 | CPU, UI | A hidden analyser that let go of its feed asks for a repaint about 15 times a second while another display of its panel is live (part of ui-core-3 and session-growth-2). Small extra repaints of whatever covers the hidden panel while music plays. | AQ.9* |
| low | session-growth-13 | CPU, UI | While recording MIDI the drawing work grows with the take: about 1 % of a core after 1,000 notes, 10-15 % with 36,000 MPE bends (estimates), constant after. A pressure message also stops the drawn note from growing; the clip is right. | AQ.21* |
| low | ui-core-9 | CPU, UI | While you hold the title bar to move the window, the whole window is rebuilt and repainted up to 64-100 times a second (estimate), and meters and playhead stand still until you let go. | AQ.21* |
| low | views-panels-6 | CPU, UI | Each visible LFO shape plot costs about 0.6 % of a core while it runs, only for looking its axis limits up by name; after the fix under 0.02 %. | AQ.6 |
| low | views-timeline-12 | CPU, UI | Each shown automation lane of a device knob costs about 6-20 microseconds per playhead frame in searches through 2,300+ devices: about 0.1 % of a core with the user's one lane, almost nothing after. | AQ.21* |
| low | views-timeline-2 | CPU, UI | While the user records MIDI, the screen rebuilds every note played so far at each playhead step: under 1 % of a core after a minute, 3 to 10 % after ten minutes of busy playing; flat after the fix. | AQ.21* |
| low | views-timeline-3 | CPU, UI | Only while drawing automation freehand (snap off, or Shift): a long stroke costs 10-16 % of a core and 15-25 ms per frame at the end of a slow full-width stroke; about a quarter or less after. | AQ.21* |
| low | views-timeline-7 | CPU, UI | Bending a note, drawing vibrato or dragging a note's end repaints the whole arrangement and overview each frame: about 0.1-0.3 ms (1-2 % of a core) in the user's songs, 0.3-0.5 ms with 64 tracks; near zero after. | AQ.21* |
| low | app-io-12 | CPU, background | A frozen track with a plugin is rendered once more at the first open after its plugin state was saved: an estimated tens of seconds of one core while the track plays live; no render after the fix. | AF.0 |
| low | app-io-9 | CPU, background | At every start the app writes its 12.4 MB plugin list again although nothing changed: an estimated 0.5 to 1.5 s of one core in the background while the first project loads; nothing after the fix. | AQ.21* |
| low | dsp-fx-7 | memory | Each EQ, scope or Stereo Image that was shown once and then deleted leaves a sleeping thread and about 0.5 to 1 MB behind until the app closes; it uses no CPU. | AQ.9* |
| low | session-growth-10 | memory | Every scope, spectrum or EQ display you ever opened keeps its buffers and a sleeping thread until the app closes, also after its device is deleted: 1-5 MB each, no CPU. | AQ.9* |
| low | views-panels-13 | memory | Every scope, EQ or meter display that was shown once keeps its buffers and an idle thread until the app closes: about 9 MB per song opened, 45 MB at most; no CPU. | AQ.9* |
| low | app-io-8 | latency | Dragging the browser's edge stutters: every mouse step writes and flushes the settings file, about 9 ms each (measured with a script of the same file steps); after the fix one write at the end. | VS.0 |
| low | modules-at-rest-7 | latency | Pressing Mute, Phase, Mono, Mid/Side Mode or Channel Mode on a Utility, or Kill on an EQ Three, recompiles the whole track. | AQ.14* |
| low | new-circuit-23 | latency | The node menu sums all row heights from the top for each row it paints or hit-tests. Ctrl+End on the Samples tab with 123,000 rows freezes the window for an estimated 2 to 5 s per paint. | AQ.13* |
| low | new-ui-kit-4 | realtime safety | The silence scan of a long delay walks its whole history whenever its input goes silent, not only after an edit (no task of its own: part of session-growth-11). One audio block gets 0.12-0.25 ms longer per 5 s delay line at the end of a phrase (estimate); a click risk only at 64-128 frame buffers. | AQ.23* |
| low | session-growth-11 | realtime safety | A 5 s delay adds 0.12-0.25 ms to one audio block each time its input goes silent, and 0.14-0.28 ms after an edit of its track (estimates). Inaudible at the user's 512-1024 frame buffers; a click risk at 64-128. | AQ.23* |
| low | app-io-4 | crash | In a saved project whose folder name has a character outside Windows-1252 (a real sharp or flat sign, Greek, Cyrillic), selecting an audio clip ends the app; with a Beats clip every open does. | BR22.M |
| low | lifetimes-4 | crash | Memory corruption or a crash on the audio thread if the same project is opened twice within the first seconds, or a compile fails and is undone, while a JIT build of an affected track runs; very rare. | BR22.M |
| low | lifetimes-5 | crash | If a key is held (or a note hangs) while the audio device restarts, and its track is deleted or another project is opened in the 0.3 to 2 s before sound returns, the first block writes into freed memory. | AQ.10* |
| low | lifetimes-7 | crash | A held live key keeps a raw pointer to its track's Capture MIDI ring, which a collect with the audio stopped frees at once. | AQ.10* |
| low | views-timeline-14 | crash | In theory the piano roll could crash or draw stale curves during a Transform preview on a clip with curves or just-intonation groups; it needs freed memory reused between two previews and was not shown. | AQ.21* |
| low | ui-core-8 | data loss | If the graphics driver resets or is updated while the app is open, it closes without a message and the edits since the last autosave are lost: up to 10 s after the last change, 60 s while editing without a pause. Rare. | AQ.21* |
| low | jit-4 | wrong sound | When all 8 voices of a group are released on the same sample, and that sample is the second of a block, their release can start one block (5 ms) late. | AQ.21* |
| low | new-sleep-13 | wrong sound | Multiband Split, Stereo Imager, Convolution Reverb and Transient Detector fall asleep when only their left input is silent. On an audio track, return or master, a generator patched into only the right side of one of these is not heard at all while the left is silent (rendered: 0 instead of 0.84 and 1.21). | AQ.8* |
| low | session-growth-4 | wrong sound | On a very heavy track, adding a module with latency (a look-ahead limiter) leaves that track late against the others by that latency until the next structural edit. | AQ.21* |
| low | app-io-13 | wrong behaviour | With an ASIO driver that offers a range of buffer sizes, a size chosen in the driver's own panel is ignored: the app opens again at its old size. | AQ.21* |
| low | app-io-14 | wrong behaviour | In 5/8, 7/8 or 9/8 a plugin's synced sequencer or bar-long LFO restarts at the wrong place, because the plugin is told 3/4, 4/4 or 5/4. | AQ.21* |
| low | document-10 | wrong behaviour | A Live set whose tempo jumps, stays flat and changes again later is imported with a ramp instead of the flat stretch: 32 beats last 14.8 s instead of 13.7 s, so audio after them is off; once, at import. | AQ.21* |
| low | engine-block-3 | wrong behaviour | Clicking a note or the tuning circle for a MIDI track that plays nothing keeps the engine awake for good; after 32 such clicks, clicked notes are silent on every track until the audio device is reopened. | AF.0 |
| low | graph-4 | wrong behaviour | Rarely, after adding or removing a device, an oversampled group with a hand-made phase accumulator loses a cable with a false feedback-loop message; the next edit makes it work again. | AQ.13* |
| low | jit-5 | wrong behaviour | If an instrument sends out a Pack of a note signal and a track-level signal directly, the project stops compiling: no further edit on any track is heard until that cable is removed. | AQ.21* |
| low | lifetimes-3 | wrong behaviour | Opening the project that is already open can leave an audio, group or master track on its old objects: its EQ and spectrum displays stay empty, and a new impulse response is not heard until that track is edited. | BR22.M |
| low | new-circuit-21 | wrong behaviour | EQ, Multiband and level-meter displays never report themselves live: SpectrumFeed::setSourceLive has no caller. In the Device view these displays stand still when only audio tracks, returns or the master play; elsewhere they move only because a synth's voices wake every panel. | AQ.9* |
| low | new-circuit-22 | wrong behaviour | A block dragged out of an opened group onto another track's band does nothing and says nothing. The block springs back; the same drag works for a block outside a group, or with several blocks selected. | AQ.13* |
| low | new-panels-10 | wrong behaviour | An opened Sampler's circuit draws a dead waveform editor below its engine block. Opening a Sampler in the circuit shows its editor, root field, slicing row and grain displays again, 116 to 560 units under the engine, over other blocks and without function (found by reading, not seen). | AQ.13* |
| low | new-panels-11 | wrong behaviour | On a lane's page the modulation silhouette of an EQ or filter display shows lane 1. With a lane page open and a modulated band, the translucent moving curve belongs to the first lane while the solid curve is the lane shown. | AQ.13* |
| low | new-sleep-14 | wrong behaviour | Plots and scopes that record an LFO beside audio show the LFO as a flat line while the track is silent. The plot of a Math module that multiplies audio by an LFO on a MIDI track shows the LFO standing at 0 until a note plays, though it is running (by reading, not seen in the app). | AQ.8* |
| low | new-timeline-1 | wrong behaviour | After a new lowest or highest note, the recording overlay leaves the bars already drawn at their old height. While recording MIDI, bars already on screen stay at a wrong height when a new highest or lowest note comes (the first bar is always drawn in the middle), until the take ends or the view scrolls. Picture only. | AQ.21* |
| low | new-timeline-2 | wrong behaviour | An edit from outside during an open Transform preview makes the next preview pile up on the old one or stop working. Turning a mapped hardware knob or a plugin's own knob while the Transform popover is open doubles the notes of an arpeggio or ornament for good, or the preview stops with 'note not found' (Generate with Replace on). | AQ.21* |
| low | new-ui-kit-5 | wrong behaviour | After Save Preset, a click elsewhere leaves the browser's keys dead (no task of its own: part of ui-core-6). Arrows, Enter and typing do nothing in the browser until the open name field is closed with Enter or Esc. | AQ.21* |
| low | new-ui-kit-7 | wrong behaviour | A failed JIT build is reported only to stderr (no task of its own: part of session-growth-12). A track can play in the slow mode at several times its CPU without any message on screen. | AQ.21* |
| low | session-growth-12 | wrong behaviour | If compiling a track fails, it plays on in the slow mode at several times the CPU and nothing on screen says so or advises a restart. It has not happened to the user: 0 errors in 36 reports of 12-21. | AQ.21* |
| low | session-growth-5 | wrong behaviour | Delete a MIDI track or a device and undo it within about 50 ms, or while an earlier edit still compiles: the track plays nothing, or its knobs do nothing, until the next track or cable change. | BR22.M |
| low | ui-core-6 | wrong behaviour | A rename field stays open when you press Ctrl+R and click elsewhere without typing. After Save Preset the same click also leaves the browser's arrows, Enter and typing dead. | AQ.21* |
| low | views-circuit-10 | wrong behaviour | After File > Open with the circuit shown, a group of the new song can appear opened, or blocks sit at the old song's places, where ids coincide; those places are then saved with the new song. | AQ.21* |
| low | views-circuit-11 | wrong behaviour | With 'Keep Circuit Mixers in View' on (off by default and in the user's settings), cancelling a drag with Esc makes the pinned mixers vanish until the view moves. | AQ.21* |
| low | views-circuit-8 | wrong behaviour | Dragging a whole track band by its title in the circuit leaves its Groove block at the old place; only the picture is wrong. | AQ.21* |
| low | views-panels-11 | wrong behaviour | After an Arpeggiator or Drum Sequencer is switched off and on, its panel no longer shows the playing step until the panel is rebuilt (another track selected), in the Device view and in the circuit. | AQ.13* |
| low | views-panels-12 | wrong behaviour | The strips of a Math module with one or two inputs freeze after 2.2 s when its output (and input B) are 0, although input A moves; so does the LFO plot at Depth 0. | BR22.F |
| low | views-panels-8 | wrong behaviour | In a panel embedded in another (the Sampler's Envelope, Filter and LFO; the Phaser's LFO), a Spread drag changes the knob's value, lane ticks are missing, and Shift+Up on an embedded Sampler's pitch jumps an octave instead of the tuning's period. | AQ.13* |
| low | views-panels-9 | wrong behaviour | A saved default preset of a Drum Sequencer, Arpeggiator or engine block is ignored once the browser has shown a device category: the device comes with factory settings. | AQ.7 |
| low | views-timeline-10 | wrong behaviour | After undoing the step that added a selected automation point, Delete and the arrow keys do nothing to the points still selected and only report 'breakpoint not found', until the next edit. | AQ.21* |
| low | views-timeline-11 | wrong behaviour | If a mapped hardware knob, a plugin's window or a finishing recording changes anything while you drag an automation point, the point jumps back and the release does nothing. | AQ.21* |
| low | views-timeline-13 | wrong behaviour | After changing the grid (Ctrl+1 / Ctrl+2) the pinned return and master rows keep the old grid lines until something repaints them; during playback they change in strips. | AQ.21* |
| low | views-timeline-5 | wrong behaviour | After a tuning change, unwarped clips transposed in steps (22 in the current song) keep the old waveform picture until edited or reopened, and a MOS generator drag does not update the arrangement's previews; the sound is right. | AQ.21* |
| low | views-timeline-8 | wrong behaviour | While recording from an MPE or poly-aftertouch keyboard, a held note's bar stops growing at the first pressure or timbre movement; the recorded clip is right. The user's Launchkey sends neither. | AQ.21* |
| low | engine-events-4 | race | Changing the tempo while audio clips play can give one device buffer (10 to 21 ms) of wrong audio from those clips. | AQ.21* |
| low | lifetimes-6 | race | Practically never: replacing the sample of a Complex Sampler during a compile could read a freed object; more likely it only builds one stretcher twice. | AQ.10* |
| low | lifetimes-8 | race | ensureStretch on the compile worker reads the sampler's stretcher bank without a lock or reader slot while the UI thread can replace and free it. | AQ.10* |

## Found while fixing

Not in the readers' lists; all fixed.

- **The window's end wrote into freed memory** (AQ.22): `~CircuitWindows` cleared callbacks of the circuit view that had
  been destroyed a moment before, at every exit of the app and at the end of every view test. At least part of the SIGSEGV
  of `pq_tests_views` that was put down to the NVIDIA driver: under a heap that fills freed memory the two parts tried crashed
  8 of 8 times before the fix; after it the one run again passed. The test programs now fill what they free, so such a bug
  fails in its own test.
- The hidden copies made for Resampling wrote every display's ring a second time (AQ.8).
- A live Math plot repainted its whole panel at every step of a readout (AQ.9).
- A Math number, an LFO plot and a Math plot froze once their value had stood still for half a second (AQ.9).
- A minimised window kept polling its displays (AQ.9).
- An analyser in a panel never woke the window that shows it (AQ.9).
- Six hover texts pointed at strings that no longer existed (AQ.12).
- A Send of a per-voice pack with a track-level channel read one lane as eight (AQ.21).
- A cut in a warped clip: the crossfade over the cut read a list of segments that had just moved in memory, and could come
  out up to 3 dB too loud (AQ.22; found by the freed-memory fill).
- **Nothing that ran at a higher rate ever slept** (AQ.23). A module with its OS above 1x, and a feedback loop through one,
  kept computing in silence. In the 122 saved projects that load, that was the largest cost of a silent song: 3 to 5 % of a
  core in each of the four newest ones, whose Reverbs run at 8x.
- **Echoes were cut off after Stop** (AQ.23, AQ.25). Such a loop, and any echo behind an instrument plugin, never told the
  engine that a tail was in progress: in the first gap longer than 250 ms the whole engine fell asleep, and the rest of the
  echoes came at the next Play. In the test, a delay of 1 s in a group at 8x lost every repeat, from -12 dB on.
- A mono delay whose time moves (chorus, a reverb's modulated tank, any delay in a loop) fetched its samples one by one, and
  the write half of a delay in a loop stored them one by one (AQ.24): the kernels are 1.7 to 1.9 and up to 3 times as fast,
  with the same bits.
- The effects behind a hosted instrument plugin ran in silence, and so did those before a plugin (AQ.25): a sleep segment
  watches values of earlier stages, and a plugin's readers were in its own. The second largest silent cost: 0.4 to 2.4 % of
  a core (interpreted) per such track, in 7 of the 122 projects.
- A voice filter whose cutoff moves at audio rate designed and ran all 8 lanes of its group for one or two notes (AQ.27).
  With up to four voices each voice's next eight frames are designed at once now, and the voices run side by side.

**What still runs in silence.** The same survey (122 of the 194 projects attached to tickets load; the rest are older than
the current format): 95 units in 58 projects ran although nothing sounded, 39 % of a core together in the interpreter. The two
points above were three quarters of it. What is left: an oscillator patched into a feedback loop on a track of its own
(1.4 to 1.7 %, two projects), a free-running LFO (0.05 % per track, 27 projects), envelope followers and filters that an LFO
moves (0.1 % per track).

## Open

By severity, then kind. "Checked": what the second reader made of the first one's claim.

### dsp-osc-filter-2 · medium · CPU, audio · fix: large
- **Effect:** A Wavetable with modulated Warp or Phase distortion costs 306 / 722 / 1486 ns per frame for 1 / 3 / 8 voices; low notes would do with about 130 / 230 / 470 (check build).
- **Where:** `src/meta/src/wavetable.cpp:89`. A Wavetable with modulated Warp, Sync or Phase distortion runs at x16 for every note, although only notes above about 2 kHz need that rate.
- **Fix:** liveSparse in src/dsp/src/kernels_wave_live.cpp: stride from the largest read speed incl. warp and pd slopes x the value stage's spread, limit -100 dBFS. Ring position and fade per lane, re-prime with a crossfade at a change, align the 4-sample delays. First do the Fold-at-rest fix (modules-at-rest).
- **Checked:** corrected: wavetable.cpp:89 ignores pitch and rate. Real kernel, sine table: Bend 1 at 881 Hz -136 dBFS at x4. But pitch x sync <= 400 Hz is unsafe: pulse width + sync 7.5 + pd at 439 Hz gives -97 at x4. Reach: 13 of 393 saved Wavetables run at x16, 32 at x8 (Fold only). A stride per lane works; zero-stuffing measured within -131 dB.
- **Note:** decided by measurement: a large change, and 13 of the 393 saved Wavetables run at x16.

### document-11 · medium · memory
- **Effect:** Every cable edit copies the project's whole wire list, and unlimited undo keeps every copy
- **Where:** `src/document/src/apply.cpp:2644`. Every cable edit copies the project's whole wire list, and unlimited undo keeps every copy
- **Fix:** Use a persistent chunked wire list or one list per track. As a first step, shrink the vector in AddWire and give RemoveWire a bulk run. Measure private bytes after 200 cable edits on a 2026-12-21 session.
- **Checked:** not re-checked
- **Note:** a list in chunks that versions share would do it; after the CPU work.

### dsp-fx-2 · low · CPU, audio · fix: small
- **Effect:** A Sampler in Classic mode with its default loop and 1 to 3 notes costs about 19.5 ns per frame instead of an estimated 5 to 12 (0.02 to 0.07 % of a core per track). Only 35 of the user's 522 Samplers are in that mode.
- **Where:** `src/dsp/src/kernels_sample.cpp:327`. The stock Sampler loops by default, and a looping read always runs the loop-seam loop over all eight lanes, so it never uses the sparse-lane read.
- **Fix:** kernels_sample.cpp run(): per-call pre-test, then Taps::None. Bit-identical only if each playing lane has index-1 >= loopStart (at loopStart the tap before wraps to the loop end) and index+ceil(frames*step)+2 < loopEnd, step >= 0, no reset. Add bench rows with 1 and 3 lanes.
- **Checked:** corrected: Path holds: loop on by default (sampler.cpp:23-24, 50), Taps::Loop chosen whenever a loop exists (kernels_sample.cpp:326-333), sparse read only for Taps::None (:511). But 483 of 522 saved Samplers are One-Shot, where the loop is ignored and the sparse read already runs. Gain is estimated.

### dsp-fx-6 · low · CPU, audio · fix: medium
- **Effect:** Sampler notes more than 13.5 semitones above the root of a 44.1 kHz sample, or any Sampler with a fade, cost about twice as much: an estimated 0.05 to 0.1 % of a core more per group of voices. Rare in the user's projects.
- **Where:** `src/dsp/src/kernels_sample.cpp:703`. Sampler notes read faster than twice the file rate, and notes with any loop crossfade or fade, leave the fast loop for a general one with a non-inlined read per channel and frame over all eight lanes.
- **Fix:** kernels_sample.cpp: the pre-test of dsp-fx-2 also switches the fades off outside their zones; a level template parameter for runSimple and runSparse covers the mips. Add bench rows at rate 2.5 and with a 5 ms fade first.
- **Checked:** confirmed: runSimple needs one entry, level 0, no gain and no loop fade (kernels_sample.cpp:703); fades are judged by the parameter, so the whole note stays on the general loop with the noinline readLevel (:337). Cost not measured: only the code's comment says 2x. 3 of 522 Samplers have a fade in, 5 a transpose, 0 a loop fade.

### dsp-osc-filter-6 · low · CPU, audio · fix: medium
- **Effect:** EQ bands at 0 dB cost the same as active ones: 2.5 ns per stereo band and frame (check build), about 0.02 % of a core for a typical saved project, not 0.3 %.
- **Where:** `src/dsp/src/kernels_svf.cpp:1300`. EQ bands at exactly 0 dB are the identity but still run their recursion.
- **Fix:** src/dsp/src/kernels_svf.cpp:1300 runChain: leave out sections whose coefficients are the identity; restart a band from cleared states when it leaves 0 dB (click-free, the ramp starts at the identity). Low priority.
- **Checked:** confirmed: The gain is a live param, so nothing folds. Measured: no bands 1.7, four flat stereo bands 11.8, four bands at +6 dB 11.5 ns/frame. 77 saved projects with EQ bands hold 178 flat bells and shelves, 2.3 per project.

### engine-events-3 · low · CPU, audio · fix: medium
- **Effect:** A Complex or Complex Pro clip at its original tempo and pitch costs 1.45-1.6 % of a core while it plays; a plain read would cost under 0.05 %. None of the user's saved clips is in that state; imported Live sets can be.
- **Where:** `src/engine/src/clip_player.cpp:2000`. Complex and Tones clips run their full warp engine even when they play at their original tempo and pitch.
- **Fix:** audio_sequence.cpp build(): one slope, constant tempo, no groove, no loop, law rate equal to pitch rate within half a frame over the clip: give it the Warp Off law. Re-Pitch at unity too. complexTracks in test_warp.cpp makes unity clips and must use another BPM.
- **Checked:** corrected: Path holds: startVoice (clip_player.cpp:602) always claims a stretcher, renderComplex (:1958) always runs complexEnsure; copy (:1963) only replaces the last resampler; stretchClip (audio_sequence.cpp:76) has no unity case. Severity lowered: 0 of 23 Complex/Pro/Tones records are at original tempo and pitch.
- **Note:** none of the saved songs has it.

### engine-events-6 · low · CPU, audio · fix: small
- **Effect:** A value cable into an Arpeggiator or Drum Sequencer makes the whole song run in small blocks all the time: 0.4 to 0.9 % of a core more, even if the value never moves. After the fix 0 while it rests. None of the user's projects has one.
- **Where:** `src/engine/src/engine.cpp:408`. One cable into an arpeggiator parameter keeps the whole engine on 64-frame blocks permanently, even when the value does not move, no note is held or the transport is stopped.
- **Fix:** project_program.cpp process(): remember whether a published value changed in the last block; engine.cpp splits only then, in the first block after a swap, and while playing or a stage is busy. The PX.8 test still passes. Price: the first step after a rest is read up to 5.3 ms late.
- **Checked:** confirmed: engine.cpp:406-408 splits whenever publishesBusValues() is true, which only asks whether such a cable exists (project_program.cpp:2413). Deliberate for moving values (PX.md:176-196, test_note_device_playback.cpp:273). PX.md: 733 -> 911 ns per frame. 0 of 245 projects have the cable, 35 have a note device.
- **Note:** 0 of the 245 saved projects.

### graph-3 · low · CPU, audio · fix: medium
- **Effect:** An effect swept by an LFO that restarts on each note, or by a pitch cable, never sleeps between notes: 23 instead of 3 ns/frame for a tremolo, 201 instead of 6 with a filter behind it (1 % of a core).
- **Where:** `src/graph/src/schedule.cpp:1097`. An LFO, sample and hold or counter triggered by a note signal shares the effect's region, which then never sleeps
- **Fix:** schedule.cpp markFreeRunning: a stateful op with no silence rule stops the signal flood and takes its input closure into the always-running region, if that holds only stateless ops and one-word memories (rise, z1). With a follower, delay or filter in the closure leave it as today.
- **Checked:** corrected: schedule.cpp:1097 frees only generators that read no signal. Measured as reported. But all 50 saved LFOs have Retrigger Off. New trigger: BR22.C's pitch cable onto an effect knob (latch, lower.cpp:4089), 2.1 to 10.4 ns/frame. The report's condition would exclude the stock LFO, whose trigger goes through rise (modules.cpp:1383).
- **Note:** none of the saved songs has it.

### graph-6 · low · CPU, audio · fix: medium
- **Effect:** An effect with an automated output, gain or drive knob never sleeps: Multiband 27 instead of 3 ns/frame in silence, EQ and Limiter 12 instead of 3 (0.04 to 0.12 % of a core each).
- **Where:** `src/graph/src/sleep_plan.cpp:282`. An automation lane on a smoothed gain keeps its effect awake for ever, because `curve` never counts as computed from parameters only
- **Fix:** A version counter in dsp::CurveSlot, compared in ImageHost::begin before the paramsUnchanged shortcut (image_host.cpp:1978) and in the resting-unit check (project_program.cpp:2014); a change counts as all params changed. Then computeK may treat curve of parameters as K.
- **Checked:** corrected: computeK (sleep_plan.cpp:282) refuses curve because it has a resource, and gain needs a parameter-only target (:336). Measured. None of the 36 lanes in the saved projects hits it. Comparing the curve's data pointer is not safe: retired data is freed and its address can come back (curve.h:216-245).
- **Note:** none of the saved songs has it.

### graph-7 · low · CPU, audio · fix: small
- **Effect:** Operator, Auto Filter, Wavetable Synth and Delay Tap redo all their knob arithmetic every block though no knob moved: about 1 microsecond per block for Operator, 0.02 % of a core per track; 0 after.
- **Where:** `src/graph/src/schedule.cpp:2782`. One `curve` or tempo read turns off the memo of the whole global Control region, so all parameter maths is redone at every control run
- **Fix:** With graph-6's version counter curve counts as parameter-only and is memoised as it is. For the tempo give its readers an always-run mask in memoMasks instead of refusing the region: the JIT already runs a memo region in parts per mask (codegen.cpp:4191).
- **Checked:** confirmed: memoMasks (schedule.cpp:2770-2823) refuses the whole Control region for one curve or transport.bpm. Measured 0.27, 0.9 and 4.1 us per run for 90, 324 and 1,364 ops (report 0.45, 1.2 to 2.2, 5.6). 64-frame blocks need a moving lane, which 5 of 203 saved projects have.
- **Note:** estimated gain: 0.005 to 0.02 % of a core per track.

### jit-3 · low · CPU, audio · fix: medium
- **Effect:** A volume or gain stage inside a feedback loop of an instrument costs about 31 to 39 ns per frame and 8 voices (check build), where on a track it costs nearly nothing.
- **Where:** `src/jit/src/codegen.cpp:377`. A smoothed gain inside a per-voice feedback loop costs about 27 ns per frame, where a multiply costs under 1.
- **Fix:** src/jit/src/codegen.cpp:375 and :2550: generate the 8-lane gain inline in per-frame regions as the 1-lane form is. Test in tests/jit/test_jit.cpp: calledOps 0 and interpreter == JIT.
- **Checked:** confirmed: codegen.cpp:375 inlineGain needs lanes == 1; :370-374 says voice gains stay calls. Measured, 2 voices: multiply 8.3, one gain 39.6, two gains 68.8; 10 voices 8.3 / 79.2 / 166.7; on a track 2.1 / 2.1 / 4.2. None of the 82 lowered circuits of the user has such a loop.
- **Note:** none of the saved songs has it.

### modules-at-rest-5 · low · CPU, audio
- **Effect:** An Operator runs its three silent operators in full.
- **Where:** `src/document/src/modules.cpp:1700`. An Operator runs its three silent operators in full.
- **Fix:** Put the level in an off-at-zero control that also selects the operator's output and its Phase cable. Test: operation count of the default Operator and its module_cost row.
- **Checked:** not re-checked
- **Note:** 2 of the 245 saved projects have such an Operator.

### modules-at-rest-6 · low · CPU, audio
- **Effect:** The Wavetable Synth runs two LFOs that cannot be heard at its defaults.
- **Where:** `src/document/src/modules.cpp:882`. The Wavetable Synth runs two LFOs that cannot be heard at its defaults.
- **Fix:** Make both Depths off-at-zero and leave LFO 1 at 0 unless the table has several frames. Test: the default module compiles no phasor besides the oscillator's.
- **Checked:** not re-checked
- **Note:** no saved project has a Wavetable Synth at its defaults that plays.

### document-13 · low · CPU, UI · fix: small
- **Effect:** A Math program of many lines that each use the line before several times would hang the app and fill its memory when its panel is made; the user's longest program (123 characters printed) is far from it.
- **Where:** `src/document/src/modules.cpp:3832`. A Math program's face expands the program into one expression, which grows exponentially when lines read an earlier line more than once
- **Fix:** modules.cpp mathPanel: always hand the plot the program's own lines; MathPlot's constructor flattens them itself (mathScriptFlatten, shared nodes). modules.cpp:4806: no single expression when its printed size, counted over shared nodes, is above about 4,096. Test: test_math_expr.cpp, 12 lines with 3 reads each.
- **Checked:** confirmed: mathPanel (modules.cpp:3823-3841) prints the flattened program as a tree though its nodes are shared (math_expr.cpp:626-690, 2050): k reads per line over n lines give k^n text; checkPanel has no length limit and MathPlot parses the text in its constructor (math_plot_element.cpp:170). The report's limit inside mathScriptFlatten would change what long programs plot (math_plot.cpp:550).

### ui-core-7 · low · CPU, UI · fix: small
- **Effect:** With the window minimised while a song plays, meters, playheads and displays are still updated 60 times a second: estimated 0.6-2.7 % of a core now, about 0 after.
- **Where:** `src/app/src/commands.cpp:825`. A minimised window keeps running the 60 Hz readouts, the 10-144 Hz playhead timers and the tree's update although nothing is drawn.
- **Fix:** commands.cpp and ui_tree.cpp: while minimised hold the readout and playhead timers and fire them once on restore; leave one-shot timers running. Autosave has its own SDL timer and is not affected.
- **Checked:** confirmed: commands.cpp:803-835: minimized() changes only the wait (:807) and the draw (:826); updateUi (:297-308, called at :825) runs all timers at every wake. Only the audio side reacts to minimising (shell_app.cpp:896-909).
- **Note:** AQ.9 removed the main part: while minimised nothing is painted or analysed. The timers still run.

### views-circuit-9 · low · CPU, UI · fix: medium
- **Effect:** Every mixer visible in the circuit reads all meters of the song again 60 times a second: under 0.1 % of a core in the user's floating circuit (1 to 3 mixers in view), 3 to 5 % only with about 64 in view; after: one read per tick.
- **Where:** `src/views/src/project_patch/mixer_face.cpp:155`. Each visible mixer face in the circuit reads every level meter and modulation tap of the whole project at every poll.
- **Fix:** src/app/src/project_link.cpp: one read of all tracks per readout tick, shared by mixer faces, strips, cable glow and rings. Worth doing only together with views-circuit-4.
- **Checked:** corrected: Path holds: mixer_face.cpp:155-160 -> project_link.cpp:3562 -> readLevels 3445-3490 reads every level and tap bus per call. Smaller than claimed for the user: taps exist only for modulated controls (a few per song), and the floating circuit folds the other tracks, whose mixers are not polled. Times estimated.

### views-timeline-6 · low · CPU, UI · fix: small
- **Effect:** Dragging a Transform knob, a groove control in the circuit or a clip's fade or gain handle edits the song about twice per frame instead of once: 1.4 ms wasted per frame with 4,000 notes, a few tenths in the user's songs.
- **Where:** `src/views/src/piano_roll/transform_menu.cpp:157`. The Transform popover, the track groove controls and the audio gain and fade handles dispatch a full document change per pointer move instead of per frame.
- **Fix:** Keep the newest value and dispatch it in the widget's onFrame, flush before commit, drop on cancel (transform_menu.cpp, track_groove.cpp, editing.cpp, mos_wheel.cpp). Test in test_transform_menu.cpp: three moves without a frame give one store event.
- **Checked:** confirmed: One dispatch per pointer move: transform_menu.cpp:201-207 -> :157, track_groove.cpp:137 -> groove_layer.cpp:76, editing.cpp:1064-1131 (twice past a clip edge). The loop pumps events twice per frame. groove_strip.cpp:642 and roll_live.cpp:100 already flush per frame. The MOS circle does the same (mos_wheel.cpp:337).
- **Note:** left on purpose: the window loop handles a mouse move about twice per frame, so every drag does its work twice. Holding a move back until the next frame would halve all drags, but thin out freehand strokes and paint gestures.

### session-growth-8 · low · memory · fix: medium
- **Effect:** Each cable edit keeps a full copy of the project's cable list for undo: 0.56 MB per step in the user's latest song, 0.84 MB when a cable is added; 100-200 such edits are 60-170 MB.
- **Where:** `src/document/src/apply.cpp:2574`. Every edit that touches a cable stores a full copy of the project's wire list in the undo history.
- **Fix:** apply.cpp AddWire: reserve(n + 1) first (one line, a third less). Then, as its own task, a chunked immutable list like NoteSeq (note_seq.h:5-16) for WireList, which is used 92 times in 26 files.
- **Checked:** confirmed: apply.cpp:2577-2711 copies Project::wires; sizeof(Wire) is 152 B x 3,684 wires. document-11 is the more exact description: AddWire (:2623-2626) copies, then inserts, and the capacity grown by 1.5 stays in the snapshot. A gesture keeps one copy (store.cpp:83-95); note and parameter edits share the list. Unlimited undo is a SPEC decision.
- **Note:** the same cause as document-11.

### document-12 · low · latency · fix: medium
- **Effect:** Grouping, ungrouping or pasting many devices repeats the same checks once per device: a pause of a few to some tens of milliseconds per key press on big tracks (estimate).
- **Where:** `src/document/src/apply.cpp:2544`. Step-built edits run the full apply with all finish passes and a whole-track check for every single command, then the dispatch repeats the batch
- **Fix:** Steps::add / Scratch::push: applyAny without finishCommand, finish once (as applyAll, apply.cpp:3551); check only the added device in AddDevice, nothing for a move inside a track, the device and all its members in SetDeviceGroup. Test: same documents as today, one finish pass per edit.
- **Checked:** corrected: Steps::add (edit_paths.cpp:24-31) and Scratch::push (edit_common.h:151-158) run finishCommand per command; AddDevice, MoveDevice and SetDeviceGroup check the whole track (apply.cpp:2219, 2269, 2544); Ctrl+G adds two wireStates. Corrected: that is plan + planWires, not a whole lowering; nothing was timed; checking only 'the device and its ancestors' would miss how deep its members get.

### document-14 · low · latency · fix: small
- **Effect:** Importing a big Live set with missing samples searches its Samples folder again for every clip and adds devices one by one, so the window freezes longer than needed; opening the user's biggest project costs about 25 to 40 ms extra (estimate).
- **Where:** `src/document/src/als_import.cpp:693`. The Live import searches the Samples folder again for every clip of a missing sample and adds cables one by one, and the loader compares every wire with all earlier ones
- **Fix:** als_import.cpp: a table keyed by path that keeps misses, takeAll through detail::applyAll (apply.cpp:3551). serialize.cpp: a hash map of devices and a hash set of cable ends, as addWiresRun has (apply.cpp:2940-2999). Test: three clips of one missing file = one folder walk.
- **Checked:** confirmed: als_import.cpp:692-707 calls findSample (:461-479, a recursive folder walk) before its table and forgets misses; takeAll (:550-554) applies each command alone; all on the UI thread (views/src/als_import.cpp:36-70). Loader: two findDevice scans and a compare with all earlier cables per cable (serialize.cpp:4283-4307): 4,487 cables = 10 M compares. Nothing was timed.

### engine-block-4 · low · latency · fix: small
- **Effect:** When the engine spreads over several cores, the helpers go to sleep between the blocks of one device buffer: about 18 us per 1024-frame buffer (0.1 %). It needs 40 % engine load; the user's tickets show 20 % at most.
- **Where:** `src/engine/src/project_program.cpp:2432`. The signal that more engine blocks follow in the same device callback is never true in the app, so workers park and are woken again after every engine block.
- **Fix:** A trailing bool more = false in AudioBlock, set by BlockAdapter (direct loop and FIFO) and by Engine::process's split loop, OR-ed in at project_program.cpp:2432. Test: count parks per callback through a BlockAdapter.
- **Checked:** confirmed: The flag is off + n < block.frames (project_program.cpp:2432), but BlockAdapter (block_adapter.cpp:43-52) and the split loop (engine.cpp:418-441) call once per block, so it is never true in the app, against audio_workers.h:38-41. The paced bench passes 1024 frames in one call and hid it. 6 us per gap from MT-measure.md (7 threads).

### modules-at-rest-4 · low · wrong sound
- **Effect:** With Stereo Phase or Spin on, the Auto Filter's right channel sweeps a different range than the left once the left reaches the end of the Frequency knob.
- **Where:** `src/document/src/modules.cpp:2975`. With Stereo Phase or Spin on, the Auto Filter's right channel sweeps a different range than the left once the left reaches the end of the Frequency knob.
- **Fix:** Let this one Depth cable carry both LFO channels (option C of Q?-FD.2-a), so the Frequency curve maps and clamps each channel and the band filters both; the separate Filter R and its formula go away. Test: the FX.1b case at 5 kHz and 40 Hz, the right channel's cutoff against the knob's law.
- **Checked:** not re-checked
- **Note:** listed, not planned: a matter of taste how the right channel meets the knob's end.

### new-filters-18 · low · wrong sound
- **Effect:** The filter clicks when a low-pass or band-pass cutoff crosses 76 Hz (611 Hz inside x8 oversampling). Sweeping a low pass through 76 Hz makes a small click at each crossing: -63 dB of the output peak, against -135 dB elsewhere (60 Hz sine, 24 dB low pass, rendered with the real engine).
- **Fix:** Lines :18 and :482 switch designs abruptly (cBp jumps 0 to 0.0079). Blend g, k, cHp, cBp, cLp from bilinear to matched with a smoothstep over 0.01 to 0.02 rad, scalar and vector. Needed first for the look-ahead segments.
- **Checked:** found by the re-check
- **Note:** left on purpose: the click is at -63 dB, inaudible.

### new-filters-19 · low · wrong sound
- **Effect:** Wavetable: Fold and Drive both high alias at the automatic x8 oversampling. With Fold and Drive full and one of them modulated, a 439 Hz note has aliases at -56 dBFS (x16: -91) where the spec asks for -100. No saved project uses this combination.
- **Fix:** :89 returns 8 for the whole value stage. Return 16 when Fold and Drive are both above 0 and one is live. Add a fold + drive row to aliasCases in tests/dsp/test_wave_live.cpp (today only one at a time).
- **Checked:** found by the re-check
- **Note:** left on purpose: aliases at -56 dBFS with both knobs full; x16 would double the cost. No saved project uses it.

### numbers-5 · low · wrong sound · fix: small
- **Effect:** Far into a long song a tempo-synced LFO moves in tiny steps: at bar 322 a 1/16 sine is off by about -61 dB, audible at most on fast shapes.
- **Where:** `src/engine/src/image_host.cpp:1798`. Synced LFOs move in steps far into a song, because the song position reaches them as float32 beats.
- **Fix:** Give the LFO its own engine source (whole beats and fraction, or the beat modulo 192) in image_host.cpp and modules.cpp:1391, and leave transport.beat as it is. Test: a 1/16 LFO at bar 2 and bar 1300 nulls below -80 dB.
- **Checked:** confirmed: This was numbers-4 when the batch was made. image_host.cpp:1768-1804 stores the double beat as float32: at beat 1284 one step is 1.2e-4 beat = 2.9 frames at 120 BPM. The beat itself must not be wrapped: scope, spectrogram, tuner, band wave and the LFO's Spin read it as the song position.
- **Note:** left on purpose: -61 dB at bar 322, inaudible.

### numbers-6 · low · wrong sound
- **Effect:** Synced LFOs move in steps far into a song, because the song position reaches them as float32 beats.
- **Where:** `src/engine/src/image_host.cpp:217`. The "Last Voice" reducer gives 0 from the start of the engine block until a new note begins, although an older note still sounds.
- **Fix:** Take the fraction in double in the host, or hand out the beat modulo 192; both cost no audio CPU. Spin above 0 needs the unwrapped beat or its own accumulator. Test: a 1/16 LFO at bar 2 and at bar 1300 must null below -80 dB.
- **Checked:** not re-checked
- **Note:** the same cause as numbers-5.

### new-audio-paths-3 · low · wrong behaviour
- **Effect:** A tempo step or time signature change while playing silences Complex clips; a tempo drag mutes them for its whole length. Changing the tempo or the time signature while playing makes Complex and Complex Pro clips drop out for up to 0.1 s per step, and for the whole length of a tempo drag. The user has 16 such clip records, and no project with a second signature.
- **Fix:** timeline.cpp swapTempo (439-456): skip releaseAll and seek when the tempo points are the same (signature edits); for a real tempo change keep the Complex voice until its successor is primed, as slotSetImage's handOver does, together with engine-events-4.
- **Checked:** found by the re-check
- **Note:** half fixed (AQ.21): a time signature change leaves the clips playing, and a tempo change takes the map and its clips in one block. Open: a tempo drag still mutes Complex clips for up to 0.1 s per step; the old voice would need a clock of its own.

### views-timeline-9 · low · wrong behaviour · fix: medium
- **Effect:** On a track with an enabled groove, an automation point is drawn where it was written but plays where the groove moves it: with a triplet swing an off-beat point sounds a sixth of a beat after its picture.
- **Where:** `src/views/src/arrangement/automation_paint.cpp:118`. Automation envelopes on a grooved track are drawn at written positions while the lane plays through the groove, unlike the notes and audio on the same row.
- **Fix:** Put the row's automation warp in AutomationBand and map ticks with it in paint, tiles, picking, drags, snapping and damage, splitting segments at warp knots. Or record 'automation is shown at written ticks' in QUESTIONS. Ask the user which; note-preview bends should follow the same choice.
- **Checked:** confirmed: Paint, tiles and picking use the plain axis (automation_paint.cpp:118, 167, 229; automation_tiles.cpp:106-111); the engine warps lanes (timeline.cpp:1459), on by default (model.h:118). No view uses automationWarp. Notes and audio on the row are drawn as played. Q?-GR.13-a and GR.14-a do not name automation.
- **Note:** a question for the user: draw automation on a grooved track where it was written (as now) or where it plays.
