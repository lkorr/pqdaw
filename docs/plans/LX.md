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
