# LX · Live-parity run: note transforms, LFO, modulation effects, lock envelopes, Ctrl+D, Tab samples, .als import

User 2026-12-17 (the whole request, condensed):
- MIDI transforms the intuitive way: select notes, press one left-hand hotkey, a small radial menu of transform types
  appears; clicking one opens a small popup with the fine controls. A **Transform** button next to the piano roll does
  the same for people who don't use the hotkey. Live 12's transformations and generators, all tuning-aware.
- Refine the LFO's UI to work like Ableton Live's LFO.
- Build **Auto Pan, Auto Filter, Phaser-Flanger, Chorus(-Ensemble), Tuner, EQ Three** out of the existing modules /
  Math. Auto Filter and Auto Pan have an LFO built in. Their UI is assembled ("frankensteined") from existing panel
  pieces, the way the custom panel editor (Panel Window, Edit mode) composes panels. Basic improvements to that editor
  are welcome.
- Lock envelopes: automation follows moved clips, with a lock / unlock button at the top right.
- Ctrl+D doesn't fully work: duplicating selected notes must put the copy right after the selection; all audio effects
  must duplicate too.
- Tab sample picker: click a sample to hear it; widen the picker so long names read in full; a waveform at the bottom
  of the picker for the sample being auditioned. "A fully featured sidebar, reachable with Tab."
- Then: place or import **.als** files, rebuilt with our equivalent devices.

Orchestrator decisions (user away, "no further questions"; each one reversible, logged as a question at merge):
- **D1 Transform hotkey = Ctrl+Q** (piano roll, and the arrangement with MIDI clips selected). Free in our keymap,
  next to Ctrl under the left hand, rebindable in `assets/keymaps/ableton.json`. (Ctrl+` and Ctrl+B were the other free
  candidates; ` is awkward on many layouts and B is Live's draw mode.)
- **D2 Sample picker: single click auditions, double-click / Enter / drag places.** Hover stays silent.
- **D3 Lock envelopes defaults to off (automation follows clips),** like Live. Stored per project.
- **D4 Tuner = a visualiser-style module** reusing the Oscilloscope face's pitch tracker (`dsp::ScopeSettings`, clarity, note + cents; user 2026-12-17): it runs on the UI side from a tap, like the
  Spectrum face; no new audio-thread DSP. It names the nearest degree of the track's tuning, plus cents and Hz.
- **D5 .als import uses pugixml** (MIT; pinned and recorded in `docs/DEPENDENCIES.md`); gzip through the zlib we
  already have. Session-view clips are skipped (we have no Session View) and counted in the import report.

## Lanes
| Lane | Order |
|---|---|
| w1 | TF.1 → TF.2 → DU.1 → LK.1 → SP.2 → AL.1 → AL.2 (after FX.2 is merged) |
| w2 | LF.1 → FX.1 → FX.2 → FX.3 |

## TF.1 · Transform menu + the transformations (w1)
Code map: radial menu `src/ui/include/pq/ui/radial_menu.h` (reusable: `openRadialMenu`, `RadialItem::leaf/category/
knob/slider/toggle/chips`, `RadialBinding`); keymap `assets/keymaps/ableton.json` (pianoroll scope) + actions in
`src/views/src/piano_roll/clip_view.cpp:63`; selection `RollState::sel_` (`roll_state.h:1272`, `selectionKeys()`);
note ops `src/document/src/edit_notes.cpp` (`duplicateNotes`, `legatoNotes`, `quantizeNotes`, `arpeggiateNotes` …),
declared in `edit_ops.h:~470-505`.
- **Ctrl+Q** (`pianoroll.transform`) opens a radial menu **at the pointer** over the selected notes (no selection:
  every note of the clip). Items: Arpeggiate, Strum, Ornament (flam / grace notes), Recombine (rotate or shuffle pitch,
  rhythm, velocity, duration), Quantize, Span (lengths: legato / staccato / fixed / ×), Connect (passing notes between
  notes), Velocity (shape / ramp / random range), Humanize, Reverse, Invert (mirrored in tuning space), Time ×2 / ÷2,
  plus a **Generate** category reserved for TF.2.
- Picking an item opens a **small popover** beside the menu with that transform's fine controls (knobs / sliders /
  chips; reuse panel or radial controls, no new widget family unless a control is missing). Changes **preview live**
  on the notes; **Apply / Enter** commits **one undo step**; **Esc / click away** reverts. Each transform remembers its
  last settings for the session; **Ctrl+Shift+Q repeats the last transform** with those settings.
- A **Transform** button in the clip view's header next to the piano roll opens the same menu.
- **Tuning-aware:** pitch moves are tuning degrees (identities stay exact; JI anchors / groups keep their ratios),
  e.g. Ornament's grace note is ±1 degree of the clip's tuning, Connect fills in scale degrees, Invert mirrors degrees.
  Time is in ticks from `pq::kPpq`; randomness takes an explicit seed (deterministic, shown in the popover, "dice"
  button re-rolls).
- Ops live in a new `src/document/src/edit_transform.cpp` (pure functions over notes → edit batch), unit-tested per
  transform; the menu + popover tested **through real event dispatch** (key → menu → pick → popover drag → Enter / Esc).
- Verify: `pq_tests_document` (transform ops) + `pq_tests_views` piano-roll tests you add; one live check in a pqdaw
  **you launched** (never the user's window).

## TF.2 · Generators (w1)
Under the menu's **Generate** category (Live 12: Rhythm, Seed, Stacks), same popover / live preview / undo model.
Target: the time selection in the clip, else the clip's loop range; generated notes replace the notes in that range
(toggle: replace / add).
- **Rhythm**: steps, pulses, rotation (Euclidean), note length, velocity accent, pitch = the selected / lowest degree.
- **Seed**: random notes — density, pitch range in tuning degrees (scale-only), duration range, velocity range, seed.
- **Stacks**: chords per step from degree stacks of the current tuning (triad / 7th / custom degree list, inversion,
  spread, rhythm from the grid) — tuning-native, so a 19-edo or JI tuning gives its own chords.
- Verify as TF.1.

## DU.1 · Ctrl+D everywhere (w1)
Current: notes `RollState::duplicateSelection` (`roll_state.cpp:1608` → `ops::duplicateNotes`, offset 0 = after the
selection span); clips `editing.cpp:1576`; devices `DeviceChainView::duplicateSelected` (`device_chain.cpp:1586`, skips
instruments); **the circuit / project patch canvas has no Ctrl+D**. First reproduce what "doesn't fully work" means for
notes in the real app (focus in the detail-view piano roll vs the arrangement; repeated presses must keep stepping right;
selection must move to the copies). Then Ctrl+D duplicates the selection in every place an effect can be selected:
device chain (every effect, plugins, groups / racks), circuit canvas and project patch canvas (blocks, modules, groups
with their internal cables; copies offset beside the originals and selected). Tests through real dispatch per surface.

## LK.1 · Lock envelopes (w1)
`MoveClipsOptions::moveAutomation` already exists (`edit_ops.h:150-156`, `edit_clips.cpp:217`) but no gesture sets it
(`editing.cpp:1329-1331`). Add a project flag `lockEnvelopes` (default false → automation follows; D3), a lock button
at the **right end of the control bar** (`control_bar.cpp` right group :620-637; tooltip / info text), and pass it on
every clip move / nudge / copy-drag / Ctrl+D duplicate / cut-paste of clips (copies carry the automation of their range
on that track). One undo step per gesture. Shell goldens: re-record only control-bar rows.

## SP.2 · Tab sample picker = a full sidebar on Tab (w1)
`src/views/src/browser/sample_picker.{h,cpp}` (fixed `kWidth 580 × 452`; preview only on keyboard moves; click places).
- **Click auditions** (D2), double-click / Enter / drag places; clicking the playing row again stops it.
- **Resizable**: drag the right (and bottom) edge; width / height remembered in the user settings; long names shown in
  full when there's room, middle-ellipsis + full name on hover when not.
- **Waveform strip at the bottom** for the auditioned sample: overview from `pq/media/waveform.h`, playhead, click to
  scrub, preview volume + Raw / Sync. Factor the browser's `Waveform` / `PreviewStrip` (`browser_parts.h:198-224`) so
  they don't need a `BrowserPanel&` and use them in both.
- Anything the browser sidebar has that the picker lacks and that matters for picking (places, search, tags filter):
  add it by reusing the browser's parts, not by copying.
- Tests through real dispatch (click / double-click / drag-edge); the views exe; look goldens for the picker.

## AL.1 · .als import: structure, clips, mixer (w1)
`.als` = gzip'd XML. Add pugixml (D5). Reader in the document layer (`src/document/src/als_import.cpp`), entry points:
File → Import Ableton Set (opens as a new project), **open an .als** from the Open dialog, and **drop an .als** onto the
arrangement (its tracks are added after the current ones). Follow the MIDI import pipeline (`midi_import.cpp`: one batch,
one undo step; `SetTempoMap`, `SetTimeSignatures`, `createTrack`, `captureClip`).
Map: tempo + tempo automation, time signatures, locators, loop; MIDI / Audio / Group (nested) / Return / Master tracks
with names, colours, mute / solo, volume, pan, sends; arrangement MIDI clips (notes incl. velocity, release velocity,
probability, velocity deviation; loop / start / end); audio clips (sample path resolution: absolute, relative to the
.als, the set's Samples folder; warp on/off, warp markers, warp mode → our closest, gain, transpose / detune, fades,
reverse); mixer automation. An **import report** (dialog + log) lists everything skipped (session clips, unknown
devices, missing files). Fixtures: small hand-written XML sets committed under `tests/document/fixtures/als/`; for a
manual check, real sets found on this disk (e.g. under `%USERPROFILE%\Documents\Ableton` / `Music`) — never commit them.

## AL.2 · .als import: devices (w1, after FX.2)
Map Live devices to ours with parameter conversion (units, curves): EQ Eight → EQ, EQ Three, Compressor / Glue
Compressor → Compressor, Limiter, Utility, Saturator, Auto Filter, Auto Pan, Chorus-Ensemble, Phaser-Flanger,
Delay / Echo → Delay Tap, Reverb, Simpler / Sampler → Sampler (with its sample), Drum Rack → Drum Sampler pads, Operator
→ Operator (main params), Instrument / Audio Effect Racks → groups with their chains + macros; VST3 plugins → hosted
VST3 by class id / name, with the stored processor state when present. Device-parameter automation follows. Unknown
devices are skipped and listed in the report (no placeholder devices).

## LF.1 · LFO like Live's (w2)
Current: `lfoBlocks` (`src/document/src/modules.cpp:1234-1279`, panel 236×140 drawn by `group_panel_face.cpp`);
Shape (Sine / Tri / Saw Up / Saw Down / Square), Sync, Rate, Beats, Phase, Depth, Offset.
Target (Live 12's LFO): a large **waveform display** showing the current shape with its Depth / Offset / Phase applied
and a moving dot at the current phase; shape picker as icons; **Rate with a Hz / ♪ toggle** (synced divisions incl.
dotted / triplet); Depth, Offset, Phase, plus **Jitter** (random deviation), **Smooth** (slew), **Random (S&H)** and
**Wander** (smoothed random) shapes, **Hold** (freeze), and **Retrigger** (off / on note / on bar). New behaviour is
built from existing atoms (noise, smooth, mux, transport) or Math, not new hand-written DSP unless an atom is missing
(then say why). Keep cables-as-mapping (no Map button). Check the CPU cost of an LFO idle and running against
before (`release` A/B) and keep it at or below.
Verify: `-Affected` (module builder = document model); a render test per new shape / Jitter / Smooth / Retrigger;
the LFO panel golden(s).

## FX.1 · Auto Pan + Auto Filter, panel editor improvements (w2)
Build both as stock modules in `modules.cpp` with the `Kit` builder, from existing atoms / modules; **embed the LFO**
(LF.1's) inside each — the module's panel embeds the LFO panel ("embed" element) plus its own controls, composed from
existing element kinds the way a user would in the Panel Window editor.
- **Auto Pan** (Live 12 Auto Pan-Tremolo): Mode Panning / Tremolo, Amount, LFO (rate / sync, shape, phase = stereo
  offset, Spin), Invert, Offset.
- **Auto Filter** (Live 12): filter type (LP / HP / BP / Notch / Morph via `svf`), slope / stages, Frequency,
  Resonance, Drive, **Envelope** (amount, attack, release; sidechain input; reuse the Envelope Follower), the embedded
  LFO (amount, stereo phase / spin), Dry / Wet. A filter-response curve on the panel (reuse the EQ curve element).
- **Panel editor improvements**: while composing these, fix the friction you hit in the Panel Window editor (examples
  to check: copy / paste elements between panels, an element palette to add kinds directly, easier embed placement,
  multi-select inspector edits). List what you changed in PROGRESS. Only basic improvements, no redesign.
- Verify: `-Affected`; render tests (pan law / tremolo depth measured, filter response vs cutoff, envelope reaction);
  a new scenario in `tests/engine/test_parallel.cpp` if no existing test renders them; panel goldens.

## FX.2 · Chorus-Ensemble, Phaser-Flanger, EQ Three (w2)
- **Chorus-Ensemble** (modes Classic / Ensemble / Vibrato): modulated `delay_cubic` / `delay_allpass` taps from the LFO,
  Rate, Amount, Delay, Feedback (+ invert), Width, High-pass, Warmth (gentle saturation + LP), Dry / Wet.
- **Phaser-Flanger** (modes Phaser / Flanger / Doubler): phaser = `svf` allpass stages (Notches), Center, Spread,
  Feedback; flanger / doubler = modulated short delay with feedback; embedded LFO (rate / sync, amount, shape, phase /
  spin) + envelope amount; Safe Bass (HP on the wet), Warmth, Dry / Wet.
- **EQ Three**: Low / Mid / High gain (−inf … +6 dB) with kill toggles, FreqLow / FreqHigh crossover (`crossover` or the
  Multiband Split), 24 / 48 dB slope; flat at 0 dB within a measured tolerance.
- Panels composed from existing pieces as in FX.1. Verify as FX.1 (measure notch count / positions, flanger comb, EQ
  Three flatness + kill depth).

## FX.3 · Tuner (w2)
A Tuner module (D4): pitch detection off the audio thread from a tap (the way the Spectrum / analyser faces read
audio), a face with the note name in the **track's tuning** (nearest degree, its name / ratio), cents needle, Hz,
reference, and a short pitch-history strip like Live's. Cost: only while its face is visible. Verify with synthetic
tones in a few tunings (12-edo, 31-edo, a JI set), the face golden.

## Rules for every task
Branch `task/<id>-<slug>` from `origin/main`; commits `<id>: what`; rebase once at the end; push with
`git -c credential.helper= -c "credential.helper=!gh auth git-credential" push -u origin <branch>`; don't merge, don't
edit TASKS / PROGRESS (put the PROGRESS entry in the report). Tests for gestures go through real event dispatch. Live
checks only in a pqdaw you launched (by its PID), never the user's window. Verification: only the test executables that
cover the change plus the ones you add (`-Affected` only for document / lowering / shared headers; `-Slow` only for
JIT / kernel / engine changes). Questions go in `docs/QUESTIONS.md` as `## Q?-<task>-a`; take the most reversible
choice and continue. 👁 tasks: a short `docs/REVIEW.md` entry.

# BR17 · the user's tickets on the first LX build (2026-12-17 evening)
Each task: read the ticket's `report.md` (user text + the shot metadata) and its shots in `bug_reports/<stamp>/`
(the main checkout: `C:\Users\Luke\Desktop\programming\pqdaw\bug_reports\`, git-ignored, not in your worktree); the
ticket's `project*.pqd` reproduces it. Append `## Progress` to the report when done (never edit the user's text).
Rules as "Rules for every task" above. Live parity is loose: where the user says "like Ableton", match Live's
behaviour for that gesture, decide sensibly for the rest, don't file questions about it.

## BR17.A · Transform menu round 2 (ticket 2026-12-17_18-17-11; w1)
- **Inner ring** (closer to the centre) of one-shot actions that have no controls: Time ×2, Time ÷2, Legato, Reverse,
  Invert (and any other control-less transform). A click applies at once (one undo each), **the menu stays open** so it
  can be clicked again and again; no popover, no confirm. The outer ring keeps the transforms with controls + Generate.
- **Hover descriptions** for every entry of the Ctrl+Q menu (both rings, the Generate sub-ring): what it does, in the
  ring's centre or the Info panel, whichever the radial menu already supports for other menus; add it generally to
  `RadialMenu` if missing.
- **Q** while the popover is open = its Apply button (as Enter).
- **Arpeggiate**: more styles, at least Live's Arpeggiator set (Up, Down, UpDown, DownUp, Up & Down, Down & Up,
  Converge, Diverge, Con & Diverge, Pinky Up, Pinky UpDown, Thumb Up, Thumb UpDown, Play Order, Chord Trigger, Random,
  Random Other, Random Once) + Steps / Distance (tuning degrees) / Rate / Gate; reuse the Arpeggiator module's style
  code if it has one (one implementation).
- **Chords need not start together** (shot 3: overlapping, staggered notes): Arpeggiate, Strum and the other
  chord-wise transforms group notes by **overlap in time** (a chord = a maximal run of notes whose spans overlap),
  never "same start tick only". Check every transform for the same silent no-op and fix it; a transform that cannot
  act on the selection says why in the popover.
- **Strum** moves note starts later / earlier by pitch order **without squeezing lengths to a minimum**: the default
  keeps each note's length (the note shifts); a "Keep end" toggle gives Live's behaviour (end fixed, note shortens),
  clamped so it never collapses notes to slivers. Shots 2 / 4 show what went wrong.
- **Paste (Ctrl+V) must not delete the notes it lands on**: pasted notes stay selected on top, so they can be dragged
  off leaving the originals. Same for Ctrl+D (DU.1 made both overwrite; undo that part). What happens to an exact
  duplicate left stacked follows what dropping a moved note onto another does today.
- Verify: `pq_tests_document` for the transforms, `pq_tests_views` default tier; gestures through real dispatch.

## BR17.B · Duplicate like Live, everywhere (ticket 2026-12-17_18-13-52; w1)
Live's rule: Ctrl+D copies **the time selection** (not the note / clip extent) and puts the copy right after it,
then moves the selection to the copy, so repeated Ctrl+D tiles.
- Piano roll: a rubber-band / ruler drag leaves a **time range** (grid-snapped, drawn as the highlighted section);
  Ctrl+D shifts by that range's length. Notes picked by clicking (no range): the span from the first start to the
  last end, rounded up to the grid. The selection (and the range) move to the copy.
- Arrangement: a time selection across the selected lanes duplicates the range (clips cut at its edges, automation
  with it per lock envelopes); whole clips selected: by the clips' span. Audio clips keep warp / fades / offsets.
- Audit every other place Ctrl+D exists (automation points, drum sequencer, groove lane, device chain, canvases) and
  make the timing ones follow the same rule. List what you checked in PROGRESS.

## BR17.C · Arrangement selection / loop like Live (ticket 2026-12-17_18-33-33; w1)
Clicking a clip selects it **and sets the time selection to its span** (highlight); Ctrl+L sets the loop brace to the
selection (clip length) and turns loop on, again toggles it off as Live does. Go through Live's arrangement rules for
click = insert marker, drag = time selection, clip click, Shift-extend, loop-brace click selecting its span, Ctrl+L,
and fix the gaps you find (list them). Same in the piano roll where it applies.

## BR17.D · Tab sample picker = a real browser (ticket 2026-12-17_18-34-22; w1)
- A **left column** (places: User Library, Samples, added folders; collections) instead of the places dropdown, like
  the Ctrl+Alt+B browser's sidebar; share that widget / model, don't fork it.
- The list shows the **folder tree** of the chosen place (expandable folders, as the browser does), not a flat dump
  with paths on the right; the flat ranked list appears only while there is search text.
- **Tab closes** the picker when it is open (with or without search text).
- Keeps: click audition, resize, preview strip, chips.

## BR17.E · Padlock (ticket 2026-12-17_18-32-01; w1, small)
Redraw the lock-envelopes padlock so the open state looks good and stays inside its box (shackle swung open within
the bounds); move it to the **left of the piano-roll (MIDI keyboard) button** in the control bar. Many control-bar
goldens move: expected; do it in the same branch as another w1 task so they are re-recorded once.

## BR17.F · Math: `y=` in the Tab menu, x default, renamed inputs (ticket 2026-12-17_19-08-54; w2)
- Typing `y=<expr>` (also `y = ...`) in the Tab node-menu search offers "Math: <expr>" as the top hit; Enter spawns a
  Math module set to it (inputs created from its variables), on a cable too.
- A new Math module's default variable is **x** (not A); keep the sequence after x sensible; update presets /
  goldens that show A.
- Renaming a variable in the expression while a cable is plugged into the old one: the cable **moves to the new
  variable** when exactly one input was renamed (A to X), otherwise it is disconnected cleanly. No dangling port in a
  broken state. Reproduce from the ticket first.

## BR17.G · No hidden latency; latency shown on cables (ticket 2026-12-17_18-42-38; w2)
- Stereo Imager inside a feedback loop lengthens the loop. Find where its latency comes from (lookahead / block
  processing / the feedback edge's own block delay) and remove it: the default mode must be zero-latency; if a mode
  genuinely needs lookahead (linear phase), only that mode reports latency. Check the feedback loop's implicit delay
  too: as short as the engine allows, and subtracted from the Delay module's time where that is the loop's delay.
- Audit every stock module / atom for reported or unreported latency; list them; remove what is avoidable.
- Where latency remains, the **cable leaving that module shows a marker** (a small tag with ms / samples, like the
  existing cable tags) so the user sees where it is added.
- Verify: impulse-through-module tests (latency = 0 samples for each fixed module), a loop-length test for the ticket
  patch, `-Affected -Slow`.

## BR17.H · Return lane: the sum node sits at the lane start (ticket 2026-12-17_18-36-53; w2, small)
The return (and master) lane's input sum node is placed at the left end of the lane so the whole cable after it takes
inserts. The ticket's second idea (free Send X / Return X node pairs as wireless links) is **not** in this task: it
changes what a bus is; the orchestrator asks the user.

## BR17.F amendment (user 2026-12-18)
There is **no "main" input** on a Math module. The inputs are the equation's variables in a **user-ordered list**; the
module's first port is whichever variable is first in that list. A new Math module is `x`. Renaming a variable keeps
its place, value and cables. Removing X leaves A first; adding X later appends it (A stays first). The user can
**reorder** the variables (drag a variable row / its port up or down on the face), which reorders the ports. Update the
three failing `tests/app/test_math_module.cpp` cases to state the order they rely on, not the old A-first rule.
Also in BR17.F: ticket 2026-12-17_23-30-27 (a Math module that neither compiles nor shows its equation; reproduce from
its project.pqd and fix the cause).

## BR17.A2 · Transform menu placement + transport (tickets 2026-12-17_22-03-02, 22-04-50; w1)
- Space plays / stops while the Ctrl+Q ring or a transform popover is open (the preview is already applied, so the
  user hears it). Other transport keys the same where they do not clash with the menu's own keys.
- Neither the ring nor the popover covers the selected notes: place them above the selection's bounding box (in
  screen space), else below, else beside, clamped to the window; the ring is centred there, not on the pointer.

## BR17.I · Clicks on some notes (ticket 2026-12-17_22-06-36; w2)
The ticket's patch clicks on some notes, perhaps velocity-related. Reproduce offline from its project.pqd (render,
find discontinuities), find the cause (envelope retrigger, velocity smoothing, voice steal, a parameter jump), fix it
generally. Verify with a render test that fails before the fix.

## BR17.J · Small Math / patch UI tickets (tickets 2026-12-17_23-28-00, 23-31-59; w1)
- 23-28-00: clicking the VCA in that patch does not open its menu; reproduce and fix through real dispatch.
- 23-31-59: matrix smear (a modulation cable spread across a Math module's constant) shows tick marks but no values;
  show the range in units (min ... max, like other modulated value boxes do) while hovering / dragging, and in the
  Info view.

## LF.3 · LFO display draws the real output + FO range (ticket 2026-12-17_19-19-46; w2)
- The curve shows the shape **as it is output**: Jitter, Smooth, Phase, Offset, Depth, Random / Wander applied (the
  running dot already follows the real output; the curve must agree with it). Computed off the audio thread from the
  same atoms' math, or from the tap history; no audio-thread cost.
- A range switch (LFO / Audio) taking Rate to 0 ... 20 kHz so it works as an oscillator; at audio rate it must stay
  alias-sane (the shapes already band-limited elsewhere are reused; say what you chose).

## CP.3 · The 20 % patch (ticket 2026-12-17_23-52-58; w2, high priority)
The ticket's project plays at ~20 % CPU (one MIDI track: wavetable synth, envelopes, a few modules, groove, 7L 5s
tuning). Target from the user: < 1 %, by **general** improvements (JIT / engine / modules) that help other patches
too, no special-casing this patch. Profile first (release build, the project offline and through the engine; per unit
/ per atom costs), write down where the 20 % goes, then fix the biggest items in turn and re-measure after each.
Report numbers before / after, and say honestly what stands between the result and 1 % if it is not reached.
Verify `-Affected -Slow`, ship link of pq_bench_dsp, numbers in bench/RESULTS.md from `ship`.

## BR17.K · Send / Return link nodes (ticket 2026-12-17_18-36-53 part 2; not scheduled until the user confirms)
A named bus: any number of **Send X** nodes (anywhere in any circuit) add into bus X; **Return X** nodes read its sum.
Today's return tracks become a Return node on bus A / B ...; the mixer send knobs become Send nodes. A Return that is
scheduled before one of its Sends (it feeds back into itself) gets the engine's one-block loop delay, shown with the
BR17.G latency marker.
**BR17.K approved by the user 2026-12-18, with this constraint:** keep the Live-like structure: every track mixer keeps
its send knobs feeding the dedicated return lanes, unchanged for the user. A return lane's input is bus X's sum; the
new Send X / Return X nodes are extra taps on the same buses (a Send X node anywhere adds into the bus the mixer's send
X feeds; a Return X node anywhere reads that bus's sum). Only add a new bus kind if a free-standing name is needed
(no return lane); decide the smallest model that gives both. One implementation of the bus sum (no second path).
Verify `-Affected` (document / lowering) + a render test (send node and mixer send sum on one bus; Return node in a
loop gets the one-block delay and the BR17.G marker if G is merged). w1, after BR17.J.
