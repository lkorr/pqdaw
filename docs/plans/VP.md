# VP: MIDI clips, plugin hosting (VST3 + CLAP), external pitch — user 2026-11-29

"Create backwards compatibility for midi; as an alternative to the raw hz notes mode if you're using a vst the piano
roll should basically just be a normal 128 piano roll but with MPE pitch bending and such applied to make the
functionality identical given the vst supports it … one would be able to interchange them cleanly … then add VST
support … VSTs optionally able to be opened up in an external window like normally in DAWs or exist within the DAW as
a node with it visually displayed and interactable as an individual node." Approved 2026-11-29: VST3 + CLAP behind one
plugin-device layer; embedded editor = the plugin's real editor open in a hidden host window, captured and drawn as a zoomable texture in
its circuit node with input forwarded (user 2026-11-29, replacing the child-HWND answer);
in-process hosting, scanning in a child process (cached); one `NoteClip` type with a Hz / Midi mode. Scope addition
(same day): MTS-ESP master, MIDI/CC → param mapping, Scala export, MPE controller input (VP.8 – VP.11).
SPEC: line 12 (MIDI / MPE / MTS-ESP / Scala are compatibility layers), 49, 53 ("sealed" plugins, block-rate
modulation, CLAP note-expression tuning), 89 (MTS-ESP 0BSD), 139 (external outputs follow tuning at block rate), 641
(the MIDI view of the note source), §9.7, §10.

## Design
### D1 MIDI clip mode (document)
- `NoteClip::mode` (`NoteClipMode { Hz, Midi }`, model.h). Hz = today's tuning roll. Midi = a 128-row 12-key roll.
  Invariant (checks.cpp): a Midi clip holds only Key notes, an Hz clip none (paste / move between clips converts).
- **Representation (Q?-VP-a)**: a fourth `tuning::PitchKind::Key` in pitch_id.h: head = `{int32 key 0…127, float
  offsetCents}` (fits the 8-byte union like DegreeParts; `PitchId` stays 24 B, `Note` stays 64 B — both
  static_asserted). The key is exact; the offset is the per-note detune (residual cents from a conversion, Shift-drag
  detune). Rejected: Degree + side table (no degree for TwelveTetHz maps or unmapped .kbm keys; an offset would still
  need a table); a NoteCurves constant (curves are a side table, slower, and conflate detune with expression).
- **Pitch of a key = the live-input rule (Q?-VP-b)**: the track's `NoteInput` (mode Keys | Hz, `InputKeyMap`) through
  `doc::InputPitchMap` (input_map.h) in the clip's effective tuning — exactly what the same key played live gives, so
  in Keys mode a Key note follows tuning signals / MOS morphs like a Degree (the NoteEvent gets degree/equave/tuning
  from the map), in Hz mode it is frozen Hz; + offsetCents. `midiKeyOf` (pq/document/midi_key.h): a Key note's key is
  its own key (exact), never re-derived from Hz. pitch_resolve.h resolves Key notes through a per-(track, clip tuning)
  `InputPitchMap` built once per resolve.
- **Conversion commands** (commands.h, one undo step each): `ConvertClipMode{clip, to}`.
  Hz→Midi: per note the key whose mapped Hz is nearest in cents (binary search over the map's 128 Hz, monotone; else
  linear) + residual offset; out of range → clamped key 0/127 + offset (counted on the status line).
  The original identity goes into a new side table `NoteClip::converted` (`NoteConverted{note, original, asKey}`,
  sorted by note id, shared_ptr like `written`). Midi→Hz: a note whose pitch still == asKey gets `original` back
  (lossless, Ratio anchors included); an edited/new note gets Degree (Keys input) or Cents (Hz input) from the map.
  `groups` / `written` (JI) are kept untouched while Midi and evaluate again after Midi→Hz; curves (free curve,
  bends, vibrato) are kept and play in both modes. Converting clears `converted` on the way back.
- Lowering (lower.h): unchanged events (`NoteEvent.key` = the note's key, hz from the map). MIDI export (midi_export.h):
  a Midi clip writes its keys (Degrees / 12edo modes); MPE writes every note (either mode) at the 12-TET key nearest its
  pitch + the bend to it (VP.13b, review M7: as pitch out, Q334); MIDI import gets "as MIDI clip" (keys kept,
  absolute-pitch files → key + offset).
- **What "lossless" covers (VP.13b, review L21 / M8)**: the identities round-trip exactly (Hz → Midi → Hz, split /
  consolidate / overdub in between), and a plugin in Mpe / Tuning hears the same stream at note-on from an Hz clip and
  its MIDI copy (tests/app/test_pitch_out_link.cpp, the widened oracle). Not covered, by design: (a) internal
  instruments — a Key note takes its map key's follow (Keys input: the degree's tuning signal; Hz input: static) and a
  MIDI clip's JI groups do not warp (`findWarped` waits for Hz), so a group warping into JI or a note following a moving
  tuning signal through a non-consecutive map plays its MIDI copy at the key's pitch; (b) **Raw** pitch out and
  `voice.key` — an Hz clip's key is `midiKeyOf` (60 + absolute degree, the .kbm key, nearest 12-TET for Ratio / Cents),
  a MIDI copy's is the key the conversion picked (nearest in the track's input map). They agree for the consecutive and
  .kbm maps of Degree notes; a TwelveTetNearest map or a Cents / Ratio note can differ (drum maps: convert with the map
  the drum plugin expects, or keep the clip in Hz). Picking the Raw key on conversion would put notes at keys whose
  pitch is far from theirs (31-EDO degree 18 → key 78, ~1100 ¢ of offset), so the nearest key stays.
### D2 Pitch out per plugin device
- Per plugin instrument device a setting `pitchOut` = **Mpe** (lower zone, members 2–16, ±48 st, MCM/RPN sent at
  activate) | **Tuning** (VST3 note expression `kTuningTypeID` when `INoteExpressionController` lists it, CLAP
  `CLAP_NOTE_EXPRESSION_TUNING` when the plugin's note-ports dialect / docs claim it; offered only when available) |
  **Raw** (keys only, no retune: drum samplers) | **MtsEsp** (VP.11: plain keys; the plugin retunes from the master).
  Default: Tuning if offered, else Mpe.
- Key sent (Q334): Mpe / Tuning the 12-TET key nearest the note's pitch (either clip mode); MtsEsp the key of the
  channel's table nearest it; Raw a Key note's own key, an Hz-clip note's `midiKeyOf` (nearest 12-TET for non-Degree;
  Raw can differ between the modes, see D1). Retune = exact Hz −
  12-TET(key) (Mpe: 14-bit at ±48 → ≤ 0.293 ¢; Tuning: semitones double). Either clip mode drives either a plugin or an
  internal instrument: internal instruments keep reading voice.hz / voice.key as today.
- **RT translator** `pq::plugins::PitchOut` (src/plugins): consumes the unit's NoteEvents (NoteOn/Off/Pitch with
  ramp/Gain/AllNotesOff) and emits per block the format's events: note on/off with sample offsets; for every held note
  whose pitch moves (Pitch ramps from per-note curves, tuning-signal follow), bend / tuning expression points every
  `kPitchOutStride` = 32 frames inside the block (sub-block timed; values from the ramp formula `rampValue`
  note_events.h, tuning signals read at block start: SPEC line 139). Static notes cost nothing per block. MPE member
  allocation: a fixed 15-slot table, a free member round-robin from after the last one taken (`MpeChannels`,
  pq/tuning/mpe.h), steal the oldest note (the rule of
  midi_export.h; the shared bend math moves to `pq/tuning/mpe.h`, used by both). Gain events → poly pressure / CLAP
  volume expression; velocity on note-on.
- MTS-ESP is a separate output (VP.11), not part of the translator.
### D3 Plugin hosting
- **Module `src/plugins`** (`pq_add_module(plugins …)`, depends on core, tuning, engine headers it needs; the document
  never includes it): `PluginFormat {Vst3, Clap}`, `PluginDescriptor` (uid, name, vendor, version, format, path,
  category Instrument/Effect, buses: main in/out channels, sidechain in, note in; params: id, name, default, range,
  steps, flags automatable/hidden/readonly; has editor, note-expression tuning, latency, tail), `PluginInstance`
  (non-virtual facade holding a format tag + the format object; the RT call is one indirect call per block, never per
  sample), `Vst3Host` (Module/PlugProvider from public.sdk hosting, `IComponent` + `IAudioProcessor` +
  `IEditController`, connection proxies, `ParameterChanges`, `EventList`, `ProcessContext`), `ClapHost` (clap_host
  with thread-check, params, latency, state, note-ports, gui, timer-support, audio-ports, tail, log), `HostRequests`
  (the lock-free queue of callbacks for the main thread).
- **Scanner**: `pqdaw --scan-plugin <path> --out <file>` (same exe, child process per plugin file, 20 s timeout) writes
  a descriptor JSON; the parent (a background thread) scans `%CommonProgramFiles%\VST3`, `%CommonProgramFiles%\CLAP`,
  `%LOCALAPPDATA%\Programs\Common\CLAP` + Preferences folders, caches in `%LOCALAPPDATA%\pqdaw\plugins\cache.json`
  keyed by (path, size, mtime); a crash/timeout marks the file "failed" (listed greyed, Rescan retries). Rescan on
  start only for changed files.
- **Block kind (Q?-VP-c)**: a SIXTH block kind `Device::patch = "plugin:<format>:<uid>"` (model.h comment, checks.cpp,
  devices.h) — not a meta type, whose signature is fixed for all states (meta/type.h); a plugin's ports/params come
  from its descriptor. Kind Instrument (MIDI track, replaces the instrument group) or AudioEffect (any track, any
  non-instrument group/rack). Refused: inside an instrument group (per-voice) and on a delay-free cycle (Q?-VP-g).
  Its descriptor is cached in the document (`Device::meta` path "" data: format, uid, name, descriptor hash, state
  ref) so a project loads/lowers without the plugin installed: a missing plugin is a pass-through (effect) / silent
  (instrument) block with a red title and keeps its state.
- **Graph**: lowering emits one external op `plugin(slot: k)` (`graph::External::plugin`, like `External::clip`):
  inputs = main channels + sidechain + exposed params (param-rate), outputs = main channels. Both backends call
  `pluginProcessKernel(KernelArgs)` (resource = the `PluginSlot*` through the host pointer table, so JIT code is
  shared). The slot passes the bus buffers PLANAR AND IN PLACE to `ProcessData` / `clap_audio_buffer` (zero copy),
  converts param inputs that changed since last block into one param point at offset 0 (block-rate modulation, SPEC
  53), and its events from `PitchOut`. Global stage only, called once per image block.
- **Instances live outside images**: `PluginSlot`s are owned by a `PluginPool` in ProjectLink keyed by DeviceId,
  created/activated on the main thread, referenced by images, destroyed after epoch reclamation. They survive
  recompiles, topology swaps and hot swaps; a crossfade's old image hitting the same slot in the same block gets the
  cached output of the first call (`lastBlock` counter; Q?-VP-f) — the plugin is never processed twice per block.
- **Units on MT workers**: a plugin's unit is an ordinary task; one instance is never concurrent (one task); it may run
  on different workers block to block (VST3/CLAP require not-concurrent only; CLAP `is_audio_thread` answers true on
  every audio worker via a thread_local flag). FTZ is already per worker; the plugin may change MXCSR → restore after
  the call. **RT exception** (ARCHITECTURE "2. Threads" → "The integration contract", new item): third-party process
  calls may allocate/lock; `pq::RtTrapSuspend` (new, rt_scope.h) suspends the allocation trap around exactly that
  call; everything else in the task stays trapped. A plugin that blocks stalls its task only (MT: other workers
  continue); the CPU meter attributes the time to its device (CostMeter).
- **Idle**: units with a plugin are idle-skipped only after the plugin's reported tail of silent input (VST3
  getTailSamples, CLAP tail; infinite tail = never) and with no notes; CLAP `CLAP_PROCESS_SLEEP` honoured.
- **Params (Q?-VP-d)**: every plugin param is addressable as device param `p<id>` (VST3 ParamID / clap_id: stable);
  only *exposed* ones (automated, modulated, mapped, or pinned by the user; cap 256 per device) get ParamSlots and
  appear in the device panel / automation lanes, so a 2000-param synth costs nothing. Values in the document are
  normalised 0…1 (VST3 normalised; CLAP mapped to its range). Edits in the plugin's own editor
  (performEdit / CLAP param gesture events) → the main-thread pump → `SetDeviceParam` coalesced per begin/end gesture
  (one undo step; Q?-VP-e), and while automation is armed, recorded as automation like a knob.
- **Latency → PDC**: the descriptor's latency becomes the external op's constant latency input (graph::latencyFrames
  rule, pq/graph/latency.h); a runtime change (VST3 restartComponent(kLatencyChanged), CLAP latency.changed) →
  main-thread pump → re-lower that track (recompile its unit, new PDC plan).
- **State**: component + controller state (VST3 IBStream; CLAP state.save) saved on project save into
  `<project>/plugins/<xxh3>.bin` (content-addressed, the project directory already holds samples), referenced from the
  device's meta data; loaded on instantiate. Undo does not snapshot plugin state (Q?-VP-e). Library presets
  (.pqpreset) embed the blob base64.
- **Main-thread pump**: `HostRequests` (lock-free MPSC) + `SDL_PushEvent(user event)` to wake the loop in
  src/app/src/commands.cpp (SDL_WaitEventTimeout); drained each loop turn: restartComponent flags, CLAP
  request_callback / request_restart / request_process, param gestures, latency changes, gui resize requests, CLAP
  timers (timer-support via the loop's wake deadline). Win32 messages for plugin windows are pumped by SDL's loop.
- **Editors** (VP.6): per device `editor` = Off | Window | Node. Window: a top-level HWND owned by the main window
  (always above it, own title bar, remembers position per device in the document as meta). **Node (projected)**: the
  plugin view is attached to a hidden host window (WS_POPUP, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, not in the taskbar,
  placed off the virtual desktop; NOT minimised / cloaked / alpha 0: Windows.Graphics.Capture delivers nothing for those —
  measure which placement still captures, incl. GPU-rendered editors). Capture: WGC `GraphicsCaptureItem` for that HWND
  (CreateForWindow via IGraphicsCaptureItemInterop), free-threaded frame pool on a D3D11 device, frames copied into a
  shared NT-handle texture imported into Vulkan (VK_KHR_external_memory_win32 + a keyed mutex or timeline fence; zero
  CPU copies), drawn as a textured quad in the node's face at any circuit zoom, in the normal draw order (cables,
  overlays and other nodes layer over it like any face). Cost rule: a capture session runs only while the node is on
  screen; WGC delivers frames only when the editor redraws; no frame → no upload. Border / cursor capture off
  (IsBorderRequired / IsCursorCaptureEnabled false). Fallback when WGC is unavailable: PrintWindow(PW_RENDERFULLCONTENT)
  at 30 Hz while visible.
  **Input**: pointer events over the face are mapped through the inverse of the node's zoom transform to editor client
  coords and delivered to the deepest child HWND at that point (ChildWindowFromPointEx descent) as WM_MOUSEMOVE /
  button / wheel / WM_SETCURSOR messages, with drag capture kept by pqdaw until release; double-clicks synthesised from
  pqdaw's own timing. Plugins that read the real cursor (GetCursorPos / raw input / SetCursorPos for endless knob
  drags): during a press the host window is moved so that the mapped client point lies under the physical cursor
  (still off-screen-equivalent: a 1-px-visible strip is not acceptable; measure — if a plugin still misbehaves it gets a
  per-plugin "use window editor" flag, remembered in the scan cache). Keyboard: focus rule Q?-VP-l, keys posted as
  WM_KEYDOWN / WM_CHAR to the focused editor child. **Popups**: menus / dialogs the plugin opens (new top-level windows
  of the editor's thread, caught with SetWinEventHook EVENT_OBJECT_SHOW / EVENT_OBJECT_CREATE filtered by owner /
  thread) are moved to the on-screen point the node maps them to, and shown normally (real windows, real input).
  **Size and sharpness**: the node's aspect = the editor's; zoom scales the quad (mip-mapped, linear); after zoom
  settles (debounced ~150 ms) the editor is asked to render at the zoomed scale when it supports it (CLAP gui set_scale;
  VST3 IPlugViewContentScaleSupport::setContentScaleFactor), capped at 2× the display scale, so zooming in stays crisp.
  IPlugView::canResize/checkSizeConstraint/onSize and CLAP gui can_resize/adjust_size/set_size for the node's resize
  handle. DPI: the host window's display scale is pqdaw's main window's.

## Where it plugs in
document: pitch_id.h (Key kind; every `switch (kind)` — 43 files, the compiler lists them), model.h (NoteClipMode,
NoteConverted, plugin block kind, ControlMapping), commands.h/edit_ops.h, checks.cpp, input_map.h, pitch_resolve.h,
midi_key.h, midi_export/import, lower.h, serialize.h (no migration: schema bump, old files have no mode = Hz).
views: piano_roll/row_model.h (Keyed128 layout), clip_view, circuit (editor host rect), devices (plugin panel = exposed
params), browser (Plugins category). engine: graph External::plugin, interpreter + JIT call, ProjectProgram (plugin
slots per unit), live_input.h (VP.9/VP.11). New: src/plugins, tests/plugins (test plugins), tests/plugins/*.cpp
(`pq_tests_plugins`). cmake/PqDependencies.cmake + docs/DEPENDENCIES.md: VST3 SDK (pinned tag v3.8.x; verify LICENSE
in that tag is MIT and record it; build only pluginterfaces + base + public.sdk/source/vst/hosting + vstsdk for the
test plugin as our own static lib, /MT, no SDK CMake), CLAP headers (pinned 1.2.x, MIT), MTS-ESP SDK (0BSD; Master
sources only; LibMTS.dll loaded at runtime, never shipped).

## Tasks (lanes: A = MIDI / interop, B = plugins; ≤ 2 at once)
### VP.1 MIDI clip mode: model, conversion, lowering (lane A, first)
- D1 entirely: PitchKind::Key, NoteClipMode, invariant, NoteConverted table, ConvertClipMode, resolve via
  InputPitchMap, midiKeyOf, lowering, export/import "as MIDI clip", serializer, paste conversion.
- Tests (pq_tests_document, pq_tests_tuning): sizes asserted; Hz→Midi→Hz lossless on a fixture with Degree, Ratio
  (reference + note anchored), Cents, JI groups, curves; edited note after conversion; every InputKeyMap incl. .kbm;
  Keys-input Key note follows a tuning signal (a lowering test: NoteEvent degree/equave set); export round trip.
- Verify: `-Affected` (document model + lowering). Parallel with VP.3.
### VP.2 Keyed 128-row piano roll 👁 (lane A, after VP.1)
- row_model.h `RowLayout::Keyed`: 128 uniform rows, C labels, black/white key shading, keyboard strip as a 12-key
  piano; note placement by key, offset shown as a thin tick; draw/move/resize/velocity/curve tools unchanged; clip
  header toggle "Hz | MIDI" (runs ConvertClipMode); fold to used keys. REVIEW.md entry.
- Tests: pq_tests_views via real window dispatch (draw a note on key 61, toggle mode, undo). Verify: views row.
### VP.3 Dependencies, plugin layer, scanner, test plugins (lane B, first)
- PqDependencies + DEPENDENCIES.md; src/plugins: descriptors, Vst3Host/ClapHost instantiate, activate (sr, max
  block), process (planar), state save/load, params enumerate/set, latency/tail query, HostRequests; RtTrapSuspend;
  scanner child process + cache; `pqdaw --scan-plugin`.
- Test plugins (tests/plugins, built by CMake into the build tree; `pq_use_build_paths` for their path): `pq_test_synth`
  (VST3 + CLAP from one core) — outputs a sine at the received note's pitch (bend / tuning applied) and logs every
  received event (note, bend, expression, param point with sample offset) into a ring readable through an exported
  `pq_test_plugin_log()` (in-process, so tests GetProcAddress it); params gain + latency (reports N frames) + a
  "state" counter; a trivial editor (coloured child window, fixed 400×300, resizable flag). `pq_test_fx` (gain,
  sidechain sum). `pq_test_crash` (crashes in its factory: the scanner test).
- Tests (pq_tests_plugins): scan both formats → descriptors; crash plugin → failed, app survives; instantiate,
  process 1000 blocks under RtScope with RtTrapSuspend around only the call; state round trip; cache reuse.
- Verify: CMake/build → `-Affected -Slow`.
### VP.4 Plugin device in the graph (lane B, after VP.3)
- Sixth block kind, checks, lowering to External::plugin (interpreter + JIT), PluginPool/PluginSlot, zero-copy buses,
  exposed params as ParamSlots + param points, automation/modulation, PDC + runtime latency change, idle by tail,
  state in `<project>/plugins/`, missing-plugin pass-through, main-thread pump (needed here for latency/restart/param
  gestures), offline render (VST3 kOffline / CLAP offline), sample-rate/device restart (deactivate → setupProcessing).
  ARCHITECTURE: "One hierarchy" (sixth kind), "2. Threads" integration contract (the RT exception), "Plugin hosting"
  section.
- Tests: pq_tests_playback / render: test fx in a chain and a rack, latency 64 → PDC aligned against a parallel dry
  track (sample exact); automation → logged param points at offset 0; hot swap / crossfade → processed once per
  block (log count == blocks); topology swap keeps the instance; project save/load restores state;
  test_parallel.cpp scenario (2-thread chaos pool, threshold 0): two plugin tracks + one depending on both.
- Verify: engine/RT → `-Affected -Slow` + `-Preset ship -Target pq_bench_dsp -NoTests`; bench row: 16 pq_test_fx
  instances, per-block overhead of the slot (target < 1 µs excluding the plugin).
### VP.5 Pitch out: PitchOut translator (lane B, after VP.4 and VP.1)
- D2: plugin instrument receives notes from the slot's events (note stages first: the arpeggiator works in front of a
  plugin); Mpe / Tuning / Raw modes; sub-block pitch points every 32 frames for moving notes; MPE allocator +
  stealing; pq/tuning/mpe.h shared with midi_export.h; Gain → pressure / volume expression.
- Tests: pq_test_synth log for each mode: an Hz clip in 31-EDO and the same clip converted to Midi give identical
  logged (key, retune) streams (the "interchange cleanly" oracle) and identical rendered pitch (≤ 0.3 ¢ Mpe, ≤ 0.01 ¢
  Tuning); a bend/vibrato curve → points at 32-frame stride matching effectiveNoteCurve; 20 overlapping notes in Mpe →
  15 channels, oldest stolen, no stuck notes; Raw → keys only; RtScope allocation test of PitchOut; chaos-pool run.
- Verify: `-Affected -Slow` + ship pq_bench_dsp link; bench: PitchOut for 64 held static and 16 moving notes per block.
### VP.6 Editors: window and node 👁 (lane B, after VP.4)
- D3 "Editors": per-device toggle (title-bar button + device menu), owned top-level window, projected node editor
  (hidden host window + WGC capture → Vulkan texture, input forwarding, popup relocation, scale-on-zoom), resize both
  ways, DPI, focus rule (Q?-VP-l), editor closed on device delete /
  track delete / project close before the instance is destroyed. REVIEW.md entry.
- Tests: pq_tests_app with pq_test_synth's editor (draws a known pattern, logs received mouse/key messages with
  client coords, opens a popup menu on right-click): captured texture matches the pattern at zoom 0.5 / 1 / 2.3;
  a click on the face at zoom 2.3 arrives at the right client coords; drag keeps capture; popup appears at the mapped
  screen point; no capture session while off screen; resize request → node resized; close on delete (no dangling
  HWND). Live check with real plugins (Surge XT, Vital, a JUCE and a VSTGUI plugin; workers drive only their own app
  process) recorded in REVIEW.md, with which ones need the window-editor flag. Verify: app test exe.
### VP.7 Browser, library and UX (lane B or A, after VP.4)
- Browser category "Plugins" (Instruments / Effects, by vendor, format badge; from the scan cache, through
  pq/library's index as a virtual place), drag/double-click to add, Rescan in Preferences + folders, failed list, device
  panel for plugins (exposed params as knobs, "+ expose" picker, pitch-out setting, editor toggle), presets save state.
- Tests: pq_tests_views (browser lists the test plugins, drag onto a track adds the device). Verify: views row.
### VP.8 Scala export (lane A, after VP.2; small, any time)
- Exists: `tuning::writeScl` / `writeKbm` (scala.h), unused. Missing: `TuningDef → ScalaScale (+ KeyboardMapping)` for
  every tuning kind (EDO: cents steps; MOS/MODMOS: its degrees in cents, generator-exact ratios where JI; Scala defs:
  their own scale + kbm; JI sets: ratios) in document, and File / tuning menu "Export .scl/.kbm" (SDL save dialog, the
  existing kScalaFilter in shell_app.cpp). Tests: round trip parse(write(def)) == pitches for each kind (pq_tests_document).
  Verify: document row (`-Affected`).
### VP.9 MIDI/CC → parameter mapping, MIDI learn (lane A, after VP.8; no existing implementation found)
- Model: `Project::controlMappings` (`ControlMapping{port (any or name), channel (0 = any), source CC n | PitchBend |
  ChannelPressure | NoteVelocity(key), target (device id, param name — plugin `p<id>` too), min, max, takeover
  Pickup | Scale | None}`), commands; MIDI Map mode Ctrl+M (SPEC §9.7: highlight mappable controls, click a control,
  move a controller). RT: `LiveRouteImage` gains a sorted mapping table (port, channel, source) → (param slot, range);
  `LiveInput::process` (engine preamble, before the graph: contract item 3) writes the param block; the value goes back
  to the UI through a SPSC ring so the document follows (coalesced, one undo step per gesture; Q?-VP-j). Key Map mode
  Ctrl+K: same with computer keys (toggle/momentary). Mappings as modulation signals (SPEC §9.7 line 2) later.
- Tests: pq_tests_engine (CC → param slot value at the block, takeover modes, RtScope), pq_tests_app (map, move,
  save/load). Verify: `-Affected -Slow` (live input is RT).
### VP.10 MPE controller input (lane A, after VP.9)
- Today: live_input.h tracks bend per (source, channel) and freezes it at note-on in Hz mode; no MPE zones, no
  pressure / CC74. Add: zone config from MCM (RPN 6 on ch 1 / 16) or a per-port Preferences override; member-channel
  bend (range from RPN 0, default 48) → per-note Pitch events (Keys mode: the Degree + a bend; Hz mode: the frozen
  Cents + a bend), master-channel bend applied to all; pressure / CC74 → new NoteEvent expression kinds and voice
  signals `voice.pressure` / `voice.timbre` (Q?-VP-k); recording writes NoteCurves.pitch breakpoints (decimated,
  ≤ 1 point / 5 ms, error ≤ 1 ¢) and new `pressure` / `timbre` curve lists; PitchOut forwards them to plugins
  (MPE: channel pressure / CC74; Tuning mode: note expression pressure / brightness).
- Split if large: VP.10a pitch (curves exist), VP.10b pressure/timbre. Tests: pq_tests_engine (MCM detection, two
  notes bent independently, Hz-mode bend after note-on moves the note, RtScope), recording → curves round trip.
  Verify: `-Affected -Slow`.
### VP.11 MTS-ESP master + MtsEsp pitch-out (lane B, after VP.5)
- Master (MTS-ESP SDK Master sources, 0BSD): loads LibMTS.dll dynamically; absent → Preferences "MTS-ESP master"
  greyed with the reason; refuses when another master is registered (MTS_CanRegisterMaster), reinitialise option.
  Table = the 128-key Hz of the source track's key map (InputPitchMap). **Which tuning wins (Q?-VP-h)**: a project
  setting "MTS-ESP source" = the project default tuning (default) or one track; plugins on tracks with another tuning
  in MtsEsp mode get their own MIDI channel and that track's table through multi-channel tables
  (MTS_SetMultiChannel…), the default table being the fallback for clients without multi-channel support (warn on
  the device: "this plugin may follow the default tuning"). Updates: the engine publishes changed tables per block
  (seqlock); a below-normal thread pushes them to LibMTS (≤ 1 ms behind; never a third-party call on the audio
  thread; Q?-VP-i). Hz-clip notes off the key table in MtsEsp mode play the table pitch (counted on the device).
- Tests: a fake LibMTS (test DLL with the same exports) records tables: tuning change → table; tuning signal morph →
  table updated per block; absent DLL → greyed, no crash. Verify: `-Affected`.
### VP.12 Review (milestone critique; after VP.1–VP.11): code, UI, CPU; live check with a real VST3 and CLAP synth.

Order: A: VP.1 → VP.2 → VP.8 → VP.9 → VP.10. B: VP.3 → VP.4 → VP.5 → VP.6 → VP.7 → VP.11. VP.8/9/10 never block
the plugin path; VP.7 may move to lane A if A runs ahead. Orchestrator `-Full` after VP.11.

## Open questions (defaults taken unless the user says otherwise)
- Q?-VP-a Midi note representation: PitchKind::Key {key, offsetCents} (default) vs Degree + offset side table.
- Q?-VP-b Key → pitch: the track's NoteInput / InputPitchMap, shared with live input (default) vs a per-clip key map.
- Q?-VP-c Plugin block: sixth kind "plugin:<format>:<uid>" (default) vs meta:plugin (blocked by fixed meta signatures).
- Q?-VP-d Params: all addressable, ParamSlots only for exposed ones, cap 256 (default) vs all params as slots.
- Q?-VP-e Editor edits → document params, one undo step per gesture; plugin state not in undo (default).
- Q?-VP-f Crossfade: the plugin runs once per block; the fading image reuses its cached output (default) vs no
  crossfade on units with plugins.
- Q?-VP-g Plugins refused per voice and on delay-free cycles (default) vs allowed in loops with sub-block calls.
- Q?-VP-h MTS-ESP source: project default tuning + per-track multi-channel tables (default) vs one chosen track only.
- Q?-VP-i LibMTS calls from a below-normal thread fed per block (default) vs from the audio thread under RtTrapSuspend.
- Q?-VP-j CC mapping: RT param write in the preamble + document follows via ring (default) vs document-only (latency).
- Q?-VP-k MPE pressure/timbre: new voice.pressure / voice.timbre + NoteCurves lists (default) vs pitch only for now.
- Q?-VP-l Focus: a node editor keeps keyboard focus only while clicked into; Esc / click outside returns it; app
  transport keys (Space) forwarded when the plugin does not consume them (default).
- Q?-VP-m Plugin threads: no worker pinning, any audio worker may call an instance (default) vs pin plugin units to
  one worker (some plugins misbehave across threads; add a per-plugin "pin" flag only if seen).

## Risks
- PitchKind::Key touches every pitch switch (43 files) and the resolver's hot path; VP.1 is larger than it looks.
- VST3 SDK hosting sources under /MT and our warnings level; MSVC /LTCG with SDK code; SDK's CMake not used.
- Projected editor: which hidden placement WGC still captures; plugins reading the real cursor / raw input, drag and
  drop, IME text fields, tooltips positioned off-screen; capture latency (~1 frame); some editors ignore set_scale.
  Fallback per plugin: the window editor. Needs a real-plugin check (VP.6, VP.12).
- Third-party process calls are outside RT guarantees (allocate, lock, take ms): a bad plugin stalls its task and can
  push a block late; only the CPU meter shows it. Some plugins misbehave when called from varying threads (Q?-VP-m).
- Determinism oracle holds only for the test plugins; real plugins are not bit-exact across runs.
- Tuning-mode availability: few plugins implement VST3 kTuningTypeID / CLAP tuning expression; Mpe is the common path.
- Plugin latency changes force a unit recompile + PDC re-plan (a glitch on change).
- MTS-ESP: one master per system (another DAW may own it); multi-channel table support in clients is optional.
- Missing plugins / failed scans must never block loading a project (pass-through + kept state).
