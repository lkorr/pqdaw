# VS · Visualizer window: every track's sound in one picture, EQ painting, multiband compression in 3D (user, 2026-12-22)

What the user asked for: a floating window like the groove window that shows every track / group separately in one stereo
image and one spectrogram; highlight a region and read which tracks are in it; fix it right there: paint EQ on the
spectrogram, set multiband compression on the waterfall. And PQ Meter's newest stutter / CPU / waterfall fixes ported.

User decisions (2026-12-22):
- Sources = the top-level groups and ungrouped tracks, one colour each; soloing a group shows its members instead.
- A click or highlight on the spectrogram moves the START MARKER (as a click in an empty lane does: `ViewContext::placeStart`);
  it never moves running playback. Space twice plays from there.
- No "clashes" button.
- EQ painting on the one source that is shown: line mode (a static band over the whole song) and brush mode (automation).
  A large soft brush = ONE band whose gain follows a raised cosine, Q from the brush height.
- Multiband compressor: thresholds are planes in the waterfall's 3D space, one per band, dragged up and down; its settings
  above the plot. Also usable from the spectrogram, always over the whole song: no automation of the compressor here.
  The look of the 3D view is ours to design.
- Beside it, as an experiment, a SPECTRAL compressor: threshold, ratio, attack, release … each a line over frequency, drawn in a
  2D editor; the waterfall shows what it does to the sound. Both compressors get built so they can be compared. This and the
  waterfall matter less than VS.1 – VS.5, but must look good.

## Rules for every task
- One analysis per source feeds both views (no second FFT for the second view). Window closed: zero cost (no tap reader).
- Reuse: `FloatingWindow`, `FreqAxis`, `ui::colormap`, camera3d, the analyser option sheet, `module:eq` ops, the Compressor's
  blocks, the `crossover` atom. A shared piece is moved to a header both use, never copied.
- The group is the only container; the EQ and the compressor are ordinary modules in the track's chain, found by a role
  setting, never by name.
- Percentages are plain POWER shares (the picture's tilt as a weight was tried: it changes little and shrinks the bass), measured before the master's (or the soloed group's own) devices. Returns are sources too.

## VS.0 Port PQ Meter's working tree (independent; first)
Source, READ ONLY: `C:\Users\Luke\Desktop\programming\pq meter` (uncommitted: `git diff`, new files `src/dsp/scroll_servo.h`,
`src/modules/waterfall_gl.{h,cpp}`, `tools/waterfall_probe.cpp`, `tools/dsp_bench.cpp`; last commits 1.0.19 – 1.0.21).
- `dsp::ScrollServo` (constant scroll speed a margin behind the newest sample, controls the margin's minimum) for the
  Spectrogram, the Waterfall and the Stereo Spectrogram, replacing today's servo / sub-slice phase. `FrameClock` only if our
  frame pacer does not already hand out refresh-aligned times.
- Waterfall slices placed by their stream position, never by index.
- Waterfall on the GPU: the height field a texture (one row per slice, uploaded once), the mesh made in the vertex shader,
  every slice drawn, colour and light per pixel, antialiased, painter's order from the axis depth. In our Vulkan renderer: an
  offscreen multisampled target that comes back as a texture, WITH a depth buffer (VS.7 puts planes into it). Faces stay
  usable on the canvas, in panels and in goldens (offscreen renderer).
- The Spectrum's analysis step capped at ~240 a second. The 50 Hz "Log (soft lows)" axis is already here (BR.P).
- Main-loop part: check whether our UI thread writes files or scans folders (autosave, library, presets); move what it does.
- Measure before / after: UI-thread ms per frame, frame intervals p50 / p99 / late frames with 1 and 4 waterfalls, GPU ms.

## VS.1 Sources: live taps, one analyser, the print
- Engine: `ProjectProgram` copies chosen buses into `TapRing`s in the postamble while a reader wants them (the offline
  `CaptureTap` made live and lock-free). Source bus = the track's `out` export (after fader, pan, mute, solo: what is heard);
  the link has the map (`meterBus_`). No recompile to open the window. Silent buses write constant zeros.
- Taps are TapRings with BR22.F's `TapLook` / `TapActivity` (pq/core/tap_activity.h), no watcher list of our own. They sit on the
  bus, in the program, never in `UnitImage::signalTaps`: a tap on `out` does not count as reading the track's inside, so
  auto-flatten (AF.2) may keep a shown track asleep; its render writes the same bus with the same latency.
- Which bus is which source: a new `ProjectLayout::busView` (one per bus: a SOURCE SLOT or none), made and carried like
  `busRecord` (RT.2) and `busValue`: the slot is the publisher's, stable per track, and goes current with the topology. Never a
  list of bus indices beside it: between a topology's publish and its going current an index names another track's bus, and
  its sound would be printed in the wrong colour. The postamble writes the slots' TapRings (after `afterUnits`, beside
  `CaptureTap`); nobody looking: one relaxed load for all of them. Test: add, delete and reorder tracks while playing, a
  different tone on each; no slot ever carries another's tone.
- Engine asleep (idle gate): no blocks, so neither the taps nor the clock move; the reader treats that as paused, not as a gap.
- Order of work: `SourceAnalyzer` and `PrintStore` first (new files, own tests), then `busView` and the taps, then the link, on
  top of BR22.M (it changes `project_link` and `project_compile`).
- Clock: one ring of {stream frame, tick, ticks per frame, playing} per image block, split at loop wraps and jumps. A
  source's song time = stream frame − the bus's latency (`busLatency_`), so delayed tracks line up.
- `dsp::SourceAnalyzer`: L + iR in one complex FFT; a long window for the lows; per cell level, pan (R − L)/(R + L), width.
  One worker thread for all sources. Target: <= 1.5 % of a core per sounding source (two separate modules cost about 2.8 %,
  VZ.5 / TX.spectrogram numbers), nothing for a silent one.
- `PrintStore`: per source, columns on a grid of kPpq / 48 ticks (≈ 10 ms at 120 BPM; tempo edits keep it aligned) × 384 log
  rows, 8-bit level + 8-bit pan, width at a quarter of the rows; chunks allocated only where there is sound; coarser levels
  for zooming out; 256 MB limit, least recently seen first. Playing a part again overwrites it.
- Solo never erases a print: `out` is after solo, so while a solo is on only the soloed tracks / groups and what is inside them are
  printed; silenced tracks, partly sounding groups and returns keep their print, not outdated. Mute is a mix decision: it prints
  silence and outdates.
- What outdates: AF.0's `FreezeSource::unchangedIn` / `sameRenderDocument` (freeze_service.h), plus the track's mixer (they are
  before it, the tap is after it) and plugin state changes. A group is outdated with any of its members.
- Each column knows the revision of its track: an edit marks older columns outdated (drawn dimmed), except VS.4's known EQ.

## VS.2 👁 The window
- View > Visualizer, a free key; remembered place, size, splitter; stereo image on top, spectrogram below, each can be hidden.
- Source rule: nothing soloed → the master's children (+ returns that sound); exactly one group soloed → its members; else the
  soloed tracks. Double-click a legend name: split that group without soloing; click: show only that source; Esc: back.
- Colours: the track's hue, pushed apart (OKLCH, even lightness) when two are close; a slight hue / lightness ramp from low to
  high. Hovering a legend name dims the others.
- Stereo image: per source the ribbon (position ± width, opacity = level) and glow of the Stereo Image module.
- Spectrogram: each texel takes the hue of its strongest source (weights = power share squared), brightness = total level.
  Own zoom and scroll with the arrangement's gestures; ruler, playhead, start marker and loop brace shared; follows as it does.
- Stopped: the stereo image shows the print at the start marker; with a highlight: the highlighted range.

## VS.3 👁 Highlight, Print Song
- Drag = freehand loop, Shift+drag = box, in either view. Readout at the region: Hz range, note names, per source its share in
  % and its dB below the loudest; live while playing (stereo image: the last second). Hover a row: that source alone lit; click:
  select the track and show only it. The start marker goes to the highlight's left edge.
- DROPPED by the user 2026-12-22 (don't offer it again; the spectrogram fills by playing): Print Song: one offline pass with every source bus captured (EX.1 `BusCapture`), cancellable, below normal priority; prints
  only what is missing or outdated. The painting tasks need it: you can only paint what you see.

## VS.4 👁 EQ: line mode
- Tools appear when exactly one source is shown (a group counts; the EQ goes on the group). First use adds `module:eq` at the
  end of its chain with the setting `paintEq`; later strokes use that one. The user's own EQs are never touched.
- Click = a bell at that frequency over the whole song, drawn as a horizontal band; drag moves it, wheel = width, the strength
  slider = depth. Right click: remove. One undo step per gesture.
- The picture follows at once: the print × the EQ's exact response (`svf_design`, lanes evaluated per column) relative to the
  EQ each column was printed with. Exact because the EQ is the chain's last device and the fader after it is linear.

## VS.5 👁 EQ: brush mode
- Cut and Boost brushes: size, softness, strength (30 % = × 0.7 = −3.1 dB; full = the EQ's ±24 dB). Within a stroke, painting
  over a place twice does not add up.
- The painted AREA is what counts, not the pointer's path: stroke → mask of dB over time × frequency → per time slice the
  lobes → tracks of (frequency, gain, Q) → bands. One dab of a soft brush: one band, frequency and Q constant, gain a raised
  cosine (0 → −D → 0 dB); test this case exactly. Scrubbing to and fro over a build-up: still one band, no wobble.
- Lanes: frequency, gain, Q of that band; points simplified to <= 0.25 dB / 1 % error, curved segments where they fit. Gain is 0
  outside strokes, so strokes that do not overlap in time share a band (frequency and Q jump while the gain is 0). A 33rd
  simultaneous lobe is refused with a message.
- A stroke = the stretch of a band between two gain zeros, read back from the lanes (no second store): click selects, drag
  moves, strength changes, Delete removes. Ordinary automation: it follows clips unless envelopes are locked.
- Measure the CPU of a moving lane here (BR22.D: one moving lane makes every unit redo its parameters).

## VS.6 Multiband Compressor module (drafted and reviewed 2026-12-22, on the shelf: dynamic bands, VS.11, come first)
- `module:multiband_compressor`: `crossover` (2 … 5 bands; 1 = none) → per band the Compressor's detector, computer and gain
  (reuse `compressorBlocks`' parts) → sum. Per band Threshold, Ratio, Attack, Release, Knee, Gain, On, Solo; crossovers;
  Dry/Wet; Output. Per band taps: detector level and gain reduction for the display. Band add / remove ops like
  `ops::setMultibandBands`. All bands at ratio 1 = the crossover's sum (all-pass), tested. Bench row in `ship`.

## VS.7 👁 Compression in the waterfall and the spectrogram (superseded by VS.10 / VS.11)
- The module's panel: settings of the selected band above, the waterfall below. Each band is a translucent plane over its
  frequency range and the whole time depth, at the height of its threshold; walls between bands are the crossovers. Drag a
  plane: threshold; a wall: crossover; wheel on a plane: ratio; click selects; double-click splits a band; right click removes.
- What pokes through a plane is lit in the band's colour (per pixel, in the terrain's shader); under it the terrain is calm.
  The plane's front edge shows the gain reduction now.
- Heights (design review 2026-12-22, simulated pictures; the user picks between A and B, B unless they say otherwise):
  a detector hears the SUM of its band: 2 dB above the terrain's top in a kick's band, 24 - 28 dB in a snare's or hats'.
  A = the plan until then: each band's terrain lifted to its detector level; hats then look as loud as the bass and the low
  planes vanish in the terrain. B = the terrain at its true height, tinted with the band's colour by reduction (full at 9 dB); the
  detector a flat glass block (alpha 0.5) standing on the plane wherever the level exceeds the threshold: a block = compression.
- Colour is a setting, white is a measurement (detector cap, reduction, output curve). Planes: band colour, alpha 0.24, selected
  0.38, their outline drawn over everything. Walls: thin white lines with a grip on the front edge. A chip per band: `-17 dB 4:1 ↓6.0`.
- Camera: yaw -30, pitch 27, perspective 0.55 (the quiet highs nearest); yaw ±60, pitch 0 - 65, zoom 0.8 - 2. Front view: snaps within
  8°, history fades out over the last 12°; all handles sit on the front face, so 2D and 3D gestures are the same. Nothing playing:
  the last terrain stands. `terrain.h` gets a threshold row, a reduction / glass-top texture, a tint row and two draws (sheet, glass).
- Dragging a threshold outdates the source's whole print: print again on release, not while dragging.
- Camera limited so the planes stay readable; a front view snap = the plain threshold / spectrum picture.
- One mechanism for both compressors: the terrain's shader reads the threshold as a height per frequency (a one-row texture).
  Bands = steps with walls between them; the Spectral Compressor = its drawn line (VS.9).
- In the Visualizer: a Compress tool (Bands | Spectral) on the one shown source adds that module before the paint EQ. On the spectrogram: bands are
  horizontal strips over the whole song, a highlight's Hz range becomes a band, with the live reduction (not "what exceeds the
  threshold is lit": the print is taken after the compressor and the fader, it cannot be compared with the threshold). The
  waterfall replaces the stereo image pane while the tool is on.

## VS.8 Spectral Compressor: engine and module (PAUSED by the user 2026-12-22; draft kept)
- `module:spectral_compressor`, a group around one native atom (as the Stereo Imager around `convolve`): short-time FFT, window
  1024 / 2048 / 4096 at 48 kHz (Detail), hop a quarter, square-root Hann in and out; latency = the window, reported (PDC).
- Per bin, L and R linked: level = the loudest bin within the window's main lobe, calibrated so a sine reads its own level (the
  drawn line then means what the picture shows: no height correction as in VS.7) → the Compressor's law (threshold, ratio,
  knee) → attack / release on the reduction, once per hop → Smooth: the reduction spread over 0 … 1 octave (against warbling)
  → × Amount, + the Gain line. Real gains, the same for L and R.
- Lines over frequency = the engine's DATA (nodes, <= 64 each): Threshold, Ratio, Attack, Release, Knee, Gain. Drawing prepares
  per-bin tables off the audio thread and swaps them in; never a recompile. Automatable knobs on top: Threshold ± 24 dB,
  Amount 0 … 200 %, Attack ×, Release ×, Smooth, Dry/Wet, Output.
- Fixed | Follow: Follow puts the threshold line relative to the sound's own smoothed spectrum (1 octave, ~300 ms), so only what
  sticks out is turned down, at any volume. Listen: hear only what is removed.
- Display: the engine publishes its own levels and reduction (512 points a hop) while a face looks: no second FFT.
- Honest limits, in the help text: attack below ~10 ms cannot be real (window 21 / 43 / 85 ms), hits soften slightly early;
  43 ms latency at the default.
- Tests: ratio 1 = the delayed input within −120 dB; a steady sine's reduction = the law ± 0.1 dB; two sines a third of an octave
  apart, only the loud one turned down; attack / release times; latency reported = measured; a steady sine's distortion under
  −80 dB; RtScope; sleep. Bench in `ship`; target <= 0.5 % of a core in stereo (a real FFT of 2048 is 1.9 µs, PX.4).

## VS.9 👁 Drawing the spectral compressor (paused with VS.8)
- 2D editor: frequency across; tabs Threshold | Ratio, the others behind "More" (with a 43 ms window an attack per frequency is
  barely audible): Attack | Release | Knee | Gain, the vertical axis in that line's unit; the
  other lines stay faint behind it. Gestures of the Stereo Imager's `pancurve` (freehand → nodes, drag, double-click,
  right-click presets); its stroke-to-nodes code moves to a shared header.
- Behind it, live: the input spectrum, the output over it, what exceeds the threshold lit, the reduction hanging from the top.
- The waterfall above it on the same frequency axis: the terrain is the OUTPUT, what was removed a faint ghost over it, the
  threshold a translucent sheet with the drawn line's shape. In the front view the line can be drawn on the sheet itself.
- Look: one palette with the Visualizer, scenes for drums / pad / full mix, a critique pass over the screenshots before the user
  sees it.

## VS.4b 👁 One EQ, edited in two places (user, 2026-12-22)
- The Visualizer is the big window of the ordinary EQ: no EQ module of its own. Lines are the EQ's bands, strokes ordinary automation on them.
- **You paint on what you look at.** One track shown: its EQ. The members of one group shown: the group's. Everything shown: the MASTER's.
  A mix of tracks that is no whole group: the EQ tools are off and say why.
- **Which EQ of it:** the one the window was opened from; else the one at the end of the chain (also the user's own; not in L/R or
  M/S, not rebuilt inside); else a new one at the end. Bands that are there are changed only when they are grabbed.
- The strip always says which EQ on which track is edited; a click on the name lists the others and "New EQ at the end".
- Shortest ways in: an EQ button on every row of the highlight's card (that track alone, tool on, highlight kept); a button on the EQ's
  own display opens the window on its track and that EQ.
- Tools: Find | Line | Brush, with Static | Dynamic and Cut | Boost: all four of line / stroke × static / dynamic exist. A dynamic stroke
  automates the band's Gain (the most it does) and Threshold.
- Threshold starts from the sound under the line or stroke, so that it acts at once.
- The sources are printed BEFORE the master: its EQ is never in a print. The picture = the print through the EQ as it is now, for every source.
- Front (VS.10) looks and works like the EQ's own display, larger.

## VS.10 👁 One view that turns: spectrogram, waterfall, spectrum (user, 2026-12-22; replaces VS.7's separate waterfall)
- The Visualizer's spectrogram IS the waterfall seen from straight above. Buttons Flat | 3D | Front, and dragging turns it to any angle;
  leaving and reaching Flat is seamless (the terrain seen from above = the picture, pixel for pixel or nearly). Flat is the default
  and the only view one paints in: from the side, peaks hide what is behind them.
- The front edge is NOW: the playhead, or the start marker while stopped; the song before it runs into the depth and fades. In
  Flat, time runs to the right and frequency up; Front has frequency to the right and level up: the turn is one clean movement
  (a quarter turn in the plane together with the tilt), about 400 ms, never through a mirrored or upside-down picture.
- Height = level, colour = the source's, as in the picture (one composition, no second analysis). Built on `ui::Terrain`.
- EQ in it: a cut is a valley, a boost a ridge, from the same prediction as Flat (VS.4's RowGain). At the front edge the band lines
  stand as handles: drag = frequency and gain. Highlights show as a lit patch.
## VS.11 Dynamic bands: an EQ line that answers to the sound (user, 2026-12-22)
- An EQ line has a switch Static | Dynamic. Static: always the full strength. Dynamic: the strength is the MOST it does, reached as the
  sound in the band rises over a Threshold (Ratio or softness kept simple), with Attack and Release; it may listen to another track
  (Sidechain). Works for cut and boost. It is a property of `module:eq_band`, so every EQ gets it, not just the painted one.
- Off costs nothing (structural). On: detector = the band's own band-pass on the EQ's input or the sidechain, the Compressor's follower.
- Seen in VS.10: the band pushes the front edge down by what it does now, a faint outline shows the level without it. In Flat: the
  line's opacity follows. The picture can't be predicted for a dynamic band: its columns count as outdated until they are played.
- Brush strokes can be dynamic too (user, 2026-12-22): automation of the Gain and Threshold of a dynamic band (VS.4b).
- Later, as a third setting, perhaps: Spectral (VS.8's engine), hundreds of narrow bands that place themselves.

## VS.12 👁 Summed view: one spectrogram, coloured by who is in it (user, 2026-12-22)
- A switch Separate | Summed for what is shown, in Flat, 3D and Front. Separate stays exactly as it is and is the default.
- Summed is always analysed from the real signal, never added up from the tracks' levels: two tracks that cancel each other show nothing,
  two close partials beat.
- Second switch, for Separate and Summed alike (user, 2026-12-22): Before | After the processing of the group / master. After = Σ stems · G +
  Added. G: the gain that fits Before to After best (fast over all, slow and smooth per band; dual-channel FFT method on the spectra that
  are there already). Separate + After: every stem times G, so that a low-pass on the group is seen on each stem. Before is the default.
- Added: what no gain explains (reverb, delay, saturation): one more source in the list of names with a neutral colour, only in After; a
  click shows it alone. A gain, an EQ or slow compression do not appear in it ("auto normalize"). Latency taken out exactly.
- Its colour in every cell is a blend of the tracks' colours by their share there, smooth over frequency and time; blends stay clean (no
  mud: one that dominates keeps its own colour). If it is cheap: shares with phase, Re(Xi · conj X) / |X|², so that the colour moves with
  the beating too; else shares by power.
- Where much more goes in than comes out (cancellation), that can be seen on request.
- EQ edits: over Before predicted like the master's (VS.4b), over After as on a single source. Highlight: shares as before.
## VS.13 👁 Painting in 3D, and marks of what was painted (user, 2026-12-22)
- Line and Brush work in 3D as well, like raising and lowering land: the brush lies on the terrain, the terrain moves while one paints. It
  is less exact than in Flat, on purpose. Turning needs another button then. (Replaces "paints only in Flat" in VS.10.)
- Marks: where a stroke or line acts, by frequency and time: a brush mark left in Flat, the same mark draped over the terrain in 3D.
  A switch Marks on | off, for all views.
- The look of VS.10 stays as it is; these are additions one can switch.

## VS.34 👁 The names are a small mixer at the bottom (user, 2026-12-23)
The user: "how all of the different groups and tracks are shown at the top, let's put them at the bottom instead and give them a little mixer ...
directly connected to the mixer. So this visualizer mode is essentially going to also have full mixing capabilities."
- Along the window's bottom, under every view (Stereo Image, Spectrogram, 3D, Front): one strip per shown source, in the order and with the
  colour of the picture. The top keeps Follow, the way back, Summed, After and the views; the names' lines there go.
- A strip: colour + name (click, double-click, arrow, hover and light as the names today), volume (fader + dB box), meter, pan, mute, solo.
  At the left the group whose members are shown, at the right the Master, both always in sight; the rest scrolls sideways.
- It IS the mixer: a third layout of `MixerStrip` with the same `MixerController` (commands, one drag = one undo step, automation marks,
  MIDI mapping), no second implementation. Meters come with the mixer's one batched read, only while the window is on screen.
- Working a control selects nothing and changes nothing that is shown; only the name does. Solo is the solo there is (VS.19 / VS.23's modes hold).
- Height: about 64 px, less in low windows (then name, volume box, mute and solo on one line); a "Mixer" button folds it to the names alone, saved.
- Part 2: the print is taken after the fader, so a changed volume outdates it today. A fixed volume is an exact gain like an exact EQ
  (`takePaintOnly`): the printed columns are shown louder or quieter at once, along the whole song. Pan likewise in the Stereo Image if it is as
  exact; automated volumes and a group with a chain that is not linear are played again as today.

## VS.48 👁 One stretch of the song in every view, in place (ticket 2026-12-24_10-11-37)
The user: the 3D view "constantly scrolls, but the spectrogram is able to just loop over in place"; both are to behave alike, so that switching between
them is smooth, nothing jumps where a loop begins again, and one can draw on what stands still. Decided 2026-12-24:
- Flat, 3D, Front and the way between them have ONE stretch of the song: the flat picture's, one state. (Replaces VS.10's "the front edge is the box' end",
  VS.23's box with a time of its own and its rounds laid one behind the other, VS.38's two boxes that fade into each other.)
- By default it stands and the playhead moves through it, a page when it is left, as Flat did. A loop that has room moves nothing.
- *Follow Playhead*, for all of them: the playhead stays and the song runs under it, but in a loop that has room it stands too. The way between the two is a
  slide of 0.35 s, never under a hand. A loop longer than the stretch jumps where it begins again, in both.
- *Ahead* decides what lies after the playhead, in both, and is on by default.
- The live edge (spectrum, light line, dynamic bands, the EQ's curve) moves with the playhead over the standing land. The land's light doesn't know where the
  playhead is.
- Shift + wheel scrolls the stretch in 3D too (it moved the start marker), Ctrl + wheel zooms about the place under the pointer; with *Follow Playhead* on while the
  song plays about the playhead, as long as that is in view. The header's Follow (tracks) is
  called *Follow Selection*.
- What only the rounds beside one another needed goes in a patch of its own (`land_time.h`, `PlotTool::leaps` / `runsOn`, a highlight folded round a loop, the
  brush's three pens, `PrintPicture` with several pieces).

## Order and lanes
**2026-12-22 evening: VS.3 with the stereo image's response (merged) → VS.4 with VS.4b → VS.5 → VS.10 → VS.11 → VS.12 / VS.13. The rest waits.**
VS.0 alone now. VS.1 once BR22.F's `tap_activity.h` is on main (both change the tap ring, `project_program`, `analysis`). Then VS.2 → VS.3 → VS.4 →
VS.5 on one lane; VS.6 and VS.8 → VS.7 and VS.9 on the other, after VS.0. The first lane goes
first whenever only one worker fits the machine; two at most.
- Other sessions' branches first: VS.1's engine part on top of BR22.M (`project_link`, `project_compile`); VS.2 on top of AQ.6
  (`stereo_faces`, dsp `stereo.h` / `.cpp`). AQ.3 (`turnWait`): a face that asks for a frame and draws nothing is served once
  per refresh, so a scrolling display draws on every frame it asks for.
- When the Visualizer listens: while its window is open and a view of it is ON SCREEN, moving or not (never "painted lately": a
  stopped window is not painted, and Play would then begin with the taps unwatched and lose the first sound). One function decides;
  once AQ.9 is on main it asks `UiTree::shownPart` (empty while hidden or the app is minimised, `setPresented(false)`).

## Verification
VS.0, VS.1, VS.6, VS.8: DSP / engine row (`-Affected -Slow`, ship bench once). VS.2 – VS.5, VS.7, VS.9: `pq_tests_views` / `pq_tests_document` for
their cases, gestures through real dispatch; one playback null test for VS.4 / VS.5 (printed prediction against the re-rendered
sound within 0.5 dB). Live checks only on a process the worker started, no audio device.
