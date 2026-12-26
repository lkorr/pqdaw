# The shared test main (OPT J3). MT.6: its 2-thread chaos pool (pq/core/parallel_test.h) injects 0 … 20 µs before each task
# only in the executables whose tests render the engine itself (CHAOS: engine, project, timeline, playback); elsewhere it
# keeps the random ready order without the delays (they cost pq_tests_views 14 → 78 s). The determinism oracle
# (test_parallel*.cpp) sets its own delays.
pq_add_test_main(pq_doctest_main)
pq_add_test_main(pq_doctest_main_chaos PQ_TEST_CHAOS_DELAY_US=20)

# Toolchain smoke tests: prove the compiler, CRT, and LLVM ORC JIT link and run.
pq_add_test(pq_tests_smoke
  SOURCES smoke/test_toolchain.cpp smoke/test_llvm_jit.cpp smoke/test_cpu_baseline.cpp
  DEPS pq_core pq_llvm)

# Module test suites are added below as modules appear, e.g.
#   pq_add_test(pq_tests_core SOURCES core/test_spsc_ring.cpp DEPS pq_core)

pq_add_test(pq_tests_core
  SOURCES
    core/test_result.cpp
    core/test_id_map.cpp  # SS.8b
    core/test_alloc_trap.cpp
    core/test_sys_trap.cpp  # SW.B4
    core/test_aligned_buffer.cpp
    core/test_rt_heap.cpp  # PF.4b
    core/test_spsc_ring.cpp
    core/test_mpsc_queue.cpp
    core/test_epoch_reclaimer.cpp
    core/test_denormal_guard.cpp
    core/test_fast_math.cpp
    core/test_time.cpp
    core/test_clip_time.cpp
    core/test_grid.cpp
    core/test_time_warp.cpp  # GR.1: time warp properties (fwd / inv, cursor, compile, clipping, RtScope)
    core/test_math_time_rt.cpp
    core/test_stable_id.cpp
    core/test_rt_log.cpp
    core/test_tap_ring.cpp
    core/test_voice_tap.cpp  # TMM.2: voice taps (records, stride sampling, lossy reads, the reader)
    core/test_clip_envelope.cpp  # SW.2: ClipEnvelopeRun against the exact clip envelope law
  DEPS pq_core)

pq_add_test(pq_tests_tuning
  SOURCES
    tuning/test_rational.cpp
    tuning/test_monzo.cpp
    tuning/test_edo.cpp
    tuning/test_resolve.cpp
    tuning/test_mos.cpp
    tuning/test_mos_fixtures.cpp
    tuning/test_tuning_rt.cpp
    tuning/test_scala.cpp
    tuning/test_scale_tuning.cpp
    tuning/test_ji.cpp
    tuning/test_ji_fixtures.cpp
    tuning/test_ji_generate.cpp  # TW.2a: harmonics, primodal, fifths, 5-limit, diamond, typed ratios
  DEPS pq_tuning nlohmann_json::nlohmann_json)

# media (T5.1, T5.2): probing, decoding (bit-exact lossless, lossy SNR, random seeks), malformed files (+ a `slow`
# mutation fuzz), content hashes, the sample pool and RT-safe disk streaming (RtScope, two-thread stress, the
# 64-stream realtime run in `perf`). Fixtures: tests/media/fixtures (tools/fixtures/make_audio_fixtures.py).
pq_add_test(pq_tests_media PERF
  SOURCES
    media/test_probe.cpp
    media/test_decode.cpp
    media/test_malformed.cpp
    media/test_stream.cpp
    media/test_waveform.cpp
    media/test_transients.cpp  # T6.3: onset detection (labelled fixture F-measure), its disk / memory cache
    media/test_tempo_detect.cpp  # T6.8: tempo detection (20 labelled loops ±1 BPM), confidence, its caches
    media/test_pitch_detect.cpp  # SM.7: root pitch (tones, missing fundamental, plucked string, vibrato ±5 ¢; noise / drum unpitched)
    media/test_flac_writer.cpp  # EX.3: FlacWriter (libFLAC) round trips through dr_flac, 16 / 24-bit bit-exact
  DEPS pq_media pq_engine pq_doc)  # pq_doc: the content hash is checked against doc::fileIdentity

# Child process for the "default handler aborts with a stack trace" test: links the trap, no handler.
add_executable(pq_alloc_trap_abort_probe core/alloc_trap_abort_probe.cpp)
target_link_libraries(pq_alloc_trap_abort_probe PRIVATE pq_alloc_trap)
pq_target_defaults(pq_alloc_trap_abort_probe)
add_dependencies(pq_tests_core pq_alloc_trap_abort_probe)
target_compile_definitions(pq_tests_core PRIVATE PQ_ALLOC_TRAP_PROBE=pq_build_alloc_trap_probe)
include(${CMAKE_CURRENT_SOURCE_DIR}/core/queue_mutation.cmake)
# ui: draw list, PNG, damage, text, line primitives, colormaps (CPU) and the offscreen Vulkan path incl. the
# test-pattern / text / lines goldens (GPU). PQ_ASSETS_DIR: the bundled fonts.
pq_add_test(pq_tests_ui PERF
  SOURCES
    ui/test_draw_list.cpp
    ui/test_primitives.cpp
    ui/test_image.cpp
    ui/test_render.cpp
    ui/test_text.cpp
    ui/test_lines.cpp
    ui/test_colormap.cpp
    ui/test_layout.cpp
    ui/test_widgets.cpp
    ui/test_hidpi.cpp
    ui/test_controls.cpp
    ui/test_control_affordances.cpp  # T4.16a: cursors, wheel, double-click default, typed numbers
    ui/test_partial_redraw.cpp
    ui/test_tile_atlas.cpp
    ui/test_picture_atlas.cpp  # LOD.1: the picture cache's slots, eviction and jobs, no GPU
    ui/test_pictures.cpp  # LOD.1: the same through the real renderer, against a CPU reference
    ui/test_pipeline_cache.cpp
    ui/test_waveform.cpp  # T5.5: drawWaveform, the waveform-lod golden
    ui/test_drag.cpp  # T5.7: drag sessions (internal, external, ghost, auto-scroll)
    ui/test_radial_menu.cpp  # MX.1: the radial (bubble) menu through real dispatch, goldens
    ui/test_radial_controls.cpp  # SX.1: the radial menu's knobs, sliders, chips, toggles through real dispatch, goldens
    ui/test_radial_bands.cpp  # SX.5: the radial menu's Bands layout (rows around a rectangle, flips at the edges) through real dispatch
    ui/test_chord_lock.cpp  # T7.16b: Ctrl+CapsLock leaves the OS lock as it was (the restoring tap's events dropped)
    ui/test_frame_pacer.cpp  # OP.1: one present per compositor pass (the pacing decision, a model of the loop)
    ui/test_readout_clock.cpp  # OP.2: the readout grid (shared phase, pass alignment), readout timers in a tree
    ui/test_window_startup.cpp  # SW.8: SDL never loads Vulkan; the instance is made beside the window, surface from its HWND
    ui/thread_cpu.cpp
  DEPS pq_ui pq_ui_scenes)
target_compile_definitions(pq_tests_ui PRIVATE PQ_ASSETS_DIR=pq_build_source_assets_dir)

# app: CLI parsing (window, --screenshot, --list-devices, --sine, --play), the --screenshot command, the --play compile path.
# DC.1: dictation: phrases cut at pauses, the threads and states with a scripted microphone and recogniser.
pq_add_test(pq_tests_speech
  SOURCES
    speech/test_dictation.cpp
  DEPS pq_speech)

pq_add_test(pq_tests_app
  SOURCES
    app/test_cli.cpp
    app/test_play.cpp
    app/test_shell_app.cpp
    app/test_project_tabs.cpp  # TB.5: several projects in one window (ShellApp on the dummy video driver): open, switch, close, quit
    app/test_song_flight.cpp  # SS.3: to another song of the songs folder: read on the way, every way out, what is left behind
    app/test_song_picture_maker.cpp  # SS.2: the helper process that draws the songs' pictures (a stand-in for it: answers, deaths, hangs, idle), the editors' sizes from run to run
    app/test_dictation_report.cpp  # DC.1: dictation in the F12 report (scripted microphone and recogniser): panel, draft, Submit waits
    app/test_startup.cpp
    app/test_patch_preview.cpp
    app/test_probe_preview.cpp  # T4.5: probes and cost meters through the editor and the preview
    app/test_os_drop.cpp  # T5.7: the OLE drop target (CF_HDROP data object, effects, registration)
    app/test_os_drag.cpp  # T5.12: the OLE drag source's data object (CF_HDROP, lazy files), the drag-out temp folder
    app/test_autosave.cpp  # AS.1: the autosave policy on a test clock, its files, discard on save / new, the worker
    app/test_export_service.cpp  # EX.2: the Export Audio port (a tiny export on the worker, cancel, request mapping, settings)
    app/test_clip_midi_export.cpp  # MF.3: MIDI clips dragged out as .mid files (dragOutClips: the mode, free names, refusals)
    app/test_meter_ballistics.cpp  # OP.2: peak fall / hold / clip by time (the same at 30 and 60 Hz polls); readoutHz in the settings file
    app/test_playhead_clock.cpp  # VS.26: the playhead between two reports against the engine's timeline (jittering callbacks, two at once, gaps; every jump)
    app/test_plugin_editors.cpp  # VP.6: node editors (capture → texture at 3 zooms, input, popups, size, lifetime) and Window mode
    app/test_plugin_browser_app.cpp  # VP.7: browser Plugins → real instances, the + picker driving the plugin, presets with state, a real scan in Preferences
  DEPS pq_speech pq_app pq_ui SDL3::SDL3-static opengl32)  # (VP.6c: a GL window of the test's own; TB.5: SDL events)
# VP.6: the test plugins (tests/plugins/test_plugins) for test_plugin_editors.cpp.
add_dependencies(pq_tests_app pq_test_plugins pq_plugin_scan_child pq_song_picture_stub)
target_include_directories(pq_tests_app PRIVATE ${CMAKE_SOURCE_DIR}/src/app/src)  # TB.5: shell_app.h
target_compile_definitions(pq_tests_app PRIVATE PQ_TEST_PLUGINS_DIR=pq_build_test_plugins_dir
                           PQ_PLUGIN_SCAN_EXE=pq_build_plugin_scan_exe PQ_SONG_PICTURE_STUB=pq_build_song_picture_stub)
add_executable(pq_song_picture_stub app/song_picture_stub.cpp)
pq_target_defaults(pq_song_picture_stub)

# T3.17: project lowering and the playback link (golden render of tests/app/fixtures/playback, compile-count hooks,
# solo/mute vs effectiveAudible, topology swaps, the NullDevice end-to-end playhead); T2.6-fix1: the tuning signal in
# playback (tests/app/fixtures/tuning_automation, the bit-identical static render, live tuning params); T1b.4: the AOT
# seed and the disk cache under ProjectLink (a stock track compiles nothing; a second load of a project neither).
pq_add_test(pq_tests_playback PERF CHAOS VIEW_ENTRY SHARDS 4 SLOW_SHARDS 4  # T5.12: the 60-s clip render (perf)
  SOURCES
    app/test_playback.cpp
    app/test_playback_link.cpp
    app/test_listening_link.cpp  # VS.19: who is only listened to sounds as soloed in the mixer, bit for bit, without a compile; exports and saves know nothing of it
    app/test_listening_song.cpp  # VS.19: ... through random edits, frozen and sleeping tracks, the autosave, a parked project, another engine
    app/test_merge_eq_playback.cpp  # VS.46: two EQs with a Utility or an imager between them against the one they are put into: still bands and strokes, the difference and third octaves
    app/test_eq_brush_heard.cpp  # VS.49: the brush in the window with the link and a real-time engine: how soon a stroke is heard, Esc, let go
    app/test_eq_brush_playback.cpp  # VS.5: brush strokes through the real engine: the level of what was painted, no clicks
    app/test_playback_ir.cpp
    app/test_playback_semantics.cpp
    app/test_tuning_playback.cpp
    app/test_ji_playback.cpp  # T7.3 / T7.13: note curves, bends and JI groups (warps) play (lowering), chase
    app/test_groove_regions.cpp  # GR.6 / GR.12: track grooves through the link (own sections only, re-lowers nothing, automation owners)
    app/test_live_jit.cpp
    app/test_engine_fuzz.cpp  # SW.B3: seeded edits / transport-engine-device storms while playing (interp + tiered JIT), the app's refine path
    app/test_tuning_coverage.cpp
    app/test_jit_aot.cpp
    app/test_pan_laws.cpp  # TX.pan-laws: every pan law through the lowered mixer; a law change compiles its track only
    app/test_device_chains.cpp  # T4.1: device chains through the link (migration bit-identity, unit compiles, hand-built graph)
    app/test_wires.cpp  # T4.7: modulation wires (audible LFO wire, hand-built graph diff 0, interpreter == JIT, loops, taps)
    app/test_patching.cpp  # TX.patching: Raw wires add in units, any output into any param / input at audio rate, free devices; MD.1 Depth wires
    app/test_groups.cpp  # TX.groups: Ctrl+G / Ctrl+Shift+G round trips (series = group bit for bit, interpreter == JIT, same document)
    app/test_instrument_off.cpp  # BR25-C2: every stock module behind a switched-off, deleted or moved instrument is silent (interpreter; slow: JIT), instruments there play, switching while a note is held
    app/test_bypass.cpp  # BP.1: a bypassed module in a circuit passes its main input (same shape) or gives its default
    app/test_pass_through.cpp  # TX.scope-sound: an analyser (any pass-through) never changes the sound: chain, group, free
    app/test_free_instruments.cpp  # TX.all-free-fix1: instruments / racks anywhere play by their cables; cross-track mixer cables
    app/test_panel_link.cpp  # GU.3: a panel's edits through the link (a setting drag compiles once, a control / curve point never, a shape once)
    app/test_state_reset.cpp  # MX.19: Reset of a block's running state (explosion, interp + JIT, no compile, the rest untouched, voices, lanes)
    app/test_math_drag.cpp  # PF.9: a knob dragged upstream of a Math circuit compiles nothing and never interrupts the audio
    app/test_parallel_playback.cpp  # MT.1: the determinism oracle over every project fixture (1 / 2 / every-core threads)
    app/test_nested_groups.cpp  # GU.2: nested groups / atom + value blocks / pasted block sets render as their references
    app/test_wire_isolation.cpp  # WI.2: one bad wire never fails a unit (cut wires, path breaks, retries)
    app/test_bool_real.cpp  # TX.bool-real: a bool into a real input converts (the user project, gate into gain / a control / a group terminal)
    app/test_instrument_groups.cpp  # IG.1-2: per note inside instrument groups (per-voice references), reducers, layering, cross-track, single-signal cables
    app/test_cross_track.cpp  # TX.cross-track: loops between tracks per sample (hand-written references), notes cables across tracks
    app/test_mod_all.cpp  # TX.mod-all: a wire into any param makes it live at audio rate (repro, the sweep over every device)
    app/test_module_presets.cpp  # GU.4: the Phase Accumulator / VCA presets render as the meta modules they replace; load conversion
    app/test_export.cpp  # EX.1: the export core (== --render, stems sum to the master, solo passes, loop, PDC, tail, cancel, dither)
    app/test_sleep_policy.cpp  # AF.3: which track falls asleep next (a fake clock), the renders' folder and its limits
    app/test_auto_sleep.cpp  # AF.3: heavy tracks fall asleep by themselves, through the link
    app/test_auto_sleep_songs.cpp  # AF.4: the policy on the user's songs
    app/test_render_marks_link.cpp  # AF.5: what the link tells the views of each track's render
    app/test_track_sleep.cpp  # AF.2: tracks that play their render, against a link where none does
    app/test_track_awake.cpp  # AF.1: why a track must stay live, both answers per reason; slow: the survey of the user's projects
    app/test_freeze.cpp  # FZ.2: frozen tracks through the link (master null vs live, one clip player, tempo re-render, cache reuse, the key)
    app/test_freeze_cache.cpp  # the renders of tracks no longer frozen: what goes when the project is opened, and all that stays
    app/test_render_edits.cpp  # FZ.4: Flatten / Bounce to New Track / Consolidate audio through the service (nulls, one undo step, stale, save / load)
    app/test_pitch_out_link.cpp  # VP.5: pitch out through the link (Hz / MIDI clip interchange, in tune, curves, expression, setting, Bounce's live state)
    app/test_mts_esp_link.cpp  # VP.11: the MTS-ESP master (fake LibMTS: tables, morph per block, multi-channel, refusal, absent) and MtsEsp pitch out
    app/test_wavetable_synth.cpp  # GU.8: the Wavetable Synth spawned at the notes; a chord plays, interpreter == JIT
    app/test_engine_modules.cpp  # GU.7: the Wavetable / Envelope modules render as their engines; the orbit's lowering tap
    app/test_noise_module.cpp  # NZ.1: the Noise module in a project (white unwired, Sync grid, On play vs Free, the display tap)
    app/test_stock_presets.cpp  # GU.10: the stock devices and the default instrument as group presets (renders vs the retired patches, interp == JIT)
    app/test_group_oversample.cpp  # TX.group-oversample: oversampled groups (linear == 1x spectrum, tanh aliasing, nesting, per voice, response == impulse, the setting)
    app/test_sidechain_link.cpp  # DY.2: a latent Kick cabled into Bass's input arrives aligned (Bass nulls), the total reported
    app/test_delay_tap.cpp  # DT.1: the Delay Tap renders (impulse at the time, half samples, stereo, sync at the tempo, a VCA feedback loop, a glide)
    app/test_lanes.cpp  # FD.2: lane cables render (8 per-lane delays after Merge, wide wires into controls, Unpack → Pack, a feedback loop, the refusals)
    app/test_spread.cpp  # FD.3: Spread renders (8 delay times after the curve / through Raw / Depth wires for every shape, N phases into a Phase Accumulator and the LFO)
    app/test_matrix.cpp  # FD.4: the Matrix renders (its entries at Mix 0 / 0.3 / 1, energy in = out for every N, stage count and a swept Mix, the feedback loop lossless / decaying / guarded, Soft Clip, the width refusal)
    app/test_lane_tabs.cpp  # FD.10 / FD.11 / FD.12: lane offsets and a live spread render (FD.12: an Even spread on an EQ Band's frequency on 8 lanes == 8 mono bands, All automated moves the range, an end moved while playing: no compile); (All automated or edited while playing moves every lane == mono paths at All + offset; an EQ Band on 8 lanes with 8 frequencies = 8 mono bands bit for bit, four hand-set lanes, a lane cable adds on top, an override edit while playing: no compile, only that lane)
    app/test_stereo_lane_modules.cpp  # SL.3 / SL.5: stereo-bound modules once per stereo lane (Utility, Compressor, Limiter, Envelope Follower, EQ L/R and M/S, Stereo Imager Lin / Min, Convolution Reverb: lane k == the module alone on lane k; a lane value moves lane k only; the lane mask; interpreter == JIT; 8 engines on one prepared IR; mono lanes still refused)
    app/test_lane_merge.cpp  # BR25.A: N mono lanes into stereo devices (Stereo Imager, Utility, Chorus, Compressor, reverbs), the mixers, a group with a Mix: heard as through a Merge, bit for bit
    app/test_lanes_on_controls.cpp  # BR25.A2: N lanes on a control of a module that takes left and right apart (Utility Gain, Imager Wide, Convolution Low Cut, Auto Filter, Chorus) or on a Mix: lane k == a module of its own; into the mixer left stays left; nine lanes refused
    app/test_lane_meters.cpp  # BR25.A3: an analyser inside a module that runs once per lane, at 1, 2 and 3 lanes: at its input the signal as it is, at its output what a Merge gives (Utility, Stereo Imager; the Mix); it changes nothing that is heard
    app/test_stereo_lanes.cpp  # SL.1: stereo lanes render (hard-left noise through Lanes → Matrix → Merge: right silent, Stages 1 … 4; lane-cable energy kept; a stereo Matrix == the mono Matrix per ear bit for bit; stereo Pack / Unpack jacks; a lane value / mask bit / live spread / Spread on lane k hits channels 2k, 2k + 1; interpreter == JIT; the kind conflict cut and healed; the Compressor's refusal words)
    app/test_lane_mask.cpp  # FD.5: the lane mask renders (two filters on halves of one cable = 8 paths, passing lanes bit for bit, a mask change keeps state, per-lane controls keep their lane, the new refusals, Saturator per lane)
    app/test_loop_bounds.cpp  # FD.1b: loops through the stock Delay Tap run on run-time bounds (the per-sample schedule's bits: Time swept to 0 and back, mode / sync / tempo, an 8-lane FDN with a Spread and a Matrix, a modulator; interpreter and JIT, blocks 1 / 37 / 64 / 1024)
    app/test_matrix_loop.cpp  # FD.9: the Delay Tap → Matrix loop at every N / stage count (g² per round trip, sub-blocked == per sample == JIT), N set for the whole lane cable in one step, a Matrix off its cable's N refused and healed
    app/test_vca_dc.cpp  # VC.1: the VCA DC in (uncabled + on == its gain signal bit for bit, folded; off silent; a cable overrides; per lane; interpreter == JIT)
    app/test_stereo_imager.cpp  # SI.1: the Stereo Imager through the link (bypass, reported latency, the EQ vs its curve, Swap, Wide, Pan, JIT, a curve change mid-play, sleep, thread oracle; BR.AA: Scale moved / cabled at runtime with no compile or re-design)
    app/effect_fixture.h  # CV.1 / SI.1: the impulse / noise / silence source group of the effect-module tests
    app/test_convolution.cpp  # CV.1: the Convolution Reverb through the link (silence, latency, built-in and sample IRs, prep, JIT, swap fade, sleep, thread oracle)
    app/test_reverb.cpp  # FD.6: the Reverb renders (RT60 at 500 Hz vs Decay per preset, damping, no ringing mode, echo density, mono, silence + sleep, interp vs JIT, 60 s stability)
    app/test_eq_render.cpp  # EQ.3: a band == a plain svf bit for bit per type; the EQ's L/R and M/S == Stereo with equal chains; chain B costs nothing in Stereo
    app/test_dynamic_band.cpp  # VS.11: a dynamic EQ band in the engine (off: node for node the static one; the law, channels, sidechain, automation, mono lanes, oversampling, switching without a click; the tap)
    app/test_dynamic_band_print.cpp  # VS.11: what a dynamic band did against a print of its track (a latency before, after and beside it, a Track Delay, a loop); which of its edits outdate a print
    app/test_dynamic_band_play.cpp  # VS.11: dynamic bands while bass and drums play, with the JIT (every edit: no click, no thump, settles to a fresh link's sound); a resting sidechain track; export == live; the cost per band (perf)
    app/test_compressor_module.cpp  # DY.4: the Compressor (static curve vs the formula, attack / release, lookahead latency, a sidechain ducking a pad; interp == JIT)
    app/test_multiband_split_module.cpp  # MB.1: the Multiband Split (flat sum at every count / slope, interp == JIT, Solo / Mute / Gain, band jacks' crossover points, setMultibandBands keeps named bands and their cables, undo)
    app/test_multiband_compressor_module.cpp  # MC.1: the Multiband Compressor (at rest the Split, the law per band, structural cost, factory values, band removal, sleep, interp == JIT)
    app/test_transient_detector_module.cpp  # TD.1: the Transient Detector (Bang → Envelope Trigger on the aligned audio with Lookahead 0 / 2 / 1 / 5 / 10 ms, latency, interp == JIT, Out = Bang, Amount 0 … 1, defaults)
    app/test_auto_fx.cpp  # FX.1: Auto Pan (balance law, tremolo depth, stereo phase) and Auto Filter (response vs cutoff, LFO opening it, dry, envelope closing it, what compiles)
    app/test_loop_frame_pair.cpp  # CP.4: a feedback loop through the Wavetable's region: JIT (per-frame pairs) == interpreter, on the chaos pool
    app/test_lfo_module.cpp  # LF.1: the LFO (shapes vs formulas, Random / Wander, synced note values, Jitter, Smooth, Hold, Retrigger Bar / Note, structural cost, interp == JIT)
    app/test_envelope_follower_module.cpp  # EF.1: the Envelope Follower (attack / release, Peak / RMS / dB, Env declared 0 … 1, a sidechain ducking a pad ahead of the burst with Lookahead, latency, literals, sleep; interp == JIT)
    app/test_math_module.cpp  # MX.2: every Math op vs its reference through the trace tap (interp + JIT), oversample region, (perf) off-screen cost; BR20.A: the ticket's Synth In → Math X * B → Phase Accumulator plays Hz × B per lane, `y = X` == In straight in
    app/test_trace_tap.cpp  # MX.7a: panel scopes bound to 4 / 8 / 27 signals: one trace_tap, slots aligned through the link (interp + JIT)
    app/test_limiter_module.cpp  # DY.6: the Limiter (no sample over the ceiling at every lookahead, true peak, release law, L-R, latency L + 6; interp == JIT)
    app/test_project_patch_cost.cpp  # T4.13: per-device CPU cost through the link (meters per unit schedule, attribution)
    app/test_voice_smooth.cpp  # AU.voices: no clicks at Play / note on / note off; voices end on time
    app/test_inspect_lifetime.cpp  # T4.x-fix-safety: cost meters and probe taps live as long as the images that write them
    app/test_racks.cpp  # GU.9: racks are parallel groups (renders vs the T4.8 racks' references, interpreter == JIT)
    app/test_audio_tracks.cpp  # T5.3: audio tracks (golden lowering text, clip slot, clip edits compile nothing)
    app/test_live_input.cpp  # T6.4: live MIDI input (live == drawn bit for bit in Keys / Hz across tunings, routes, keyboard, MIDI service)
    app/test_metronome_link.cpp  # T6.6: Track Delay ±480 through the link, a delay edit compiles nothing, metronome settings, Record counts in
    app/test_visualizer_paint.cpp  # VS.4: the paint EQ through the link (an edit of it outdates nothing, every printed column against the EQ its revision names)
    app/test_recording_link.cpp  # T6.7: recording through the link (audio bit-exact + latency placement, loop takes, punch, Keys / Hz notes, overdub)
    ui/thread_cpu.cpp  # (VS.1 perf: the worker's own CPU time)
    app/test_visualizer_fader.cpp  # VS.34: volume and mute outdate nothing of the track's own print, what was too quiet or muted is not turned up, the group is right again once the fader is back
    app/test_visualizer_clips.cpp  # VS.31: a clip that was moved, cut shorter, switched off or deleted leaves nothing of its print at its old place (of a group where no other one has a clip), and undo brings it back
    app/test_visualizer_sums.cpp  # VS.12: the sums of the Visualizer (antiphase, beats, the group and the master before and after their chain, latency, solo, edits)
    app/test_visualizer_added.cpp  # VS.52: only what the effects of a group or of the master add is heard, through the link: latency, edits, what ends it; prints and meters stay
    app/test_visualizer_late.cpp  # VS.15: painted over what a Track Delay (and latency) moves, with the real window: that hit gets quieter
    app/test_visualizer_service.cpp  # VS.1: the Visualizer's prints of the playing project (tones per track, latency, loop, jump, tempo, stop, edits, solo, the worker's sleep)
    app/test_visualizer_plugins.cpp  # VS.54: the Visualizer while a song's plugins are made one after the other (what none touches is printed at once, a track that waits for one and what hears it not before it plays)
    app/test_audio_in_link.cpp  # RT.2: recording from a track (a device, a mixer out, a source, a rack chain, Resampling; monitor; merged Ext. Ins)
    app/test_capture_link.cpp  # T6.9: Capture MIDI through the link (playing ±1 ms, stopped 97 BPM loop, Keys / Hz identities, Ctrl+Shift+C by key dispatch)
    app/test_audio_playback.cpp  # T5.4: audio clips through the link (golden audio-clips, streaming, idle units, edits)
    app/test_automation_record.cpp  # AR.1: automation recording by real dispatch (a Generator drag writes its lane; one undo step with the take; Automation Arm off)
    app/test_tuning_live.cpp  # TU.1: live retune by real dispatch (panel / wheel drags: the held note at every step, 0 compiles; EDO steps; T6.4b bend)
    app/test_comping_link.cpp  # T6.10: a take auditioned from its header (real dispatch) plays through the link, 0 compiles
    app/test_eq_link.cpp  # EQ.4b: the EQ displays in the app wiring (the curve after the circuit opens / closes the EQ; the link's lowering)
    app/test_midi_map.cpp  # VP.9: MIDI Map mode by real dispatch (learn, controller → param → document, takeover menu, Delete, save / load)
    app/test_drop_playback.cpp  # T5.7: a dropped file plays at once (the hover preloads it into the pool)
    app/test_clip_export.cpp  # T5.12: clips rendered for drag-out (== the solo render, WAV files; 60-s clip in perf)
    app/test_clip_waves.cpp  # SX.4: rendered waveforms (no envelope == the clip player's, cached wave, golden, perf 4-min Beats / Pro)
    app/test_warp_link.cpp  # T6.3: warp modes through the link (Tones in 31-EDO steps, Complex as Tones, Beats transients analysed and cached)
    app/test_own_slots.cpp  # VS.49: an edit of circuit and values at once: the graph that plays keeps its values until the new one is there
    app/test_device_automation.cpp  # T4.18: device / macro / chain / wire lanes reach the DSP, click-free, idle when stopped
    app/test_block_size.cpp  # PX.8: engine blocks 16 / 64 / 256 in 256-frame images (automation, a synced LFO across a wrap, note onsets)
    app/test_sampler_link.cpp  # SM.2: the Sampler's sample through the link (pin, publish, data edits, missing files); SM.5 its stretchers; SM.6 its grain tap
    app/test_sampler_group.cpp  # SM.3: the Sampler group through the Engine (= 0.5 x the bare engine, One-Shot, Slice by key, rewiring)
    app/test_drum_sampler.cpp  # DR.1: the Drum Sampler through the Engine (pad keys, velocity, chain mixer, voices end, choke groups)
    app/test_note_keytrack.cpp  # BR.AL: a note's Hz into a knob inside the instrument is per voice (In and note output; pitch-normalised Depth)
    app/test_meta_link.cpp  # TMM.3: meta modules through the link (a nested freq drag compiles nothing; chain instrument)
    app/test_visible_taps.cpp  # BR22.F: a tap somebody looks at keeps its signal running while nothing is heard; constants while stopped
    app/test_scope_link.cpp  # TX.scope: the Oscilloscope through the link (its tap: beat, note, signal; pass-through)
    app/test_spectrogram_link.cpp  # TX.spectrogram: the Spectrogram through the link (its tap, RtScope, a feed's columns, pass-through)
    app/test_module_latency.cpp  # BR17.G: an impulse through every stock effect module: no hidden latency
    app/test_rt_audit_modules.cpp  # SW.B5: every stock module + preset on the chaos pool under RtScope + the SW.B4 trap: no violations, finite
    app/test_br21b.cpp  # BR21.B: the strip (Mix + OS on every group: zero cost at defaults, the Mix law, aligned dry, every stock module, under folds)
    app/test_br21a.cpp  # BR21.A: audio / LFO tickets (late-play tone, Phaser at audio rate, saw sweep, rates to 0, synced LFO while stopped, delays from 0)
    app/test_fx2.cpp  # FX.2: Chorus-Ensemble, Phaser-Flanger, EQ Three (notches, comb, flatness, kills)
    app/test_lfo_idle.cpp  # LF.2: an unwired LFO's ops are watched (cost nothing unseen)
    app/test_sound_stays.cpp  # BR25.E: what is added to a path that plays never silences it; every stock module, every way of adding
    app/test_idle_devices.cpp  # CP.7: every stock module, alone and in pairs, sleeps in silence (the list of those that must not)
    app/test_note_clicks.cpp  # BR17.I: the ticket's velocity-scaled envelope plays without clicks
    app/test_au_fold.cpp  # AU.fold: the Wavetable fold in the default instrument (static, dragged, automated, cabled): no clicks, no aliasing
    app/test_meta_wavetable.cpp  # TMM.5: the Wavetable through the link (off-thread tables, click-free, alias suite, golden; taps → face dots)
    app/test_note_stage_render.cpp  # AP.7: the offline note-stage render == the engine's events; Flatten round trip, undo
    app/test_note_device_playback.cpp  # AP.2: a chord through an Arpeggiator renders stepped notes; a knob drag republishes nothing
    app/test_drum_seq_playback.cpp  # DR.3: Drum Sequencer → Drum Sampler (lowering, played steps under a 3L 5s section, engine == offline, edits reach the running stage, Flatten)
    app/test_arp_retune.cpp  # AP.8a: the arp plays on through every tuning change (drag, definition, clip / track switch), structural edits, tempo, reset
    app/test_als_playback.cpp  # an imported Live Set as it sounds: EQ bands in their chain, racks switched off pass once, no default synth, a VST3 state the loader takes
    app/test_plugin_link.cpp  # VP.4: plugin devices through the link (chain, rack, PDC, automation, fade / topology, state, CC, missing)
    app/test_link_recovery.cpp  # BR22.M: a unit that gains / loses its voices, slots freed at the publish, Reset and refused publishes continue no unit
    golden/golden_audio.cpp
  DEPS pq_app)
# VP.4: the test plugins (tests/plugins/test_plugins) for test_plugin_link.cpp.
add_dependencies(pq_tests_playback pq_test_plugins pq_plugin_scan_child)
target_compile_definitions(pq_tests_playback PRIVATE PQ_TEST_PLUGINS_DIR=pq_build_test_plugins_dir
                           PQ_PLUGIN_SCAN_EXE=pq_build_plugin_scan_exe)

# T3.18: the audio device manager (settings file, startup settings, device switching / hot-plug / ASIO driver resets
# over scripted devices, test tone, CPU meter). Real devices only with PQ_TEST_AUDIO_DEVICE=1.
pq_add_test(pq_tests_audio PERF  # T5.10: the cold preview start (perf)
  SOURCES
    app/test_stream_copy.cpp  # DO.1
    app/test_audio_manager.cpp
    app/test_engine_swap.cpp  # TB.2: AudioOutput::swapEngine under a running stream (a pumped device), Engine::settle
    app/test_project_parking.cpp  # TB.4: several links in one process: a recordings folder each, park / unpark (no polling, late publishes, the tail run)
    app/test_resident_memory.cpp  # PF.9b: the working-set floor (sizing, raise / lower, release, refusal; AudioOutput over a fake)
    app/test_preview_service.cpp  # T5.10: the browser preview through AudioOutput's cue source, Cue Out, library settings
  DEPS pq_app)

# views (T3.7): ViewContext (project I/O, undo, transport routing), the shell (layout, hotkeys, control bar), goldens.
pq_add_test(pq_tests_views PERF SHARDS 4 SLOW_SHARDS 4  # T4.13: the project patch view's wall-clock checks (64 tracks: paint, morph)
  SOURCES
    ui/thread_cpu.cpp  # (SW.P4: perf checks on the UI thread's own CPU time)
    views/test_view_context.cpp
    views/test_view_undo.cpp  # VS.32: undo steps a view has of its own (by real dispatch: what is one step, the order among edits, late ones and gestures) and the Visualizer's: every kind there and back, the glide, random steps
    views/test_note_preview.cpp  # AP.7: the roll preview (ghosts off the UI thread, debounced, Ghosts switch), Flatten (Ctrl+Alt+F), golden
    views/test_note_device_drop.cpp  # AP.2: the Arpeggiator dragged from the browser onto a notes cable (real dispatch)
    views/test_plugin_browser.cpp  # VP.7: the browser's Plugins, drag / double-click, the + picker, Preferences → Plugins, goldens
    views/test_node_editor_keys.cpp  # KB.2: clicked into, a node editor leaves the keys to the app (computer keyboard) and gets the rest; its keys button gives it every key
    views/test_plugin_strip.cpp  # PB.7: the node editor's parameter strip, Configure, the last touched param and its automation
    views/test_node_editor_size.cpp  # PB.5: a node editor is sized in world units (zoom never changes it), the corner grip resizes it (one undo step, saved)
    views/test_plugin_face.cpp  # PB.4: a plugin block not showing its editor is its face (Open editor, params, hover text), real dispatch
    views/test_arp_placement.cpp  # AR.1: the Arpeggiator from the Tab node menu, notes cables only (real dispatch), golden
    views/test_sample_place.cpp  # SM.8: audio files dropped on the circuit place / replace Samplers (real dispatch)
    views/test_sampler_face.cpp  # SM.10: the closed Sampler face (goldens, a hidden face's tap unread, the chevron)
    views/test_drum_sampler_face.cpp  # DR.1: the Drum Sampler face (goldens; pad click = select + audition, role menu, sample drop on a pad: real dispatch)
    views/test_spectrum_display.cpp  # TX.spectrum: the analysis feed, the spectrum plot, the Spectrum face, scenes, 8-display frame
    views/test_scope_display.cpp  # TX.scope: the feed's scope history, the Oscilloscope face, scenes, 4-scope frame
    views/test_tuner_display.cpp  # FX.3: the Tuner (tones in 12-EDO / 31-EDO / JI, history, letting go, the module's panel; golden)
    views/test_analyser_zoom.cpp  # BR.P: every analyser face's frame (vertices, uploads, textures) by canvas zoom
    views/test_eq_lines.cpp  # VS.4: the EQ lines in the spectrogram (real dispatch: click, drag, wheel, right click, Esc, undo, the strip), the predicted picture against the filter design and against filtered sound; costs
    views/test_dynamic_lines.cpp  # VS.11: dynamic lines and strokes in the Visualizer (real dispatch: the strip, the threshold from the sound, what it listens to, the strip's room), the line as strong as what the band does
    views/test_dynamic_turn.cpp  # VS.11: dynamic bands in the 3D view's front edge (the curves, the levels once, now); pictures with the engine's detector (slow)
    views/test_band_history.cpp  # VS.11: the kept gains of dynamic bands (latency, loop, tempo, stand still, second pass, watched only while followed)
    views/test_band_level.cpp  # VS.11: a print's level on a band's detector's scale, and the threshold made of it (against the kernel on every instrument); cost (perf)
    views/test_visualizer_cut.cpp  # VS.17c: the sound that is pointed at, cut on its own track (real right clicks in Flat, 3D and at the front edge; the highlight card's EQ button)
    views/test_visualizer_eq.cpp  # VS.4b: whose EQ is drawn on (track, group, master), the strip's menu, the highlight card's EQ button, opened from an EQ, Esc, the narrowest window; what is known of an EQ, overridden lanes, a Mix, rows that were cut away, an EQ over all sources; costs (perf)
    views/test_visualizer_eq_target.cpp  # VS.4b: whose EQ is drawn on when what is shown changes under the hand (a solo let go, one while a line is held, a frozen track)
    views/test_mark_lines.cpp  # VS.37: what the EQ tools draw over the spectrogram themselves, as pixels, flat and turned: nothing with the marks off but the one that is pointed at, selected or dragged; a line along each with the Lines switch; the menu
    views/test_edge_filter.cpp  # VS.35: a high-pass and a low-pass dragged in from the spectrogram's edges (real dispatch, every tool in hand: pulled in, a click, back out, taken again, undo, Esc, the slope, where nothing can be drawn)
    views/test_eq_shapes.cpp  # VS.42: the shapes of the EQ tools (real dispatch): the strip's menu and controls, lines, a filter's movement drawn with the brush, flat and in 3D, the pen; pictures
    views/test_eq_brush_tool.cpp  # VS.5: the EQ brush in the spectrogram (real dispatch: paint, size, Alt + drag, Esc; strokes selected, moved, made stronger, removed), the preview's gain, pictures, costs
    views/test_eq_eraser_tool.cpp  # VS.41: the eraser in the spectrogram (real dispatch, Flat and 3D: rubbed, clicked, Esc, undone), live, the strip
    views/test_spectrogram_display.cpp  # TX.spectrogram: the feed's columns, the Spectrogram face, its ring texture, scenes, 4-spectrogram frame
    views/test_view3d_display.cpp  # VZ.7: the 3D camera's projection, the waterfall / cloud stages, the faces, goldens at each view
    views/test_visualizer.cpp  # VS.2: the Visualizer window (source rule, colours, composing, the picture's upkeep; real dispatch: legend, zoom, scroll, follow, splitter; nothing while closed or still), goldens, pictures, costs
    views/test_visualizer_highlight.cpp  # VS.3: the Visualizer's highlight (shape, shares by known power, both gestures by real dispatch, the card), what the pointer is on, the line over outdated parts; goldens, costs
    views/test_visualizer_find.cpp  # VS.39: Find's brush (its outline against the discs it is made of, holes, unions, a loop's seam; real dispatch: paint, add, size, Esc, what is measured, in Flat, turned and in the stereo image; the strip; what is drawn again); pictures, costs (perf)
    views/test_visualizer_solo.cpp  # VS.19: the S buttons of the highlight's card (real dispatch: alone, the next, Ctrl, off; its end with the highlight; undo; the mixer's solo; heard only and "Show only soloed"; while the song plays; narrow cards); pictures
    views/test_visualizer_added.cpp  # VS.52: the S of what the effects add, in the card and in the mixer bar (the real shell and clicks): one or the other, its sign, Show only soloed, what ends it; pictures
    views/test_visualizer_follow.cpp  # VS.33: the Visualizer follows the arrangement's selection (the real shell, clicks on headers, clips and names; a hand at work, the tool, the highlight, solos, another project; the button)
    views/test_stroke_shown.cpp  # VS.27: who shows a painted stroke (the Visualizer flat, 3D and Front, the EQ's panel, its open circuit, the lane): one more, changed, half erased, taken back: every pixel that is another one was painted again
    views/test_visualizer_mixer.cpp  # VS.34: the small mixer along the Visualizer's bottom (the real shell and mixer; drags, clicks and keys on the strips and names; automation, a held fader's track that goes, solos, sizes, the meters), pictures
    views/test_visualizer_response.cpp  # VS.3: how the Visualizer's stereo image follows the sound: the card by real dispatch, rise and fall timed, range, hold, remembered
    views/test_visualizer_sum.cpp  # VS.12: Summed | After: the blend of the colours by known shares, antiphase, beats, what a chain adds, EQ edits, solo, the switches by real dispatch; pictures, costs
    views/test_visualizer_turn.cpp  # VS.10: the spectrogram that turns: from above the same picture pixel by pixel, never mirrored on the way, slices keep peaks, the EQ in the front edge, dynamic bands, real dispatch, nothing rendered flat or at rest; pictures, costs
    views/test_visualizer_land.cpp  # VS.13: the paint tools on the turned spectrogram (the pointer on the land; real dispatch: the same edits as flat, right button turns, Esc, lines from the front), the marks of lines and strokes in both views, their switch; pictures, costs
    views/test_visualizer_plane.cpp  # VS.25: the EQ as a plane over the 3D land: as high as the EQ's gain at random places, its scale, ribs and plumb lines, away at 0 dB, its ends in Flat and Front; real dispatch: the button, nodes, a stroke; nothing uploaded at rest
    views/test_visualizer_ahead.cpp  # VS.23: a loop in the turned spectrogram (no jump at its seam, what lies where) and what comes next lying before now (Ahead: seen, painted on, highlighted, nothing guessed; its switch); pictures
    views/test_visualizer_ease.cpp  # VS.30: the land's heights without what the analysis cannot tell (a tone as high as before and in its row, noise as its mean, a hit's slopes in the lows, a loop's seam, what is printed later)
    views/test_visualizer_whole.cpp  # the Visualizer's parts together: a name pointed at while the names change, the sum after After and after a group is made, the picture between two strokes that wait
    views/test_visualizer_takeback.cpp  # the Visualizer: what is edited is taken away while a button is held (frozen, deleted, undone, another project): the gesture goes back, whoever has it (tools, edges, nodes, the strip), flat and turned; real dispatch
    views/test_visualizer_stereo_now.cpp  # the Visualizer's stereo image of a song that does not play: prints through the EQs as they are now, against the same sound printed through them; After, a Track Delay, what is read again; costs (perf)
    views/test_waterfall_gpu.cpp  # VS.0: the Waterfall's terrain on the GPU (goldens, idle, two instances), the scrolling faces' motion, 1 / 4 playing (perf)
    views/test_stereo_display.cpp  # VZ.5: the feed's cross-spectrum stage, the Stereo Field / Stereo Image / Phase Scope faces, the scene
    views/test_loudness_display.cpp  # VZ.4: the feed's loudness stage, the Level Meter / LUFS Meter / Loudness History faces, scenes
    views/test_band_wave_display.cpp  # VZ.6: the feed's band / wave stages, the Band Levels and Waveform faces, scenes
    views/test_bug_report.cpp  # T5.x-bugreport: report.md round trip, the writer, the input ring, the pointer crop
    views/test_samples_ui.cpp  # T5.8: missing samples, relink, Collect All and Save through the ViewContext
    views/test_rendered_waves.cpp  # SX.4: rendered clip waveforms (key, sync, thread: debounce / cancel / stale / swap, budget, shutdown)
    views/test_waveforms.cpp  # T5.5: the views' waveform overviews (sync / worker + poster, caches, windows)
    views/test_shell.cpp
    views/test_shelved_views.cpp  # SV.1: the app without the Device view and the mixer view (real dispatch): their keys and menus gone; clip panel, header and Visualizer volumes, meters, circuit modes, blocks in the circuit, Create
    views/test_circuit_block_menu.cpp  # SV.1b: a block of the circuit renamed in place, saved as a preset / default preset, hot-swapped (real dispatch)
    views/test_fuzz_gestures.cpp  # SW.B2: seeded gesture fuzz through real dispatch (no crash / assert / popup left after Escape; save / load + undo / redo invariants)
    views/test_shell_affordances.cpp  # T4.16a: cursors of the shell, headers, mixer, tunings, prefs, MOS wheel; wheel; typed tempo
    views/test_arrangement.cpp
    views/test_arrangement_editing.cpp
    views/test_groove_circle.cpp  # BR22.L: the groove window's circle: markers dragged round it (snap, Shift, Esc, seam, nested ring), beside the mode drag
    views/test_arrangement_groove.cpp  # GR.8 / GR.12 / GR.14: the groove strip under the ruler (chip → draft, first warp stores, highlight / dim, node drag, swing, bracket, delete) and groove mode (row overlays: node drag, range → draft, section click, Esc; real dispatch), goldens
    views/test_arrangement_tiles.cpp
    views/test_track_colours.cpp  # BR25.B: new tracks and groups by the keys: a colour of their own; the palette's row in every theme
    views/test_arrangement_audio.cpp  # T5.6: audio clips in the arrangement, the audio clip view, goldens, perf
    views/test_takes.cpp  # T6.10: take lanes and comping (real dispatch: swipe, click, Up / Down, audition, delete, fold; notes), goldens, perf
    views/test_audio_clip_warp.cpp  # T6.8: warp modes and settings, warp markers, warp commands, Warp prefs tab (real dispatch), goldens
    views/test_clip_menu.cpp  # SX.2: the radial clip menu (button, Ctrl+Space, context entry; controls, parity with the panel; real dispatch), goldens
    views/test_piano_roll.cpp
    views/test_piano_roll_scale.cpp
    views/test_grid_menu.cpp  # GZ.1: the grid menu in the piano roll and on the control bar (real dispatch), the readout at two zooms
    views/test_piano_roll_ji.cpp  # T7.13: Is Harmonic (JI groups: guides, numbering, members, the active group), curve hit test, copy / paste of curves and groups (real dispatch), goldens
    views/test_piano_roll_pen.cpp  # T7.6 / T7.14: derived bends between notes, Ctrl+G, pen strokes, breakpoints, detune, Clear Bends (real dispatch), goldens
    views/test_piano_roll_groups.cpp  # T7.14: JI groups (Tune to JI switch + chooser, frames, warps, walk, proportion tool, Add Note at Ratio; real dispatch), goldens
    views/test_curve_render.cpp  # bug-curve-render: moving notes drawn cleanly at every zoom (roll paths in device px, vibrato bands, AA clip previews), goldens
    views/test_drag_scroll.cpp  # AU.6: drags past the visible part scroll along; a view scrolled under a drag keeps what is held (clips, selections, breakpoints, notes; real dispatch)
    views/test_piano_roll_note_ops.cpp  # BR.AK: the clip box's Legato / x2 / /2 / Arp [step] buttons (real dispatch)
    views/test_transform_menu.cpp  # TF.1: the transform menu (Ctrl+Q radial, popover preview / Enter / Esc / outside, Ctrl+Shift+Q, the button, the arrangement; real dispatch)
    views/test_piano_roll_keyed.cpp  # VP.2: the keyed 128-key roll of a MIDI clip (Hz | MIDI switch, draw / move / detune by keys, undo; real dispatch), golden
    views/test_piano_roll_vibrato.cpp  # T7.14: vibrato by dragging (the ~ grip, the envelope's corners; real dispatch), the path cache, golden
    views/test_piano_roll_groove.cpp  # GR.7: the Groove lane (V / C / G selector, the track's section under the clip: draft, node drag, swing, Reset, note drag; real dispatch), golden
    views/test_playhead_pace.cpp  # VS.26: the playhead's line on its pixel in every frame, looked at and drawn once per pixel (arrangement, roll), loop jumps
    views/test_piano_roll_playhead.cpp  # bug-roll-playhead: the transport's playhead in clip time, the ruler's scrub area, Follow (real dispatch), golden
    views/test_inline_circuit.cpp  # CI.1: a device's circuit in its frame / under its track's row (real dispatch)
    views/test_circuit_window.cpp  # CW.1: the floating circuit window (real dispatch: open, move, resize, shared selection, close)
    views/test_windows_keys.cpp  # BR22.A: S tap solo, held Ctrl+D, Tab at the pointer, window stacking, track click, dropped cable, sends (real dispatch)
    views/test_clip_slide.cpp  # BR25.D: Ctrl + Shift-drag slides a clip's content (real dispatch: grid, Alt, several clips, Esc, undo; the picture while dragging)
    views/test_clip_clicks.cpp  # BR25.D: a click anywhere on a clip puts the marker at the nearest division, quick clicks too (real dispatch)
    views/test_warped_wave.cpp  # ZW.8: where the sample view's waveform comes from: passes, the render, the one before stretched, the sample
    views/test_sample_window.cpp  # ZW.1 / ZW.2: the sample window (real dispatch: open under the clip, part of a clip, several clips, drags, ×, docked), goldens
    views/test_clip_window.cpp  # PR.1: the floating clip editor (real dispatch: open, edit, move, resize, retarget, pin, close)
    views/test_themes.cpp  # TH.1: theme presets (a golden per preset, switch == built-in-theme, Preferences → Theme by real dispatch)
    views/test_piano_roll_help.cpp  # KB.help: the ? button and the help panel (real dispatch: open / close, keys, scroll, keys from the loaded keymap), goldens
    views/test_hotkey_sheet.cpp  # HK.1: Shift + letter opens the windows, the hotkey sheet (real dispatch), its table against the default keymap
    views/test_macro_mode.cpp  # T8.1: macro mode (real dispatch: toggle chord, layers, the just-from-a-JI-note rule, pointer anchor, lock, undo ring, presets, the trainer's BFS fixture), goldens
    views/test_mos_chart.cpp
    views/test_mixer.cpp
    views/test_track_selection.cpp  # BR25.B: Shift / Ctrl+click on headers and strips, Ctrl+D / C / X / V / Delete on tracks, the frame (real dispatch)
    views/test_listening.cpp  # VS.19: a solo that is only listened to (ViewContext::listen): the mixers' S buttons by real dispatch, undo, deleted tracks, saves; random steps against a model
    views/test_mos_wheel.cpp
    views/test_ji_pane.cpp
    views/test_automation.cpp
    views/test_audio_prefs.cpp
    views/test_render_marks.cpp  # AF.5: the icon of a track's render in the header and the mixer strip, golden
    views/test_freeze_views.cpp  # FZ.3: Freeze / Unfreeze Track (real dispatch: menus, a group, arm, a refused drag, the status line's Unfreeze, header status by generation, the Device view's veil), goldens
    views/test_export_window.cpp  # EX.2: the Export Audio window (real dispatch: rows, Export → job, progress, Cancel, selection, settings), golden
    views/test_look.cpp
    views/test_tunings_ui.cpp
    views/test_circuit.cpp
    views/test_patch_editor.cpp
    views/test_circuit_editor.cpp
    views/test_circuit_probes.cpp  # T4.5: probes and cost meters in the circuit editor
    views/test_device_chain.cpp  # T4.1: the Device view (chain edits, generic panels, the panel hook, golden)
    views/test_wiring.cpp  # T4.7: cables (jack → knob drags, across tracks, scrolling, badge, rings), golden
    views/test_project_patch.cpp  # T4.13: the project patch view (graph match, layout, edits, morph, zoom), goldens
    views/test_band_automation.cpp  # TL.6: automated controls in the band view follow the playhead (mixer, panel, meta face)
    views/test_tuning_block.cpp  # BR.tuning-block: the MIDI bands' tuning blocks (model, open by double-click, hardness drag, Z, lit notes), golden
    views/test_midi_map_ui.cpp  # MM.1: MIDI Map made visible (control-bar switch + list, canvas pick, mixer MIDI Learn, list edits): real dispatch
    views/test_groove_block.cpp  # GL.2: the bands' groove blocks (model, open by double-click, Create, modes by buttons / ring drag, layer switch, the hand), goldens
    views/test_lane_edit.cpp  # TX.lane-edit: the lane windows as the arrangement's editing surface (gestures, keys, automation), golden, perf
    views/test_nested_groups_view.cpp  # GU.2: capsules in capsules, the instrument group's look, nest / unnest, copy / paste, group presets from the node menu (real dispatch), golden
    views/test_group_panels.cpp  # GU.3: element goldens, a group drawn as its panel (circuit, Device view + inspector), every element edit through real dispatch
    views/test_reset_module_view.cpp  # RD.1: Reset to Default in the block / frame menus (real dispatch)
    views/test_math_reset.cpp  # MX.19: the Math face's Reset button and the block menu's Reset State (real dispatch, no undo step), golden
    views/test_math_face.cpp  # MX.3: the Math face (op circle → radial menu → op swap, typed values, visibility, one tap consumer) by real dispatch, goldens
    views/test_math_circuit_area.cpp  # MX.11: the circuit area on the Math face (inner modules as real blocks; LOD; edits inside by real dispatch), goldens
    views/test_transient_face.cpp  # TD.2: the Transient Detector face (goldens, the scroll scope with bang ticks, the Threshold line dragged), the Envelope Mode chips
    views/test_multiband_face.cpp  # MB.2: the Multiband Split face (goldens 3 / 5 bands / solo, the analytic curves, handle / dot / S / Bands chip by real dispatch)
    views/test_multiband_compressor_face.cpp  # MC.1: its face (golden, the level strip's edges and blocks, a band's remove button by real dispatch)
    views/test_trace_scope_wide.cpp  # MX.7a: a wide trace tap's feed (28 channels), 8 scopes each drawing its slot of one tap
    views/test_lanes_face.cpp  # FD.2: the lane modules placed by Tab / Enter, the N chip, lane jacks and a lane cable by real dispatch; face and cable goldens
    views/test_spread_face.cpp  # FD.3: the Spread placed by Tab / Enter, its handles, shape cells, seed, N chip and N on connect by real dispatch; face golden
    views/test_matrix_face.cpp  # FD.4: the Matrix placed by Tab / Enter, its N and Stages chips, Guard, the Mix and Smear knobs by real dispatch, opened to its stage groups; face goldens
    views/test_lane_mask_dots.cpp  # FD.5: the lane dots by real dispatch (FD.10: double-click on / off, one undo step; no drag-paint, no solo), golden lane-mask-dots
    views/test_lane_strip.cpp  # FD.13: the lane strip scales with the module (hits match drawing at three zooms), an EQ on 8 lanes grabbed by body / header, hover help (info line); goldens
    views/test_lane_tabs.cpp  # FD.10 / FD.11 / FD.12: the spread column by real dispatch at three zooms (tool, range drag, Alt one end, shapes, re-roll, Clear, Esc), spread knob ticks / band, goldens lane-spread-all / -lane; LV.1 lane values on the tempo slider, a strip slider and a number box (ticks, the range drag), goldens lane-values-delay / -slider; lane tabs by real dispatch at three zooms (a lane tab / All / Esc / empty canvas, double-click on / off, a dial drag edits only the lane or on All every lane, knob ticks, the tab menus, the page flip), every host's panel target, goldens lane-tabs-lane / lane-tabs-all
    views/test_fd9.cpp  # FD.9: the lane dots at three zooms, an N chip sets its whole lane cable, a Matrix on a stereo cable (refusal on the module, Wrap in Lanes / Merge), groups open only from their menu; real dispatch
    views/test_stereo_lanes.cpp  # SL.2: stereo lanes in the views by real dispatch (Stereo | Mono cells and the block menu switch the cable, the N chip offers 2 | 4 | 8, tabs / dots / ticks / the response page count lanes, a stereo Pack jack); goldens
    views/test_lane_meta_data.cpp  # SL.5: a Stereo Imager on 4 stereo lanes by real dispatch (lane tab + stroke = that lane's own curve only, one undo step, All's ghost, Reset lane curve; Spread drag on Scale; a lane page's Scale offset; BR.AA: a Convolution Reverb's Stretch data knob the same way)
    views/test_convolution_face.cpp  # CV.2: the Convolution Reverb face by real dispatch (IR menu presets, Start / Reverse on the IR display, Sample… through the picker); golden convolution-face
    views/test_stereo_imager_face.cpp  # SI.2: the Stereo Imager face by real dispatch (freehand stroke = nodes + one undo step, a backtracking stroke, node drag / delete / add, the menu's presets and Reset, Scale live + mirrored); golden stereo-imager-face
    views/test_reverb_face.cpp  # FD.6: the Reverb placed by Tab / Enter, its preset chip, N chip and six knobs by real dispatch, opened it shows its modules; golden reverb-face
    views/test_chain_buttons.cpp  # SV.2: a rack's chain in the circuit: M and S on its block and in its menu (real dispatch: undo, selection, nested, copied, imported from a Live set), a silent one veiled; SV.3a: Delete on the soloed one, the other plays
    views/test_bypass_button.cpp  # BP.1: the Bypass button on every module face (real dispatch: click, selection, undo, capsule strip), goldens
    views/test_module_faces.cpp  # GU.5b: the modules' old faces from rich elements (dial markers as curve points), an opened group as a circuit, goldens
    views/test_cable_source.cpp  # DY.2: the cablesource picker by real dispatch (pick / clear = one step; a hand-drawn cable shows)
    views/test_delay_tap_face.cpp  # DT.1: the Delay Tap's tempo slider (gravity, magnet, ms / note switch, sync steps) by real dispatch, goldens
    views/test_stock_panels.cpp  # GU.10: the stock presets closed as their panels (goldens)
    views/test_project_tabs_strip.cpp  # TB.6: the project tabs in the menu bar's row; golden project-tabs
    views/test_help_audit.cpp  # SW.U2: every interactive element of every built-in module's panels has help (more than its readout)
    views/test_keyboard_audit.cpp  # SW.U4: panels, menu bar, context menus and the project patch reached and operated by keys
    views/test_engine_elements.cpp  # GU.7: the engines' faces as rich elements, the modules' panels, harmonic / envelope drags
    views/test_panel_window.cpp  # GU.5: the panel window (open / move / resize / minimise), send to panel (button, P, drag), the editor and inspector, mod-source cables, link lines, goldens
    views/test_forwarding_target.cpp  # AQ.13: what an embedded panel and a ghost are told: every PanelTarget function
    views/test_panel_embed.cpp  # GU.6: a child group embedded on its parent's panel (send, play, rename, move out), break apart, any depth, golden
    views/test_panel_folds.cpp  # SM.9: the oval face shape (plate, hit, orbiting ports) and fold sections (fit, view state, re-layout), goldens 1x / 2x
    views/test_item_strip.cpp  # VS.45: a strip of columns that folds (the EQ's bands): a node brings its column, the fold's click, the bar, cables into hidden columns
    views/test_arp_panel.cpp  # AP.6: the Arpeggiator's panel (goldens: default, Ratio, Harmonic Walk, Pulse, lanes playing; real-dispatch lane drags, length, unit, folds)
    views/test_drum_seq_panel.cpp  # DR.4: the Drum Sequencer panel (goldens; the bar = the stage offline; knob drag / Feel menu / bar chip through real dispatch; the Drum Machine preset)
    views/test_wavetable_synth_panel.cpp  # GU.8: the Wavetable Synth panel on each tab (goldens), a tab click in the patch view
    views/test_groups_view.cpp  # TX.groups: Ctrl+G / Ctrl+Shift+G in the circuit, capsules, the Device view group panel, goldens
    views/test_islands.cpp  # IS.4: the circuit as islands: the model of every fixture, places, one layout to the other and back, input
    views/test_islands_camera.cpp  # IS.5: the whole song in the circuit window by its events: opening, going about, Zoom out, the layout switch, edits
    views/test_islands_group.cpp  # IS.8: an opened group there: its strip, its buttons by its name, names typed over
    views/test_box_names.cpp  # IS.8b: gain, tanh … keep their name at every zoom
    views/test_step_in.cpp  # NV.1, NV.2: clicks that go into an island, Q out again; a window as large as the app
    views/test_space_geo.cpp  # SS.1: the songs around the open one, as geometry
    views/test_song_space.cpp  # SS.1: … seen, gone to and moved, through the window's events
    views/test_song_space_worker.cpp  # SS.1: the folder read off the UI thread, how often, what a change does
    views/test_song_picture.cpp  # SS.2: the pictures of the songs out there: their files, the store of those in sight, the painter
    views/test_leave_card.cpp  # SS.4: Save and Go / Keep It Open / Don't Save: each answer, and nothing else meanwhile
    views/test_island_light.cpp  # PL.1: what sounds glows, over the finished picture
    views/test_warn_marks.cpp  # IS.8d: what is wrong with a block is marked at every zoom
    views/test_group_orders.cpp  # IS.8c: groups opened and closed in any order: nothing on another, the signal left to right
    views/test_islands_drag.cpp  # IS.7a: drags in it that change the circuit: onto a cable, a block, another island, a copy, a track
    views/test_islands_places.cpp  # IS.7b: blocks, mixers and tracks put by hand, Reset Layout, undo and its picture, a double click into a group
    views/test_island_shapes.cpp  # IS.16: where the islands lie: each row on its side, the rest in order round it, homes, shuffles; random songs (slow)
    views/test_islands_sides.cpp  # IS.16: … by the window's events: the master's and a group's row moved, Mixer Side, Shuffle, Order, what arranges and what not
    views/test_path_bar.cpp  # IS.5: the bar over it: steps, menus, the switch, room, keys, idle
    views/test_island_outline.cpp  # IS.4: the soft outlines: distances, one closed line each, names, meshes
    views/test_track_face.cpp  # IS.4: the track node: buttons, the miniature, what it costs
    views/test_circuit_layout.cpp  # BR22.B: Ctrl+G packs, the group strip, the note jack, the left wall, room before the mixer, cables of folded tracks, sharp panels, face.on
    views/test_parallel_instruments.cpp  # BR22.C: two instruments in one circuit by hand (cables, Ctrl+G / Ctrl+Shift+G, undo), real dispatch
    views/test_node_menu_samples.cpp  # AQ.13: the Samples tab: found in the library index, rows on demand, Recent, a large library
    views/test_node_menu.cpp  # TX.node-menu: catalog, search, the menu, spawn / insert / Z / splice / dissolve / Ctrl-release / push-apart, golden, perf
    views/test_series_drop.cpp  # CD.1: blocks dropped / pasted / spawned on a block or a cable go into the path
    views/test_spawn_resize.cpp  # bug-spawn-resize: a resize / stretch moves only what it overlaps; spawns at the pointer (nearest free spot), camera-sized on every path (real dispatch)
    views/test_wire_cut.cpp  # bug-wire-cut: X cuts a cable (both halves re-plugged in either order, empty click, Esc, refusal), Z on a port (real dispatch)
    views/test_cables.cpp  # TX.cables: hanging cables (rest shape, rope sim, drag swing, hit tests on the curve, glow, goldens)
    views/test_ortho_path.cpp  # CB.1: the orthogonal path function (shapes, clamps, relative offsets, directions), lanes, rounded corners, CableSim never steps one
    views/test_ortho_cables.cpp  # CB.1: signal cables are orthogonal in the project patch view (which, gestures by real dispatch, undo, save / load, nothing while still), goldens
    views/test_deep_zoom.cpp  # MX.18: unbounded zoom into nested circuit areas (re-rooting, continuity), cable gestures inside areas, editing at depth 8, goldens
    views/test_orbit_ports.cpp  # TX.orbit-ports: orbiting main ports, the round VCA's floating panel, Delete on a hovered cable
    views/test_free_rack.cpp  # TX.free-rack: the Device view's free-device rack (gestures, prefs), the signal-path cables, goldens, perf
    views/test_all_free_views.cpp  # TX.all-free: the Device view lists the main path; its gestures rewire; the patch view places anywhere
    views/test_plugin_device_view.cpp  # VP.4b: the + menu's Plugins by real dispatch; a missing plugin's red title and message
    views/test_racks_view.cpp  # GU.9: racks (parallel groups) in the Device view: chains, mixer, macros, Map, zones (real dispatch), goldens
    views/test_circuit_legibility.cpp  # T4.15: node tooltips, inactive branches, recognised constants, goldens
    views/test_device_affordances.cpp  # T4.16c: Device view keys (arrows, Shift, Ctrl, Home / End, chains), cursors, rename
    views/test_hidden_displays.cpp  # AQ.9: panels, sections and displays nobody sees let go and rest; what stands still is followed again; the hub's sweep
    views/test_eq_displays.cpp  # EQ.4: the response / phase displays and the EQ panel (curve = GroupResponse, real-dispatch gestures, goldens, perf)
    views/test_response_fit.cpp  # VS.45: a band's response curve from a few evaluations of its circuit against all of them; how many a frame solves
    views/test_dynamic_band_panel.cpp  # VS.11: the switch and the controls in the strip and on a band's own panel, the response display's two curves, the Visualizer button (real dispatch), goldens
    views/test_depth_arcs.cpp  # MD.1: depth arcs by real dispatch at three zooms (focus by cable / source, arc drag = depth, knob drag, Alt+click polarity, the cable menu, undo); goldens depth-arcs-unipolar / -bipolar / -stacked
    views/test_depth_arcs_everywhere.cpp  # MD.2: depth arcs / bands on every control type by real dispatch at three zooms (slider, a native face's control, the VCA dial, an arc control); goldens depth-band-slider / depth-arcs-vca / depth-band-envelope
    views/test_depth_rings_everywhere.cpp  # MD.4: every built-in module's automatable controls: an LFO cable dropped on each by real dispatch, its range ring at zoom 1 / 2 (ring drag = depth, Alt+click = polarity); goldens depth-ring-delay-time / -discrete / -eq-node
    views/test_depth_ranges_live.cpp  # MD.3: the user's flow by real dispatch (a cable dragged onto Basic Synth's Fold; ring with no selection, ring drag = depth, knob drag = base, Alt+click, a cable click inside the capsule)
    views/test_envelope_knobs.cpp  # EV.1: the Envelope's A · D · S · R knobs by real dispatch (drags, a cable onto Decay)
    views/test_mod_ghost.cpp  # bug-mod-ghost: modulation ghosts on any param-bound element (a kind with no ghost code), polling, meta faces, goldens
    views/test_transfer_display.cpp  # DY.3: the transfer curve display and the reduction meter (curve = GroupTransfer, eval counts, goldens)
    views/test_lfo_panel.cpp  # LF.1: the LFO panel (the plot = the Wave group's curve, shape icons clicked, Random sweeps; golden)
    views/test_reset_default.cpp  # TX.reset-default: a reset goes to a value block's default (Delete, double-click, macros); VCA / EQ Q detents
    views/test_panel_gestures.cpp  # GU.13: one panel system: a leaf's and a group's knob take the same gestures (wheel, type-in, menu, map mode) through real dispatch
    views/test_affordances.cpp  # T4.16b: cursors, hover highlights and editing keys (arrangement, piano roll, automation)
    views/test_file_drop.cpp  # T5.7: files / browser items dropped on the arrangement (rules, ghosts, one undo step, 100 files)
    views/test_midi_export_menu.cpp  # MF.3: the clip menu's Export MIDI > mode… by real dispatch (the dialog, the file, the remembered mode)
    views/test_browser.cpp  # T5.10: the browser panel (tree, search, keys, preview strip, drag out, goldens, 200k rows)
    views/test_sample_picker.cpp  # SP.1: Tab in the arrangement (type, audition, place, Most used, use counts), golden
    views/test_module_presets_view.cpp  # PS.1: a module's presets on its strip, stepping, saving, the browser and the Tab picker, by real dispatch
    views/test_user_library.cpp  # T5.11 / T5.12: user library, hot-swap, chips, width, clips dragged to the browser
    views/test_device_automation.cpp  # T4.18: device lanes (chooser sections, Show Automation, automated knobs, golden)
    views/test_meta_faces.cpp  # TMM.4: meta-module faces (toolkit, hosting at every zoom, drags, expand, editor, goldens)
    views/test_meta_wavetable_face.cpp  # TMM.7: the Wavetable face (display model, goldens, voices, gestures, paint cost)
    views/test_meta_envelope_face.cpp  # TMM.11: the Envelope face (goldens with voices, gestures, scenes, paint cost)
    views/test_meta_wavetable_edit.cpp  # TMM.9: its harmonic editor and draw tools (math, gestures, goldens, paint cost)
    views/test_meta_devices.cpp  # TMM.10: chain meta devices in the Device view (face panels, menus, presets, goldens)
    views/test_live_input_views.cpp  # T6.4: the computer MIDI keyboard and the mixer strip's input section, by real dispatch
    views/test_audio_from.cpp  # RT.3: Audio From choosers, the circuit's Audio In terminal, goldens
    views/test_recording_views.cpp  # T6.7: the audio strip's input chooser + arm, the arrangement's live recording overlay
  DEPS pq_views nlohmann_json::nlohmann_json)
# T3.7: the shell window idling: 0 frames in 10 s at < 0.1 % CPU (exit 77 = no display). SW.6: over (a copy of) the
# audio fixture (audio + MIDI tracks, meters, waveforms): with `empty` an audio track's redraw loop (SW-A-01) never
# reached CI. A copy: opening it writes the waveform cache into the project folder.
add_test(NAME pqdaw_idle_shell_fixture
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${PQ_SOURCE_DIR}/tests/views/fixtures/audio ${CMAKE_CURRENT_BINARY_DIR}/idle_shell_audio)
set_tests_properties(pqdaw_idle_shell_fixture PROPERTIES FIXTURES_SETUP pqdaw_idle_audio)
add_test(NAME pqdaw_idle_shell
  COMMAND pqdaw --project ${CMAKE_CURRENT_BINARY_DIR}/idle_shell_audio --idle-check 10)
# T0.x-flake: up to 30 s of settling and 3 measurement windows when outside events disturb one.
# T3.18: its own (empty) settings directory, so the user's saved audio device (an ASIO driver, say) is not opened.
# T6.4: no MIDI ports either (PQ_NO_MIDI: the user's controller is not opened by a test).
set_tests_properties(pqdaw_idle_shell PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 FIXTURES_REQUIRED pqdaw_idle_audio
  ENVIRONMENT "PQ_SETTINGS_DIR=${CMAKE_CURRENT_BINARY_DIR}/settings_idle_shell;PQ_NO_MIDI=1")
# SW.P5: the same idling with the project patch view shown (Ctrl+W through the real key path, PQ_BUGREPORT_SCRIPT):
# its canvas, faces and cables keep no poll while nothing changes. Its own copy of the fixture (the waveform cache).
add_test(NAME pqdaw_idle_shell_patch_fixture
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${PQ_SOURCE_DIR}/tests/views/fixtures/audio ${CMAKE_CURRENT_BINARY_DIR}/idle_shell_patch_audio)
set_tests_properties(pqdaw_idle_shell_patch_fixture PROPERTIES FIXTURES_SETUP pqdaw_idle_patch_audio)
add_test(NAME pqdaw_idle_shell_patch
  COMMAND pqdaw --project ${CMAKE_CURRENT_BINARY_DIR}/idle_shell_patch_audio --idle-check 10)
set_tests_properties(pqdaw_idle_shell_patch PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 FIXTURES_REQUIRED pqdaw_idle_patch_audio
  ENVIRONMENT "PQ_SETTINGS_DIR=${CMAKE_CURRENT_BINARY_DIR}/settings_idle_shell_patch;PQ_NO_MIDI=1;PQ_BUGREPORT_SCRIPT=key:ctrl+alt+p")
# SW.8: 40 starts up to the first frame, none may crash or hang (a race at startup crashed about 1 in 40). Slow tier.
add_test(NAME pqdaw_startup_repeat COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:pqdaw>
  -DPROJECT=${PQ_SOURCE_DIR}/tests/views/fixtures/empty -DSETTINGS=${CMAKE_CURRENT_BINARY_DIR}/settings_startup_repeat -DN=40
  -P ${CMAKE_CURRENT_SOURCE_DIR}/app/startup_repeat.cmake)
set_tests_properties(pqdaw_startup_repeat PROPERTIES LABELS slow TIMEOUT 600 SKIP_REGULAR_EXPRESSION "no display")
add_test(NAME pqdaw_screenshot_shell
  COMMAND pqdaw --screenshot shell ${CMAKE_CURRENT_BINARY_DIR}/pqdaw_screenshot_shell.png --project ${PQ_SOURCE_DIR}/tests/views/fixtures/empty)
# T3.8: the arrangement scene through the real executable.
add_test(NAME pqdaw_screenshot_arrangement
  COMMAND pqdaw --screenshot arrangement-basic ${CMAKE_CURRENT_BINARY_DIR}/pqdaw_screenshot_arrangement.png --project ${PQ_SOURCE_DIR}/tests/views/fixtures/arrangement)
# T3.11: a piano-roll view scene through the executable's --screenshot path.
add_test(NAME pqdaw_screenshot_pianoroll
  COMMAND pqdaw --screenshot pianoroll-31edo ${CMAKE_CURRENT_BINARY_DIR}/pqdaw_screenshot_pianoroll.png --project ${PQ_SOURCE_DIR}/tests/views/fixtures/pianoroll-31edo)

# The real executable: headless screenshot, and the scripted window resize/minimise/restore run
# (exit 77 = no display available → reported as skipped, not passed).
add_test(NAME pqdaw_screenshot
  COMMAND pqdaw --screenshot test-pattern ${CMAKE_CURRENT_BINARY_DIR}/pqdaw_screenshot.png --size 400x240)
add_test(NAME pqdaw_screenshot_text   # the executable finds the bundled fonts (pq::ui::assetsDir)
  COMMAND pqdaw --screenshot text ${CMAKE_CURRENT_BINARY_DIR}/pqdaw_screenshot_text.png)
# T0.1-fix1: the startup CPU baseline check on an emulated CPU without AVX2 (and without FMA): message, exit 1.
add_test(NAME pqdaw_cpu_check_no_avx2 COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:pqdaw> -DDISABLE=avx2
  -DEXPECT=AVX2 -P ${CMAKE_CURRENT_SOURCE_DIR}/app/cpu_baseline_check.cmake)
add_test(NAME pqdaw_cpu_check_no_avx2_fma COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:pqdaw> -DDISABLE=fma,avx2
  "-DEXPECT=AVX2, FMA" -P ${CMAKE_CURRENT_SOURCE_DIR}/app/cpu_baseline_check.cmake)
add_test(NAME pqdaw_window_selftest COMMAND pqdaw --window-selftest)
set_tests_properties(pqdaw_window_selftest PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
# Same run with the live widget tree (T3.1): SDL window loop → UiTree layout/paint at every size.
add_test(NAME pqdaw_window_selftest_widgets COMMAND pqdaw --window-selftest --scene widgets-core)
set_tests_properties(pqdaw_window_selftest_widgets PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
# T3.2: the control gallery live (themed controls, overlays, SDL text input and clipboard) through the same run.
add_test(NAME pqdaw_window_selftest_gallery COMMAND pqdaw --window-selftest --scene widgets)
set_tests_properties(pqdaw_window_selftest_gallery PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
add_test(NAME pqdaw_screenshot_widgets COMMAND pqdaw --screenshot widgets ${CMAKE_CURRENT_BINARY_DIR}/pqdaw_screenshot_widgets.png)
# T0.7-fix1: partial redraw through the swapchain (2 px playhead over `lines`: pixels shaded, CPU vs full).
add_test(NAME pqdaw_window_selftest_partial COMMAND pqdaw --window-selftest --scene lines-playhead)
set_tests_properties(pqdaw_window_selftest_partial PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)

pq_add_test(pq_tests_graph PERF
  SOURCES
    graph/test_types.cpp
    graph/test_atoms.cpp
    graph/test_patch_build.cpp
    graph/test_validate.cpp
    graph/test_patch_equal.cpp
    graph/test_id_match.cpp
    graph/test_patch_file.cpp
    graph/test_parse_roundtrip.cpp
    graph/test_parse_errors.cpp
    graph/test_parse_fuzz.cpp
    graph/test_kernel_map.cpp
    graph/test_infer.cpp
    graph/test_linear_rule.cpp  # VS.46: which atoms are linear in a sound, and a circuit of them (products, loops, oscillators)
    graph/test_optimise.cpp
    graph/test_schedule.cpp
    graph/test_sleep_plan.cpp
    graph/test_voice_tuning.cpp
    graph/test_layout.cpp
    graph/test_edit.cpp
    graph/test_probe.cpp
    graph/test_structure.cpp  # T4.15: structural constants, switched-off branches
    graph/test_oversample.cpp  # TMM.6: the oversample(n) region: text, checks, converters, schedule
    graph/test_static_transfer.cpp  # DY.3: static transfer curves of memoryless circuits (exact vs scalar, stateful -> none)
    graph/test_song_position.cpp  # AF.1: does an output depend on the song position only (both answers per kind)
    graph/test_delay_bounds.cpp  # FD.1: value ranges, delay bounds, the cut choice, loop sub-blocks vs the per-sample oracle
  DEPS pq_graph)

# engine: block adapter, NullDevice (cadence, buffer sizes, RtScope on the callback path), RtAudio backend checks,
# WASAPI backend (conversion, underrun tracker, opt-in device runs with PQ_TEST_AUDIO_DEVICE=1), the ASIO host
# (fake driver; opt-in real drivers), the interpreter
# backend vs the reference evaluator (T1.7).
# plugins (VP.3): VST3 + CLAP hosting against the test plugins (tests/plugins/test_plugins, built into
# <build>/test_plugins), the scanner through its child executable (crash / hang isolation, the cache).
add_subdirectory(plugins/test_plugins)
# VP.11: a fake LibMTS (tests/app/fake_libmts) for the MTS-ESP master's tests: <build>/test_plugins/mts/LIBMTS.dll.
pq_test_plugin(pq_fake_libmts SUFFIX .dll OUTPUT_NAME LIBMTS DIR "${PQ_TEST_PLUGINS_OUT}/mts"
  SOURCES app/fake_libmts/fake_libmts.cpp)
add_dependencies(pq_tests_playback pq_fake_libmts)
add_executable(pq_plugin_scan_child plugins/scan_child.cpp)
target_link_libraries(pq_plugin_scan_child PRIVATE pq_plugins)
pq_target_defaults(pq_plugin_scan_child)
pq_add_test(pq_tests_plugins
  SOURCES plugins/test_scan.cpp plugins/test_instance.cpp
    plugins/test_plugin_graph.cpp  # VP.4: the plugin op in both backends, HostedPlugin
    plugins/test_pitch_out.cpp  # VP.5: the pitch-out translator (MPE / Tuning / Raw, points, stealing, RtScope; VP.11 MtsEsp)
  DEPS pq_plugins pq_jit pq_graph nlohmann_json::nlohmann_json user32 ole32)
add_dependencies(pq_tests_plugins pq_test_plugins pq_plugin_scan_child)
target_compile_definitions(pq_tests_plugins PRIVATE PQ_TEST_PLUGINS_DIR=pq_build_test_plugins_dir
                           PQ_PLUGIN_SCAN_EXE=pq_build_plugin_scan_exe)

pq_add_test(pq_tests_engine PERF CHAOS
  SOURCES
    engine/test_block_adapter.cpp
    engine/test_null_device.cpp
    engine/test_rtaudio_device.cpp
    engine/test_wasapi.cpp
    engine/test_capture_drift.cpp  # T6.x-fix-ui-b: the capture FIFO's drift loop (M6 review M7)
    engine/test_asio.cpp
    engine/test_rt_log_device.cpp
    engine/test_interpreter.cpp
    engine/test_newton.cpp
    engine/test_voices.cpp
    engine/test_hot_swap.cpp
    engine/test_text_edits.cpp
    engine/test_offline_render.cpp
    engine/test_bus_capture.cpp  # EX.1: Engine::renderOffline captures buses (every frame, output untouched, RtScope)
    engine/test_tuning_signal.cpp
    engine/test_tuning_voices.cpp
    engine/test_silence.cpp
    engine/test_probes.cpp  # T4.5: live probes and cost meters on images
    engine/test_linear_response.cpp  # EQ.2: analytic responses vs interpreted impulse responses
    engine/test_mts_tables.cpp  # VP.11: MTS-ESP tables per block (tuning params, static keys, seqlock, RtScope)
  DEPS pq_engine nlohmann_json::nlohmann_json)

# AP.1: note stages (the per-slot chain between the merged events and the VoiceEngine) and the arpeggiator core.
pq_add_test(pq_tests_note_stage
  SOURCES
    engine/test_note_stage.cpp
    engine/test_arp_lanes.cpp  # AP.5 step lanes, AP.2b (bars follow the signature, live degree table, adoption)
    engine/test_arp_sketch.cpp  # AP.10: the resolved cycle (ArpCore offline over a held set: steps, identities, curves)
    engine/test_arp_retune_core.cpp  # AP.8a: tables per tuning node, re-resolution, mailbox race, adoption by key, tempo remap, full table, ids
    engine/test_drum_pattern.cpp  # DR.2: the drum pattern kernel against lattice's GrooveMapper fixtures, the phrase layer, RtScope
    engine/test_drum_fill.cpp  # DF.3: fills against Addictive Drums 2's statistics (fixtures/fill_stats.json), properties, RtScope
    engine/test_drum_seq.cpp  # DR.3: the Drum Sequencer stage (gate, phrase, played figure, kit keys, free clock, handover, RtScope)
  DEPS pq_engine nlohmann_json::nlohmann_json)

# T1.x-arch1: per-track compile units (partition, composition, the project runner, per-unit hot swap).
pq_add_test(pq_tests_project PERF CHAOS  # MT.1b: the parallel threshold on measured wall times (perf)
  SOURCES
    engine/test_project.cpp
    engine/test_project_silence.cpp  # T1.x-silence: dormant units, silent buses, the engine's gate waits for tails
    engine/test_pdc.cpp  # T6.2: plugin-delay compensation (reported latency, the plan, reader-owned delay lines)
    engine/test_understudy.cpp  # AF.2: a sleeping unit's second image, falling asleep and waking
    engine/test_parallel.cpp  # MT.1: the task graph, the worker pool, the determinism oracle over project scenarios
    engine/test_added_solo.cpp  # VS.52: hearing only what a chain adds: latency, level, limit, no click on, off, changed or taken away, RtScope
  DEPS pq_engine pq_plugins)
# VP.4: test_parallel.cpp's plugin scenario plays the test plugins.
add_dependencies(pq_tests_project pq_test_plugins pq_plugin_scan_child)
target_compile_definitions(pq_tests_project PRIVATE PQ_TEST_PLUGINS_DIR=pq_build_test_plugins_dir
                           PQ_PLUGIN_SCAN_EXE=pq_build_plugin_scan_exe)

# T3.16: the engine timeline (transport, note sequencer, automation renderer), with the VoiceEngine and renderOffline.
pq_add_test(pq_tests_timeline CHAOS
  SOURCES
    engine/test_timeline.cpp
    engine/test_timeline_warp.cpp  # GR.4 / GR.5: groove region warps (notes, chase, curves, automation lanes, RtScope)
    engine/test_clip_player.cpp  # T5.4: the clip player, the audio sequence image, streamed reads
    engine/test_preview_player.cpp  # T5.10: the browser preview player (cue bus)
    engine/test_warp.cpp  # T6.3: warp markers, Beats, Tones, Texture (tempo / pitch accuracy, block / streaming identity, RtScope)
    engine/test_live_input.cpp  # T6.4: live note input (routing, stamps → frames, held notes, bend, 10k ev/s)
    engine/test_metronome.cpp  # T6.6: metronome beats (ramps, signatures, PDC), count-in, the click pair, offline
    engine/test_recorder.cpp  # T6.7: the recorder (capture bit-exact with song time, punch + latency, overflow, monitor gates), crash-safe WAV; RT.2 internal sources
  DEPS pq_engine pq_doc)

# T1.10: golden offline renders (tests/golden: patches, committed WAVs, the absolute + spectral comparison helper) on
# both backends, and the pqc CLI (in-process, plus the real pqc.exe once).
pq_add_test(pq_tests_render
  SOURCES
    golden/golden_audio.cpp
    golden/test_golden_audio.cpp
    golden/test_golden_render.cpp
    tools/test_pqc.cpp
  DEPS pq_pqc)
add_dependencies(pq_tests_render pqc)
target_compile_definitions(pq_tests_render PRIVATE PQC_EXE=pq_build_pqc_exe)

# jit (T1b.1): the LLVM backend against the interpreter and the reference evaluator over the T1.7 corpus, plus the
# ProgramImage contract cases and compile times.
pq_add_test(pq_tests_jit PERF SHARDS 4 SLOW_SHARDS 8
  SOURCES
    jit/test_jit.cpp
    engine/test_voices.cpp  # the T1.8 voice suite again, on JIT images (rigImageBuilder, set in test_jit.cpp)
    engine/test_tuning_voices.cpp  # T2.6: the tuning node through the VoiceEngine, on JIT images
    jit/test_live_swap.cpp  # T1b.5: interpreter -> JIT live swap through the background compiler
    jit/test_jit_parallel.cpp  # PF.4: parallel compiles and split units: same code bytes, bit-identical output
    jit/test_jit_cache.cpp  # T1b.4: the compile cache (memory, disk, read-only AOT directories)
    engine/test_silence.cpp  # T1.x-silence: the sleep suite again, on JIT images
    jit/test_jit_silence.cpp  # T1.x-silence: interpreter and JIT sleep identically
    jit/test_oversample.cpp  # TMM.6: the oversample(n) region on both backends (reference, aliasing, pitch, voices, swap)
    engine/test_probes.cpp  # T4.5: probes and cost meters again, on JIT images (and interpreter == JIT probe streams)
    jit/test_jit_frame_table.cpp  # TMM.2: wavetable_pos / voice_tap on both backends (swaps, taps, hot swap, reference)
    jit/test_jit_curve.cpp  # GU.1: the curve atom on both backends (audio / param rate, voices, a feedback loop, swaps)
    jit/test_jit_svf.cpp  # EQ.1: the svf atom on both backends (bit-identical, = svfResponse, audio-rate cutoff)
    jit/test_jit_dynamics.cpp  # DY.1: follow / window / latency(time) on both backends; latency reported == delayed
    jit/test_jit_wave_live.cpp  # TMM.8: wavetable_live / wavetable_shape in oversample regions on both backends
    jit/test_jit_loop_fuzz.cpp  # BR24: random feedback loops: interpreter == JIT == JIT without loop slices (slow)
    jit/test_param_ramps.cpp  # TX.smooth: param ramps, interpreter == JIT under param motion, the ramp's shape
    jit/test_uniform_branch.cpp  # TX.uniform-branch: selects of block-uniform conditions, both backends, with and without
    jit/test_jit_trace_tap.cpp  # MX.7a: trace_tap, n signals in one ring on both backends (aligned, Spl, unwatched)
  DEPS pq_jit pq_compile)

# MO.1: the Math corpus (bench/math_corpus/: filters typed as Math programs) on both backends against hand-written C++
# twins, every regime, global and voices: the regression guard of the MO compiler passes.
pq_add_test(pq_tests_math_corpus
  SOURCES
    jit/test_math_corpus.cpp
    ../bench/math_corpus/math_corpus.cpp
  DEPS pq_jit pq_doc)

# JF.1: the meta-of-Math corpus (bench/meta_math_corpus/: meta modules of Math modules re-implementing stock blocks)
# through the playback path, each pair's two outputs within the pair's tolerance.
pq_add_test(pq_tests_meta_math
  SOURCES
    app/test_meta_math_corpus.cpp
    ../bench/meta_math_corpus/meta_math_corpus.cpp
  DEPS pq_app)

# T1b.3: the stock subcircuits of stdlib/ (filters, envelopes, LFO, followers) against their hand-written C++
# references (tests/stdlib/stdlib_reference.h, also the baseline of bench/jit/bench_stdlib.cpp), interpreter + JIT.
pq_add_test(pq_tests_stdlib SHARDS 4 SLOW_SHARDS 4
  SOURCES
    stdlib/test_stdlib.cpp
    stdlib/test_smooth.cpp  # TX.smooth: every continuous param of every meta module jumps click-free (GU.10: the stock devices retired)
  DEPS pq_jit pq_pqc pq_tuning)

pq_add_test(pq_tests_dsp SHARDS 2 SLOW_SHARDS 10  # TMM.8: the live path's slow alias proof and slow-modulation cases (≈ 20 – 30 s each)
  SOURCES
    dsp/test_atoms_math_logic.cpp
    dsp/test_warp_kernels.cpp  # T6.3: the warp kernels (Hann OLA, anchored ramps, best lag, jitter)
    dsp/test_stretch_pool.cpp  # T6.5: signalsmith-stretch allocation-free (the spike), claims, determinism, latency
    dsp/test_granular.cpp  # SM.6: the granular atom (reference, call-length identity, silence, the grain tap, RtScope)
    dsp/test_lane_mask.cpp  # SM.14: freed lanes stop in sampler_warp / Complex / granular / sample_read (work counters, fresh retrigger, RtScope)
    dsp/test_sampler_stretch.cpp  # SM.5: the Sampler's Complex voice (Tones onset, pitch < 0.5 ¢, content timing, call-length identity, ownership, RtScope)
    dsp/test_warp_voice.cpp  # SM.4: the Sampler's warp voice (markers law, tempo drift 0, Tones pitch, glides continuous, call-length identity)
    dsp/test_atoms_memory_gen.cpp
    dsp/test_sample_read.cpp  # SM.2: the sample atoms on live slots (references, generations, slices, scrub)
    dsp/test_delay_fade.cpp  # DT.2: delay_cubic from 1 sample; delay_fade glides within an octave, crossfades beyond
    dsp/test_delay_age.cpp  # FD.1b: findDelayAge — a loop in chunks of the tap age it gives == per sample (fuzz: every read kernel, glides, crossfades, Repitch, audio-rate times); one frame more differs
    dsp/test_phasor_drift.cpp
    dsp/test_tables.cpp
    dsp/test_dsp_rt.cpp
    dsp/test_exact_lanes.cpp
    dsp/test_repeat_inputs.cpp  # OP.6: the exact atoms' repeated-input reuse equals one vector per call, bit for bit
    dsp/test_lane_state.cpp
    dsp/test_gain.cpp
    dsp/test_param_ramp.cpp  # TX.smooth: the param_ramp kernel
    dsp/test_spectrum.cpp
    dsp/test_tone_preview.cpp
    dsp/test_reconfigure.cpp  # VZ.9: every analysis stage reconfigured in sequence (C1), then compared with a fresh one
    dsp/test_transfer.cpp  # TX.spectrum: the transfer-function estimate
    dsp/test_scope.cpp  # TX.scope: the oscilloscope's trigger, pitch lock and beat slots
    dsp/test_spectrogram.cpp  # TX.spectrogram: the reassigned spectrogram's columns (sine, sweep, chord, sub, impulse, sequence)
    dsp/test_chain_fit.cpp  # VS.12: what a chain of effects did to a sound: a gain (volume, EQ, compressor) and what it added (reverb, echo)
    dsp/test_chain_solo.cpp  # VS.52: what a chain adds, as a sound: a volume, a pan and an idle oversampled device leave nothing, an EQ its band, a reverb its tail
    dsp/test_source_analyzer.cpp  # VS.1: a source of the Visualizer: true power, pan, width per cell, silence for nothing, RtScope
    dsp/test_print_store.cpp  # VS.1: the print: energy at any tempo, loops, revisions, coarse levels, the memory limit, a reader beside the writer; writes print_picture.png
    dsp/test_scroll_servo.cpp  # VS.0: the scrolling displays' motion (even speed for lumpy audio, stops, seeks, resumes)
    dsp/test_view3d.cpp  # VZ.7: the waterfall and stereo cloud analyses (tone level / frequency / pan, pitch, caps, rest, cost)
    dsp/test_stereo.cpp  # VZ.5: the cross-spectrum (pan, width, mono loss, coherence, tracker, rest) and the goniometer state
    dsp/test_loudness.cpp  # VZ.4: the loudness front end (EBU 3341 / 3342, true peak vs the atom, correlation, levels, history, rest)
    dsp/test_band_wave.cpp  # VZ.6: Band Levels (a sine in its band, the LR tree sums flat, ballistics) and the Waveform capture (bins, the beat loop)
    dsp/test_silence.cpp
    dsp/test_resample.cpp
    dsp/test_frame_table.cpp
    dsp/test_frame_table_alias.cpp
    dsp/test_frame_table_sine.cpp  # TMM.12-fix1: sine tables (detection, the readers' sine path vs the rows)
    dsp/test_wavetable_pos.cpp  # TMM.2: wavetable_pos (slots, crossfade, taps, swap stress), voice_tap
    dsp/test_oversample.cpp  # TMM.6: the oversample region's rate converters
    dsp/test_wave_live.cpp  # TMM.8: wavetable_live / wavetable_shape (baked agreement, the alias proof, ADAA)
    dsp/test_curve.cpp  # GU.1: control curves (presets vs the old knob laws, the inverse, the curve atom vs evalCurve)
    dsp/test_crossover.cpp  # MB.1: the crossover atom (flat sum, crossover points, clamp, audio-rate moves, silence, RtScope)
    dsp/test_transient.cpp  # TD.1: the transient atom vs the ST4b model (fixtures), the fixed prefilter shape, bangs, silence, RtScope
    dsp/test_svf.cpp  # EQ.1: the svf atom (impulse response == svfResponse, lanes, matched vs analog, stability, splits)
    dsp/test_svf_moving.cpp  # AQ.5: the svf while its inputs move, against a design in double per frame
    dsp/test_svf_glide.cpp  # VS.40: painted EQs (rows of sections whose coefficients glide, bands at rest) against a design in double per frame
    dsp/test_band_dynamics.cpp  # VS.11: the band_dynamics atom (the law, a steady sine, what sounds beside the band, attack and release, lanes, splits, lane moves, silence, RtScope)
    dsp/test_level_gain.cpp  # MC.1: the level_gain atom (the static law, attack and release of both stages, bounds, splits, silence, NaN, RtScope)
    dsp/test_noise_step.cpp  # NZ.1: noise_step (timing, sync, draws, colour design and reference, shaping, lanes, splits)
    dsp/test_dynamics.cpp  # DY.1: follow (step response, rates, lanes) and window (brute force, block sizes, lane moves)
    dsp/test_convolve.cpp  # CV.1: the convolution engine and atom (impulse → IR, direct reference, zero latency, swap fade, silence, prep, RtScope)
    dsp/test_imager.cpp  # SI.1: the Stereo Imager design (pan curve → L / R FIR pair, both modes), the warm-up / linear swap, the widen atom
    support/alias_meter.h  # TMM.1: the reusable alias meter (listed so tests/support maps to its users)
    support/test_png.h  # VS.1: pictures for a person to look at
  DEPS pq_dsp)

# meta (TMM.3): the meta-module framework (registry, expansion, prelude, data) and the Phase accumulator through pqc
# (standalone check + render, bit-identity with frac(phasor(voice.hz)), pitch over 10 s, both backends); TMM.5: the
# Wavetable type (data codec, expansion, table jobs, the off-thread TableBuilder, pqc render).
pq_add_test(pq_tests_meta PERF  # TMM.13-fix1 M2: the preview rate of a drag (wall-clock)
  SOURCES
    meta/test_meta.cpp
    meta/test_wavetable.cpp
    meta/test_wavetable_factory.cpp  # WT.7: the generated factory tables, the data's name
    meta/test_envelope.cpp  # TMM.11: the Envelope (expansion, bit-identity with msenv, curves, VCA)
    meta/test_spectrum.cpp  # TX.spectrum: the Spectrum module (expansion, the tap, pass-through bit for bit on both backends)
    meta/test_oscilloscope.cpp  # TX.scope: the Oscilloscope module (expansion, the tap, data, pass-through bit for bit on both backends)
    meta/test_spectrogram_module.cpp  # TX.spectrogram: the Spectrogram module (expansion, the tap, data, pass-through bit for bit on both backends)
    meta/test_noise.cpp  # NZ.1: the Noise engine (expansion, settings, interpreter == JIT, clock, sync, voices, range)
    meta/test_sampler.cpp  # SM.2: the Sampler engine (expansion, data, each mode vs a reference on both backends, swaps, rt)
  DEPS pq_meta pq_pqc)

# document: note sequence, every command kind's ChangeSet, history/gestures, structural sharing.
pq_add_test(pq_tests_document PERF SHARDS 4 SLOW_SHARDS 2  # FD.8: a chip's op + dispatch at 16 lanes (wall-clock)
  SOURCES
    document/test_note_seq.cpp
    document/test_chunk_list.cpp  # AQ.26: the project's cables in chunks its versions share
    document/test_groove.cpp  # GR.1 / GM.1: the groove derivation (divide, MOS + hardness, swing, hand offsets), figure, MOS list, validation, hash, compile
    document/test_groove_edit.cpp  # GR.2 / GR.12: groove sections: command, ops (add / trim / delete / several tracks), files
    document/test_region_groove.cpp  # GR.6 / GR.12: sections → per-track warps (own sections only), recording inverse, MIDI export
    document/test_groove_reach.cpp  # BR25.C: what a groove moves and what holds it back; renders and takes free of a groove that did not play
    document/test_reset_module.cpp  # RD.1
    document/test_commands.cpp
    document/test_store.cpp
    document/test_late_edits.cpp  # VS.5: edits still being worked out: what comes next finds them done, undo takes the newest back
    document/test_serialize.cpp
    document/test_serialize_errors.cpp
    document/test_project_io.cpp
    document/test_load_refusals.cpp  # AQ.4: a project that saves also loads; LoadOptions::repairs
    document/test_edit_ops.cpp
    document/test_edit_transform.cpp  # TF.1: the note transformations (each op, seeds, tuning steps, JI members)
    document/test_als_import.cpp  # AL.1: Ableton Live Sets (parse plain / gzip'd, import replacing / appended, the report); AL.3: Simpler / Sampler, Drum Rack, racks + macros, PhaserNew, Delay, VST3, device automation
    document/test_edit_pitch.cpp
    document/test_edit_time.cpp
    document/test_track_colour.cpp  # BR25.B: the colour a new track, group or bounce gets
    document/test_audibility.cpp
    document/test_main_tunings.cpp
    document/test_tuning_notes.cpp  # TW.1: notes keep their pitch when their tuning gets another number of notes
    document/test_ji_recipe.cpp  # TW.2a: a scale's recipe: commands, undo, project file, .pqtuning
    document/test_scala_export.cpp  # VP.8: every tuning kind as .scl + .kbm, read back
    document/test_control_mappings.cpp  # VP.9: control mappings (commands, device deletion, file)
    document/test_virtual_fundamental.cpp
    document/test_ji.cpp  # T7.13: JI groups, written identities, warps (commands, resolution, ops, file), note curves
    document/test_note_bends.cpp  # T7.11a: derived bends between notes, SetNoteCurves (M13)
    document/test_note_anchors.cpp  # T7.11a: note anchors through copies / deletions / splits (H2, H3), the anchor where the note starts (M5)
    document/test_note_vibrato.cpp  # T7.14: vibrato as a note property (V1-V3), Is Harmonic N on a member (reanchorJiGroup)
    document/test_devices.cpp  # T4.1: device chains (commands, builders, catalog, lowering)
    document/test_device_sets.cpp  # AQ.7: whole modules and racks through copy, paste, duplicate, preset files, hot-swap
    document/test_edit_slide.cpp  # BR25.D: what clips play slid under their bounds (each kind of clip, tempo changes, limits)
    document/test_audio.cpp    # T5.3: audio tracks + clips (commands, builders, warp laws, file)
    document/test_recording.cpp  # T6.1: recording model (inputs, monitor gate, input map, take lanes, comping, warp markers, file)
    document/test_quantize_audio.cpp  # QZ.1: audio clips quantized (nearest transients, parts, trims, loops, reversed; random clips against the rules)
    document/test_samples.cpp  # T5.8: project samples (resolve, relink, collect all and save)
    document/test_library_files.cpp  # T5.11: user-library files, hot-swap, library clips
    document/test_device_automation.cpp  # T4.18: device / macro / chain / wire lanes (rules, following, file, lowering)
    document/test_meta_modules.cpp  # TMM.3: meta-module state (file, builders, lowering goldens, renames)
    document/test_meta_wavetable.cpp  # TMM.5: the Wavetable's data in the file, its baked-only controls
    document/test_meta_devices.cpp  # TMM.10: meta devices in chains (voice runs, kinds, copy / presets keep state)
    document/test_wire_laws.cpp  # TX.patching / MD.1: wire laws (Depth / Raw), declared ranges, the file + migration, any output / input
    document/test_main_path.cpp  # TX.all-free: the main path, its rewiring builders, the 16 -> 17 migration, the lowering of the wiring
    document/test_knob_curves.cpp  # TX.knob-curves: knob curves, the wire laws they decide, schema 16 + migration
    document/test_carry.cpp  # TB.9: copies that go into another project (samples, sends, plugin states)
    document/test_circuit_places.cpp  # IS.7: where things stand in the circuit view's layouts
    document/test_track_copy.cpp  # BR25.B: whole tracks duplicated, cut, copied, pasted (content, cables, sends, lanes, names, views)
    document/test_blocks.cpp  # GU.2: nested groups (rules, remove / move, nest / unnest), atom + value blocks, block sets, group presets
    document/test_one_hierarchy.cpp  # GU.11: every fixture and module preset holds only blocks, groups and native engines
    document/test_group_response.cpp  # EQ.2: a group's analytic In -> Out response (lowered once, knobs re-read)
    document/test_group_transfer.cpp  # DY.3: a group's static In -> Out curve (exact vs scalar, z1 -> none, knobs re-read)
    document/test_delay_tap.cpp  # DT.1: the Delay Tap's time law, note values, its group
    document/test_math_module.cpp  # MX.6: the Math module (sides by letter, the equation edit one undo step + save / load, letters added / removed, the trace tap's lowering)
    document/test_math_circuit.cpp  # MX.9: equation <-> circuit of single-op Math modules (round trip, scheduled atom counts, inner edits + undo, plain group, save / load, depth)
    document/test_math_plot.cpp  # MX.12: the Math face's plot data (static curve with clean steps; response vs analytic one-pole / biquad; nonlinear, unstable)
    document/test_math_expr.cpp  # MX.6: the equation parser (precedence, implicit multiply, errors), reference rules, compiled atoms vs reference, atom counts
    document/test_lanes.cpp  # FD.2: lane cables (the lane modules, laneWidths' estimate and bound groups, setLaneCount, the lowering's rules, the refusal words)
    document/test_spread.cpp  # FD.3: Spread (shapes, Scatter's ratio rule, setSpread one undo step, N on connect, ranged value blocks, a sub-blocked delay loop)
    document/test_matrix.cpp  # FD.4: the Matrix (its chain and atoms per N / stage count, stage times, the Mix reference, setLaneCount / setMatrixStages, the input bound) and the soft clip reference
    document/test_lane_tabs.cpp  # FD.10 / FD.11 / FD.12: lane offsets and the live spread (spreadFraction shared, setLaneSpread / clearLaneSpread, lowering All + lerp(lo, hi, pack(t)), responses); (names, ops + classes + undo, the master page moves every lane, clamp and return, N change, save / load, lowering: no offset = same IR, an offset = a site of All + a pack of offsets, a Spread on top, responses per lane)
    document/test_lane_merge.cpp  # BR25.A: which lane cables are merged to stereo (LaneWidths::merged / narrowed), laneMergePatch, the lowering, what stays refused; BR25.A2: lanes on a control (replicated / refused / fanned), a Merge or Matrix takes its cable's lanes; BR25.A3: analysers of every type inside a module on lanes
    document/test_stereo_lanes.cpp  # SL.1: stereo lanes (LaneShape, the lane modules / Spread / Matrix built for them, the kind along the cable, conflicts left out of the lowering, setLaneStereo one undo step for the whole cable, mask / offsets / spread packs per lane, the refusal words)
    document/test_lane_mask.cpp  # FD.5: the lane mask (LaneWidths::on, setLaneMask, the lowering, no op / state for a masked-out lane, the loop rule, stereo-only modules, the outer blame)
    document/test_rack_gates.cpp  # SV.3a: a rack's Gates follow its chains whatever command changes them (deleted, cut, ungrouped, moved, pasted, nested; undo; random edits); no rack walk without a chain off, soloed or silent
    document/test_apply_runs.cpp  # FD.8: a Batch's runs (blocks appended, cables, blocks removed in one pass) == the steps one by one: the chips' batches, refusals at the same step with the same words, one undo step; perf: Reverb preset / N at 16 lanes
    document/test_paint_mixer.cpp  # VS.34: what volume and mute make of a print, what of it can be told, whose groups' faders dim a track
    document/test_paint_eq.cpp  # VS.4b: the EQ that is drawn on (chosen, at the end, before the master's limiter, or made), bands and strokes in one undo step, moved / deleted / full / frozen, what is known of it part by part, the document without it
    document/test_merge_eq.cpp  # VS.46: the EQ that is drawn on is found through what lets it pass (by its atoms and by what moves them), EQs that painting made become one, by hand too, why not
    document/test_paint_eq_dynamic.cpp  # VS.11: dynamic bands painted: the switch, Threshold as knob and lane, what is known of them
    document/test_dynamic_band.cpp  # VS.11: the band's dynamic part (made at the first switch-on, folded away when off, the listening cable, how the input is read, stages, panels, save / load)
    document/test_eq_brush.cpp  # VS.5: a brush stroke as bells (exact cases, a table of shapes against the EQ's real response), strokes in an EQ's lanes: written, read back, moved, scaled, removed, edited by hand
    document/test_eq_brush_over.cpp  # VS.16: the brush builds up: passes, strokes over strokes against their exact sum, bands after a hundred, what is never taken over
    document/test_eq_brush_live.cpp  # VS.49: a stroke laid many times while it is painted: points alone, one undo step, the same document at the end, what sounds stays in its band
    document/test_eq_path.cpp  # VS.42: filters drawn over time: the cutoff is the line, open outside, drawn again, a Band Pass as one stroke, shelves, the preview
    document/test_eq_eraser.cpp  # VS.41: the eraser: gone with its band, half of it, a hole in a wide one, what stands beside it, set by hand, 32 bands taken
    document/test_eq_brush_dynamic.cpp  # VS.11: dynamic strokes (bands of their own, thresholds over their stretch, moved, turned static and back)
    document/test_eq_copies.cpp  # copies of a painted EQ take its strokes along (Duplicate, paste, cut, groups, racks, another project), presets leave them out
    document/test_eq_painted.cpp  # a painted band's controls stand for its strokes as a whole (where they are shown, turned, their ends, undo)
    document/test_reverb.cpp  # FD.6: the Reverb (its modules per preset and N, the 383-frame loop sub-block also with driven knobs, setReverb one undo step keeping the knobs)
    document/test_eq_modules.cpp  # EQ.3: the band and EQ modules (roles, const inputs), their ops (one undo step, save / load), the EQ's response matrix
    document/test_factory_presets.cpp  # PS.1: every preset that ships applies completely; the preset a module has, modified or not
    document/test_item_strip.cpp  # VS.45: a strip of items on a panel (its window, its width folded and open), the user's choice kept on it
    document/test_panels.cpp  # GU.3: group panels (rules, SetGroupPanel + builders, final pass on delete / move out, save / load, paste remap, presets)
    document/test_cut_wires.cpp  # WI.2: a cut wire lowers as the project without it (Refused / Type), a cut main link breaks the path, wire ends
    document/test_fuzz_roundtrip.cpp  # SW.B2: seeded fuzz of edit -> undo -> redo -> save -> load (empty project; the user projects, slow, skipped when absent)
    document/test_cable_plan.cpp  # VS.27: a cable plan that is kept over an edit, or shared, gives what a fresh one gives (random edits, mixers, value blocks to and from 0)
    document/test_lower_incremental.cpp  # PF.6: the lowering given the previous one equals a fresh one after each edit; untouched tracks keep their patches
    document/test_audio_in.cpp  # RT.1: Audio In (record from a track): AudioFrom kinds round-trip, one-step replace, loop / kind refusals; RT.2: its lowering
    document/test_sidechain.cpp  # DY.2: cross-track cables into signal inputs are Sidechain (params Modulation); cable sources, one-step picks
    document/test_frozen.cpp  # FZ.1: frozen tracks (file, SetTrackFrozen, the apply guard, the lowering from a render slot, captureOwn)
    document/test_midi_file.cpp  # MF.1: SMF reader / writer (running status, sysex, RMID, errors, fuzz, 10 MB), notes (pairing, RPN / MPE bends, MTS, sustain)
    document/test_midi_import.cpp  # MF.2: MIDI import (Keys / Hz pitch, bends, MTS, tracks, tempo / signatures, ticks, one undo step)
    document/test_midi_export.cpp  # MF.3: MIDI export (12edo keys, MPE bends within 0.3 ¢, Degrees / .kbm, loop unrolled, tempo / signatures, > 15 voices)
    document/test_clip_mode.cpp  # VP.1: MIDI clip mode (Key identities, the invariant, lossless Hz <-> MIDI, key maps, the tuning signal, paste, file, import / export)
    document/test_midi_key.cpp  # SM.1: a note's MIDI key (Degree 60 + degree / lowest .kbm key, Cents / Ratio nearest 12-TET)
    document/test_sampler_module.cpp  # SM.3: the Sampler group preset (blocks, wires, panel, module:sampler), setSamplerSample (one step, round trip)
    document/test_drum_kit.cpp  # DR.1: the Drum Sampler preset (16 pads), kits, roles / choke groups / keys, the name guess, drumRoleKeys
    document/test_flatten.cpp  # FZ.4: Flatten / Bounce to New Track / Consolidate audio ops (one undo step, clip placement, SetTrackKind, round trip)
    document/test_note_devices.cpp  # AP.2: note devices (the arpeggiator): the engine's table, notes-link edits, chainStages, the dissolve, note chains
  DEPS pq_doc pq_engine zlibstatic)  # zlib: AL.1's test gzips its fixture as Live does

# library (T5.9): index builds and revalidation on synthetic trees in %TEMP% (2k files; 200k in `slow`), the index
# file + journal, the change watcher (latency in `perf`), search vs a brute-force reference scorer (200k-entry
# keystroke timing in `perf`), tags across renames, progressive indexing (tree first, probes later; odd names).
pq_add_test(pq_tests_library PERF SLOW_SHARDS 4
  SOURCES
    library/test_index.cpp
    library/test_indexer.cpp
    library/test_progressive.cpp
    library/test_search.cpp
    library/test_tags.cpp
    library/test_song_tree.cpp  # SS.1: the songs folder as a tree
    library/test_song_map.cpp  # SS.1: … as a map: places grown, by hand, in an order; songs.json
    library/test_usage.cpp  # SP.1: use counts (usage.json round trip, renames by file ID, the debounced saver)
    library/test_plugins.cpp  # VP.7: the Plugins category list (merge, order, default format, search)
  DEPS pq_library)

# T0.9-fix1: pq::ui's line primitives vs PQ Meter's own code, compiled from the PQ Meter source tree when it
# exists on this machine (skipped otherwise). See the file for how and why.
include(ui/pqmeter_diff.cmake)

# T0.x-flake: wall-clock checks that depend on machine load are opt-in under the `perf` label (the test presets
# exclude it; run with ctest -L perf or scripts/build.ps1 -Perf). See tests/README.md.
add_test(NAME pqdaw_window_selftest_perf COMMAND pqdaw --window-selftest --scene lines-playhead)
set_tests_properties(pqdaw_window_selftest_perf PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 LABELS perf RUN_SERIAL TRUE
  ENVIRONMENT PQ_PERF_CHECKS=1)

# MT.5 (docs/reviews/MT.md M6) + SW.B5: no mutable static state / no dynamically initialised local statics in the code
# audio tasks run (src/dsp, src/engine, the JIT; locals also in src/core and the audio-output path)
# runtime: scripts/lint_statics.ps1, its self-test first. scripts/affected.ps1 runs it for changes there.
find_program(PQ_PWSH NAMES pwsh powershell REQUIRED)
add_test(NAME pq_lint_statics_selftest COMMAND ${PQ_PWSH} -NoProfile -File ${PROJECT_SOURCE_DIR}/scripts/lint_statics.ps1 -SelfTest)
add_test(NAME pq_lint_statics COMMAND ${PQ_PWSH} -NoProfile -File ${PROJECT_SOURCE_DIR}/scripts/lint_statics.ps1 -Root ${PROJECT_SOURCE_DIR})
set_tests_properties(pq_lint_statics_selftest pq_lint_statics PROPERTIES TIMEOUT 120)
