# AF · Auto-flatten: trade disk space for CPU (user, 2026-12-22)

What the user asked for: tracks that cost much CPU and are left alone are rendered in the background, beside the audio
thread, and play their render; the change-over is a crossfade nobody hears; touching the track makes it live again. All
invisible. A switch in Preferences (off when disk space matters); only for tracks that really cost CPU, or when the whole
project gets heavy, then the dearest first. Not only muted tracks. Thresholds: ours to set, adjustable in Preferences.
Random things (sample and hold, noise, free LFOs) are the exception.

Base: Freeze (FZ.1–FZ.4: lowering of a frozen track, render document and key, freeze_service, cache/freeze). Auto-flatten is
a state of the playback link, NOT of the document: no undo step, no refusal of edits, nothing saved, no snowflake.

## Rules
- Candidate: a MIDI or audio track, not armed, not monitored, no live input, not frozen by hand, and its output depends on
  the song position only. Found from the signal graph, not from a list of modules: an atom whose state is free-running
  (noise, unsynced phase never reset by a note, random) in what reaches the output makes it live-only. Such a track may still
  sleep while MUTED (only its meters come from the render); unmuted it goes live.
- It keeps running live while something reads its inside: a cable, sidechain or tap to another track, an open scope or
  display, its device chain or circuit open. (Groups, returns, master: always live; later task if worth it.)
- "Reads its inside" means taps inside a unit (UnitImage::signalTaps), scopes, cables, sidechains. A tap on the track's `out`
  BUS (after fader, mute, solo: meters, the visualizer window VS.1) does NOT keep it awake: the render goes in before the
  mixer and fills the same bus. AF.2 guarantees: same `out` bus, same latency (busLatency_), also during the change-over.
- When (defaults; 1 core = 100 %, the unit the CPU meter uses must be checked first and the same one used):
  muted: 3 s (CP.6; silenced by a solo 20 s), cost >= 0.15 %. A heard track: cost >= 0.3 %, once it has PLAYED untouched for
  1.5 times the audio there is to render, 30 s at least (CP.11, below). Project over 40 %: most CPU per MB first, 15 s untouched, until
  under 30 % (hysteresis: no flapping). Cost = the track's own measured cost while live: `TrackCost::steady` (without what preemption adds).
- Touched = an edit that changes its freeze key, or selecting it / opening its devices, clip or circuit (wakes BEFORE the edit).
- Change-over both ways in playback: live and render run together, sample-aligned (see "How AF.2 changes over"). Waking: the
  live side chases held notes and runs hidden first.
- Loop: the render must carry the tail over the loop's seam as live playback does (EX.1 second lap).
- Renders: below-normal threads, at most one at a time while playing, cancelled by an edit; disk stream, never a load on the
  audio thread; float32 at the project rate. Disk limit 2 GB, least recently used goes first; low free disk space: stop.
- CPU meter tooltip: also the figure with every track awake.
- Preferences > Audio: "Flatten heavy tracks in the background" on / off, the two thresholds, the disk limit, space used, Clear.
  Off until AF.4 has passed its live check, then on by default.

## Findings to fix first (audit session, 2026-12-22, lines at f140e1e57; 1, 3, 4 confirmed in the code, 2 in part)
1. freeze_service.cpp ~315: the render document drops `Project::loopOversample` (renders at the default). Copy it; a test
   that every project field the lowering reads is copied.
2. Streamed files (> 32 MiB decoded, 87 s stereo): nothing reads ahead at a loop wrap (`ClipPlayer::cue` prepares Complex
   clips only; the disk thread polls every 50 ms when quiet): up to ~50 ms of silence per lap (computed, not heard).
3. A frozen AUDIO track's own clips are still rendered into a slot nobody reads (project_link_audio.cpp `forEachAudio`).
4. Unit costs exist (`U.cost`, ewma in project_program.cpp ~2380) but are ticks per BLOCK, blocks being 64 or 256 frames:
   store per frame. The parallel gate compares them with limits of another block length (parallel_gate.h).
5. (not cross-checked) Every document change compares every frozen track's render document on the UI thread, 0.4-0.9 ms each.
6. (not cross-checked) The key holds the plugin state file's name, which saving changes: rendered again at the next open.
Others, not cross-checked, for BR22.D: one moving lane makes every unit redo its parameters (project_program.cpp 2024-2057,
2223); an inf at a track's output pins its meter (369); modulation ring taps run unseen (lower.cpp 4117, 4176); rings poll
~1,250 cables at 60 Hz (project_link.cpp 3504, est. 0.6 %); tempo published before clips (project_link.cpp 1707); Capture
MIDI keeps the groove, so it is applied twice (project_link_input.cpp 592-657).

## What AF.1 decides and found (2026-12-22)
Code: `graph::songPosition` (rules in song_position.h), `ProjectLink::readTrackAwake` / `readTrackCosts`. That what may sleep
repeats is tested on songs built in tests/app/test_track_awake.cpp; the "AF.1 survey" there goes over the user's songs, by hand
(`PQ_AF_SURVEY=1`), since tickets move and their songs' recordings go.
- Not proven = stays live. Muted or not is not looked at: a muted track is judged as if it were heard (its `why` says why it
  must not be unmuted into a render; AF.2 may still let it sleep while muted).
- Plugins are never eligible. Neither VST3 nor CLAP has a way for a plugin to promise that the same notes give the same
  output, and most synths have free LFOs or drifting oscillators. Comparing two renders is no proof about the third: a free LFO
  that happens to be turned down passes until somebody automates it up.
- State carried over laps. An oscillator that only a note or a bar line resets needs that reset in every lap (`NoReset`
  otherwise). A feedback loop must provably fade. Its tail may still span laps: `TrackAwake::settle` is a safe bound in
  seconds, often far too long (736 s for the network below). Don't use it as a pre-roll: **AF.2 renders laps until two that
  follow each other agree to -60 dB (CP.10: over the lap, and to -40 dB in every 50 ms), and leaves the track live if they don't within a limit**. One second lap is not
  enough: on that song lap 2 differs from lap 8 by -40 dB. A track nobody hears gets lap 2 where no two agree (CP.6a): only its
  meters play it, and it goes live when it is heard again.
- Before the first note or bar line after a start, a phase shows what the last run left: change over after it, not before.
- `ProjectLink::setInsideShown` is wired (AF.2) to the open circuit views (in place, floating, rows, device strip): an opened
  group on screen counts, a closed block does not (its displays do, through their taps).
- CP.13a (changed: the rings that draw modulation on knobs did not count): a control on screen that a cable moves counts, and so
  does the panel of an arpeggiator or a drum sequencer. They have no tap that somebody registers with, and asleep they stood
  still on a panel that was neither the selected track's nor in an opened group. Only what lies in the visible part of a panel
  counts, for as long as it moves (its value changed in the last 10 s) and once it was there for 0.25 s: most cables bring a
  value that never moves, and a page of still knobs must not keep a song awake. The light on cables does not count: a page of
  a circuit shows the cables of many tracks. (`Face::tellShown` → `ViewContext::liveShown` → `liveTracksShown`.)
  Two limits: a value that stands still for more than 10 s while its track is awake stops counting, so the track may fall asleep;
  the ring then stands still where the value would move again, until it was out of sight for half a second. And slow scrolling
  past panels can wake their tracks one after another, each for half a minute or longer.

The survey (rerun 2026-12-22 evening; `fast` build, JIT code optimised, PC in use): 20 songs of bug_reports (40 older states
of the same songs left out, 5 are silent where their clips are and are not counted), 31 tracks, 45.5 % of a core together.
The first run's figures (97 % for one track, 121 % together) were wrong: its loop ran the engine without the DenormalGuard
every audio thread has, so decaying delays computed subnormals at 4 to 5 times the cost. The reasons did not depend on it.
May sleep: 24 tracks, 60 % of the cost. One song decides that: 12-16_17-10-24 is 21.1 of the 45.5 %. Without it: 23 tracks,
26 % of the rest. Only two eligible tracks cost more than 1 % (21.1 and 3.2 %).
| reason | tracks | share of the cost | only obstacle |
|---|---|---|---|
| free phase (global LFO, Phase Accumulator) | 3 | 36.5 % | 1 track, 9.6 % |
| feedback not proven to fade | 3 | 28.7 % | 1 track, 1.8 % |
| shares a program with another track | 2 | 1.7 % | 1 track, 0.8 % |
| sidechain to another track | 1 | 0.8 % | 0 |
| noise per voice | 1 | 0.1 % | 1 track, 0.1 % |
| plugin, noise, fed by such a track, muted and refused | 0 (a plugin only in a silent song) | 0 | 0 |

Dearest: 21.1 % 12-16_17-10-24 (Delay Tap network: may sleep), 9.3 % 12-17_23-52-58 (Reverb: free LFO, and its tank is not
proven while the LFO moves it), 4.4 % 12-21_22-47-37 (a free Phase Accumulator), 3.2 % 12-15_17-40-21 (may), 3.0 %
12-22_17-23-18 (free phase, feedback), 0.8 % 12-20_21-32-26 (may), 0.8 % 12-06_12-07-47 (Delay Tap: not proven), then all
under 0.5 %.
Checked by rendering: every track that may sleep and sounds there gave the same samples (difference 0) in two runs with
another history; the two free phases differed by 0 and -13 dB.

## How AF.2 changes over (approved 2026-12-22)
- The track's program unit gets a second image, the **understudy**: a clip player with the render, then the same mixer on the
  same params, writing the same buses. Asleep, only it runs. The live image stays loaded (its memory is the price of waking
  without a compile); its state is cleared off the audio thread once the track sleeps. What waking gives back: the render's
  stream, its slot, the understudy. The render keeps the track's latency, so no compensation plan changes.
- **Falling asleep**: both run, the live one is heard, and they are compared at the buses. Only after they agreed below -60 dB
  for a stretch that sounds does a ~20 ms fade go over. No agreement within a limit: the track stays live, with the reason.
  Every eligible track is measured like that. Only a muted track that is not eligible skips it (nothing of it is heard).
- **Waking, changed rule** (was: "the render's tail rings out while the live one fades in"). A tail cannot be taken out of a
  render, and a live side started from nothing lacks the tails of what sounded before. So the live side runs hidden until it
  agrees with the render, and only then ~20 ms go over:
  - calm (selecting, opening a clip, devices or circuit, a display that begins to read): waits for the agreement, up to 10 s.
    It must last as long as the track remembers (1 to 4 s): between two echoes both sides agree although one is still missing.
    From the moment the live side runs hidden, the track's displays read IT, so nothing on screen stands still.
  - urgent (an edit, unmuting a track that is not eligible, leaving the loop the render was made for): ~50 ms hidden, then a
    fade of ~300 ms, or of 20 ms if they agree already. An edit during a calm wait makes it urgent.
  - a live note: arming, monitoring or taking the MIDI target wakes the track beforehand, before any key. A key that comes
    during the wait still plays at once and at full level: the change-over then takes 5 ms.
- A disk that falls behind: the audio thread sees how much of the render is loaded ahead (a full ring: 4 s at 48 kHz). Under
  0.75 s for 0.1 s it starts an urgent wake itself, which takes 0.35 s: no gap. A gap is left only where nothing was loaded to
  begin with: a locate while playing, past the file's first 2.7 s, until the disk's first read (as with any long audio clip).
  Only renders above 32 MiB (87 s of 48 kHz stereo) are streamed at all.
- The urgent fade must not dip. What both sides share is coherent (equal gain keeps it level), a held note whose oscillators
  stand at other phases is not (equal gain loses 3 dB in the middle). The two were measured while the live side ran hidden, so
  the law follows their correlation r: gains (1-g) and g, divided by sqrt((1-g)^2 + g^2 + 2 r g (1-g)).
- What an urgent wake costs in sound (song 12-16_17-10-24, a delay network that rings for 10 s): the fade itself is level, but
  the echoes of what was played before the edit are missing: about 6 dB below the live track 1 to 2 s after it, 1 dB from 4 s
  on, the same to -47 dB after 8 to 12 s, to -98 dB after 12 to 16 s. This is the design (user, 2026-12-22: it is like
  starting playback in the middle of a song): tracks with long echoes may sleep, no catch-up, no snapshots. What stays
  required: no click, no gap, a calm wake when the track is selected first, and AF.3 keeps selected and recently edited
  tracks awake. The fade is started in one place (`project_understudy.inl`, `runUnderstudy`, phase Hidden).
- AF.4's listening check on that song includes an edit WITHOUT selecting the track first (a mapped knob, an undo).
- Many at once (tempo change, undo, loop change): no render runs meanwhile; the edited track goes first, calm ones wait their
  turn when the audio thread would run over.

## What AF.3 decided (2026-12-23)
- Unit: a track's cost and the CPU meter are both "% of one core", but costs are summed over the threads and the meter is the
  callback's wall time. Checked on one thread (test "one unit"). With a worker pool the project rule takes the share the meter
  shows of the sum. The track rules use the cost itself.
- The project rule decides by the load with every track awake (meter + what the sleepers save): over 40 % on, under 30 %
  (three quarters) off; while on, tracks go until what still runs is under 30 %. A track woken by hand sleeps again after 15 s.
- In a busy project a track under 0.2 % is left alone.
- Back-off: a failure, or woken within 60 s of falling asleep: 2 min, then double, 32 min at most. An edit forgets it.
- The renders have one folder for all projects, apart from Freeze's: whether an undo step or another song needs a manual
  render cannot be told from its file. Named by their keys, so an undo finds the old render again.
- A cable from another track into a block keeps BOTH tracks live, and before anything is rendered (StayLive::Reads for the
  one that hears, also in a dynamic EQ band's sidechain): asleep nobody would read what the other puts out for it, so the
  other's program would be another one. It used to be found out only after the render, at every try.
- A mapped knob and an undo are edits; turning an automated knob is a touch too. Faders, mute, solo, colour are not.

## CP.11: when a render is worth it (2026-12-24)
A fixed 2 % after 2 minutes asked the wrong question. A render costs what the track costs, for as long as the audio it renders,
so it has paid for itself once the track slept for about that long, whether the track costs 0.5 or 5 %. What the percentage has
to be worth is the memory: the live version stays loaded as well.
- Time: played (not stopped) untouched for 1.5 times the audio to render, 30 s at least. With a loop that is 3 laps, or as many
  as the track's last render took; without one the song from its start to the track's last clip. Nothing is to be rendered when
  the last render still holds (the track was only looked at): 30 s.
- Cost: from 0.3 % on (muted 0.15 %), and 1 % for every 16 MB the recording keeps in memory. Preferences sets the 0.3 %; the
  other two follow it.
- Together: 64 MB of recordings per project, the most CPU per MB first. In a busy project (over 40 %) CPU is what is short: only
  the sum counts, up to 256 MB.
- Another loop begins the time anew, also for what slept: it is not rendered at once for a loop nobody has played yet.
- Working on a track: from the second edit in a row that wakes it before the sleep was worth its render (a minute, or the
  audio rendered for it), every wait is twice as long as before, 8 times at most. A sleep that was worth it ends that.
- No gate by load: renders run at low priority, one at a time; pausing them by load would hold up Freeze as well (CP.6).

| Recording (stereo, 48 kHz) | Memory | Cost needed | Asked after |
|---|---|---|---|
| a loop of 3.3 s | 1.3 MB | 0.3 % | 30 s |
| a loop of 30 s | 11.5 MB | 0.7 % | 2:15 min |
| a loop of 80 s | 31 MB | 1.9 % | 6 min |
| a song of 4 min (streamed: over 87 s) | 2.6 MB, 92 MB of disk | 0.3 % | 6 min |

## Tasks
- AF.0 Findings 1-6 (they also hit the manual Freeze), each with a test.
- AF.1 Cost per track from the unit costs; the "depends on the song position only" and "who reads it" analyses, with tests per case.
- AF.2 Link state + sleep / wake with crossfade; muted tracks. Null tests: asleep vs live, wake mid-note, mid-tail, at the loop
  seam, after locate, tempo change; RtScope; chaos pool.
- AF.3 The policy (thresholds, project load, hysteresis, disk limit), Preferences, meter tooltip.
- AF.4 Live check on the user's ticket songs (bars with notes), before / after CPU, disk used; then the default is switched on.
