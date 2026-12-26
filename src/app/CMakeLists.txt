# pq_app: everything in the executable except main(), so tests can link the CLI and commands.
pq_add_module(pq_app
  SOURCES
    src/cli.cpp
    src/commands.cpp
    src/audio_commands.cpp
    src/play_command.cpp
    src/shell_app.cpp
    src/song_flight.cpp  # SS.3: another song is read while the view flies to it
    src/editor_sizes.cpp  # SS.2: how large the plugins' editors were
    src/song_picture_child.cpp  # SS.2: the helper process that draws the songs' pictures
    src/song_picture_maker.cpp  # ... and who starts it and asks it
    src/project_tab.cpp  # TB.3: one open project of the window (its link, context, views and services)
    src/sim_transport.cpp
    src/playhead_clock.cpp  # VS.26: the playhead between two reports
    src/startup.cpp
    src/pipeline_cache.cpp
    src/file_watch.cpp
    src/project_link.cpp
    src/plugin_pool.cpp  # VP.4: the link's plugin instances (slots, states, the main-thread pump)
    src/plugin_scanner.cpp  # VP.7: the plugin scan behind Preferences → Plugins and the catalog
    src/main_thread_calls.cpp  # VP.4b: plugin calls marshalled onto the main thread (offline renders' instances)
    src/plugin_watchdog.cpp  # PB.6: a hang in a plugin's editor call can always be quit
    src/editor_host.cpp  # VP.6: plugin editors — owned windows, node editors (hidden host windows, input, popups)
    src/editor_capture.cpp  # VP.6: Windows.Graphics.Capture of the hidden editors → D3D11 shared textures
    src/gl_capture.cpp  # VP.6c: OpenGL presents of hidden editors copied in-process (swap hooks, NV_DX_interop2)
    src/project_link_cost.cpp
    src/project_link_awake.cpp  # AF.1: why a track must stay live
    src/project_link_sleep.cpp  # AF.2: tracks that play their render while their circuit rests
    src/project_link_autosleep.cpp  # AF.3: heavy tracks nobody touches fall asleep by themselves
    src/project_link_reset.cpp  # MX.19: a block state reset (no recompile)
    src/project_link_sources.cpp  # VS.1: the Visualizer's source slots, their buses and latencies, whether edits have landed
    src/visualizer_clips.cpp  # VS.31: which places of the song have lost the clips that were printed there
    src/visualizer_revisions.cpp  # VS.1: which tracks an edit makes sound different at their `out`
    src/visualizer_service.cpp  # VS.1: the Visualizer's sources: taps, the analysis worker, revisions, the solo rule
    src/project_link_ji.cpp
    src/note_stage_render.cpp  # AP.7: the note devices offline (the roll preview, Flatten to clip)
    src/project_link_latency.cpp
    src/project_link_audio.cpp
    src/project_link_input.cpp
    src/project_link_mts.cpp  # VP.11: the MTS-ESP tables (source, per-plugin channels)
    src/project_link_record.cpp
    src/recording.cpp
    src/autosave.cpp
    src/midi_capture.cpp
    src/midi_input.cpp
    src/mts_esp.cpp  # VP.11: the MTS-ESP master (LibMTS loaded dynamically, the push thread)
    src/face_voices.cpp
    src/audio_output.cpp
    src/stream_copy.cpp
    src/audio_manager.cpp
    src/resident_memory.cpp  # PF.9b: a hard working-set minimum while a stream runs
    src/user_settings.cpp
    src/render_command.cpp
    src/export_render.cpp  # EX.1: the export render core (private link, passes, PDC trim, dither)
    src/export_service.cpp  # EX.2: the Export Audio window's port (runExport on a worker thread)
    src/freeze_service.cpp  # FZ.2: frozen-track renders (render document, key, cache, background thread)
    src/freeze_cache.cpp  # the renders in a project's cache/freeze that nothing uses any more
    src/render_edits.cpp  # FZ.4: Flatten / Bounce to New Track / Consolidate audio (render on a worker, one undo step)
    src/jit_cache.cpp
    src/patch_preview.cpp
    src/os_drop.cpp
    src/os_drag.cpp
    src/clip_export.cpp
    src/clip_waves.cpp  # SX.4: the rendered waveforms' source
    src/preview_service.cpp
    src/tone_service.cpp
    src/bug_reporter.cpp
    src/build_info.cpp
  DEPS pq_core pq_ui pq_ui_scenes pq_views pq_doc pq_engine pq_compile pq_plugins nlohmann_json::nlohmann_json
  PRIVATE_DEPS pq_speech SDL3::SDL3-static ole32 shell32 pq_rtmidi d3d11 dxgi windowsapp)
target_compile_options(pq_app PRIVATE /external:W0)
# VP.6: C++/WinRT and the D3D11 headers are the SDK's (angle brackets): no /W4 /WX for them.
set_source_files_properties(src/editor_capture.cpp PROPERTIES COMPILE_OPTIONS "/external:anglebrackets;/external:W0")

# T5.x-bugreport: the commit (and dirty state, preset) the executable was built from, for the bug report's build line.
# A header generated in the build directory at every build and rewritten only when it changes; only build_info.cpp
# includes it, so a new commit recompiles that one file. No absolute path goes into a compile definition.
if(PQ_FAST)
  set(_pq_preset fast)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_CXX_FLAGS_RELEASE MATCHES "/GL")
  set(_pq_preset ship)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT CMAKE_CXX_FLAGS_RELEASE MATCHES "NDEBUG")
  set(_pq_preset check)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
  set(_pq_preset release)
else()
  set(_pq_preset dev)
endif()
set(_pq_build_info_dir "${CMAKE_CURRENT_BINARY_DIR}/build_info")
add_custom_target(pq_build_info
  COMMAND ${CMAKE_COMMAND} -DSRC=${PQ_SOURCE_DIR} -DOUT=${_pq_build_info_dir}/pq_build_info.h -DPRESET=${_pq_preset}
          -P ${PQ_SOURCE_DIR}/cmake/PqBuildInfo.cmake
  BYPRODUCTS ${_pq_build_info_dir}/pq_build_info.h
  VERBATIM)
add_dependencies(pq_app pq_build_info)
set_source_files_properties(src/build_info.cpp PROPERTIES INCLUDE_DIRECTORIES ${_pq_build_info_dir})
# T3.17: the stdlib fallback location (pq::app::stdlibDir) for dev builds and tests.
pq_use_build_paths(pq_app)
target_compile_definitions(pq_app PRIVATE PQ_SOURCE_DIR=pq_build_source_dir)

pq_add_executable(pqdaw
  SOURCES src/main.cpp
  DEPS pq_app shell32)
# PX.0: a linker map beside pqdaw.exe (the binary is unchanged), so pq_sample_process profiles of a running app resolve
# with tools/bench/symbolize_samples.py <samples> build/<preset>/src/app/pqdaw.map (docs/plans/OP.md §1).
if(NOT PQ_FAST)
  target_link_options(pqdaw PRIVATE /MAP)
endif()

# T1b.4: the AOT seed (pq/app/jit_cache.h, QUESTIONS Q116). Right after every link, the new executable compiles
# the stock units (a new project, default-instrument tracks; 44.1/48/88.2/96 kHz) for the baseline CPU into
# <exe dir>/jit-aot, which it reads at run time: its entries are keyed by this very binary, so they are rebuilt with
# it (well under a second in release). Ship the directory next to pqdaw.exe.
option(PQ_JIT_AOT_SEED "Compile the JIT AOT seed (stock units) next to pqdaw.exe after each link" ON)
if(PQ_JIT_AOT_SEED)
  add_custom_command(TARGET pqdaw POST_BUILD
    COMMAND pqdaw --jit-aot "$<TARGET_FILE_DIR:pqdaw>/jit-aot"
    COMMENT "pqdaw: JIT AOT seed of the stock units (jit-aot/)"
    VERBATIM)
endif()
