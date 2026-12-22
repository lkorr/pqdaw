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
  muted: 20 s, cost >= 0.5 %. Any track: 2 min untouched, cost >= 2 %. Project over 40 %: dearest first, 15 s untouched, until
  under 30 % (hysteresis: no flapping). Cost = the track's own measured cost while live, smoothed.
- Touched = an edit that changes its freeze key, or selecting it / opening its devices, clip or circuit (wakes BEFORE the edit).
- Change-over both ways in playback: live and render run together, equal-gain crossfade ~20 ms, sample-aligned. Waking: the
  live side chases held notes and runs hidden first; the render's tail rings out while the live one fades in.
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

## Tasks
- AF.0 Findings 1-6 (they also hit the manual Freeze), each with a test.
- AF.1 Cost per track from the unit costs; the "depends on the song position only" and "who reads it" analyses, with tests per case.
- AF.2 Link state + sleep / wake with crossfade; muted tracks. Null tests: asleep vs live, wake mid-note, mid-tail, at the loop
  seam, after locate, tempo change; RtScope; chaos pool.
- AF.3 The policy (thresholds, project load, hysteresis, disk limit), Preferences, meter tooltip.
- AF.4 Live check on the user's ticket songs (bars with notes), before / after CPU, disk used; then the default is switched on.
