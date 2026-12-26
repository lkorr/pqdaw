# Benchmark executables. Not registered with CTest (except the runner smoke test at the end); run them from the
# release build and record results in RESULTS.md (runner benches: --csv + tools/bench/append_results.py).
#   pq_add_bench(pq_bench_core SOURCES core/bench_spsc.cpp DEPS pq_core)

add_library(pq_bench_support STATIC  # thread pinning, TSC, system load; the T1.11 runner (filter, CSV)
  support/pq_bench_support.cpp
  support/pq_bench_runner.cpp)
target_include_directories(pq_bench_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
pq_target_defaults(pq_bench_support)
# T1.11-fix1: the preset the benches were built with, from the compile flags (NDEBUG alone cannot tell ship from
# release), for the CSV and tools/bench/append_results.py: ship = Release + /GL (LTCG), check = Release with
# asserts (no /DNDEBUG), release = Release, dev = else.
if(PQ_FAST)
  set(PQ_BENCH_PRESET fast)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_CXX_FLAGS_RELEASE MATCHES "/GL")
  set(PQ_BENCH_PRESET ship)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT CMAKE_CXX_FLAGS_RELEASE MATCHES "NDEBUG")
  set(PQ_BENCH_PRESET check)
elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
  set(PQ_BENCH_PRESET release)
else()
  set(PQ_BENCH_PRESET dev)
endif()
target_compile_definitions(pq_bench_support PRIVATE PQ_BENCH_PRESET="${PQ_BENCH_PRESET}")

add_custom_target(pq_benches)  # every bench executable
function(pq_add_bench name)
  cmake_parse_arguments(A "" "" "SOURCES;DEPS" ${ARGN})
  add_executable(${name} ${A_SOURCES})
  target_link_libraries(${name} PRIVATE pq_bench_support ${A_DEPS})
  pq_target_defaults(${name})
  pq_segment_heap(${name})  # as the app's
  set(_dirs "")
  foreach(_s IN LISTS A_SOURCES)
    cmake_path(ABSOLUTE_PATH _s BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    cmake_path(GET _s PARENT_PATH _p)
    list(APPEND _dirs "${_p}")
  endforeach()
  pq_graph_record(bench ${name} ${_dirs})
  # T0.x-buildsize: in dev, benches are built only on request (`build.ps1 -Target <bench>`), or all of them with
  # `-Target pq_benches`. Recorded numbers come from ship anyway; dev bench binaries cost ~0.5 GB each when they link
  # LLVM. OPT J4: in check and fast too (~500 s of compile and link steps, and no test runs them). pq_bench_dsp stays in
  # `all` (the runner smoke test runs it).
  add_dependencies(pq_benches ${name})
  if(PQ_BENCH_PRESET MATCHES "^(dev|check|fast)$" AND NOT name STREQUAL "pq_bench_dsp")
    set_target_properties(${name} PROPERTIES EXCLUDE_FROM_ALL TRUE)
  endif()
endfunction()

# Benchmarks are added below as modules appear.

pq_add_bench(pq_bench_core SOURCES core/bench_rt_primitives.cpp DEPS pq_core)
pq_add_bench(pq_bench_tuning SOURCES tuning/bench_resolve.cpp DEPS pq_tuning)
pq_add_bench(pq_bench_fast_math SOURCES core/bench_fast_math.cpp DEPS pq_core)
pq_add_bench(pq_bench_time SOURCES core/bench_time.cpp DEPS pq_core)
pq_add_bench(pq_bench_grid SOURCES core/bench_grid.cpp DEPS pq_core)
pq_add_bench(pq_bench_mos SOURCES tuning/bench_mos.cpp DEPS pq_tuning)
pq_add_bench(pq_bench_scala_ji SOURCES tuning/bench_scala_ji.cpp DEPS pq_tuning)
pq_add_bench(pq_bench_ui SOURCES ui/bench_ui.cpp DEPS pq_ui pq_ui_scenes)
pq_add_bench(pq_bench_graph SOURCES graph/bench_patch.cpp DEPS pq_graph)
pq_add_bench(pq_bench_audio_io SOURCES engine/bench_audio_io.cpp DEPS pq_engine)
pq_add_bench(pq_bench_dsp SOURCES dsp/bench_atoms.cpp dsp/bench_resample.cpp dsp/bench_frame_table.cpp dsp/bench_oversample.cpp dsp/bench_wave_live.cpp dsp/bench_curve.cpp dsp/bench_svf.cpp dsp/bench_noise.cpp dsp/bench_arp.cpp dsp/bench_drum.cpp dsp/bench_warp.cpp dsp/bench_scope.cpp dsp/bench_plugin.cpp dsp/bench_convolve.cpp dsp/bench_imager.cpp dsp/bench_transient.cpp dsp/bench_crossover.cpp dsp/bench_visualizer.cpp DEPS pq_dsp pq_engine pq_plugins pq_signalsmith pq_pffft)  # T6.3: warp/* plays clips through pq_engine's ClipPlayer
# VP.4: plugin/* plays the test plugins (tests/plugins/test_plugins).
pq_use_build_paths(pq_bench_dsp)
add_dependencies(pq_bench_dsp pq_test_plugins)
pq_add_bench(pq_bench_text_lines SOURCES ui/bench_text_lines.cpp DEPS pq_ui pq_ui_scenes)
pq_add_bench(pq_bench_parse SOURCES graph/bench_parse.cpp DEPS pq_graph)
pq_add_bench(pq_bench_document SOURCES document/bench_document.cpp DEPS pq_doc)
pq_add_bench(pq_bench_widgets SOURCES ui/bench_widgets.cpp DEPS pq_ui)
pq_add_bench(pq_bench_controls SOURCES ui/bench_controls.cpp DEPS pq_ui pq_ui_scenes)
pq_add_bench(pq_bench_partial_redraw SOURCES ui/bench_partial_redraw.cpp DEPS pq_ui pq_ui_scenes)
pq_add_bench(pq_bench_infer SOURCES graph/bench_infer.cpp DEPS pq_graph)
pq_add_bench(pq_bench_serialize SOURCES document/bench_serialize.cpp DEPS pq_doc)
pq_add_bench(pq_bench_optimise SOURCES graph/bench_optimise.cpp DEPS pq_graph)
pq_add_bench(pq_bench_edit_ops SOURCES document/bench_edit_ops.cpp DEPS pq_doc)
# PF.6: doc::lower per structural edit (64 default-instrument tracks; 30 tracks x 8 effects with cross-track wires).
pq_add_bench(pq_bench_lower SOURCES document/bench_lower.cpp DEPS pq_doc)
pq_use_build_paths(pq_bench_lower)
target_compile_definitions(pq_bench_lower PRIVATE PQ_SOURCE_DIR=pq_build_source_dir)
pq_add_bench(pq_bench_schedule SOURCES graph/bench_schedule.cpp DEPS pq_graph)
pq_add_bench(pq_bench_interpreter SOURCES engine/bench_interpreter.cpp DEPS pq_engine)
pq_add_bench(pq_bench_shell SOURCES views/bench_shell.cpp DEPS pq_views)
pq_add_bench(pq_bench_voices SOURCES engine/bench_voices.cpp DEPS pq_engine)
pq_add_bench(pq_bench_jit SOURCES jit/bench_jit.cpp DEPS pq_jit)
# MO.1: the Math corpus (filters typed as Math programs) on both backends against hand-written C++ twins.
pq_add_bench(pq_bench_math_corpus SOURCES math_corpus/bench_math_corpus.cpp math_corpus/math_corpus.cpp DEPS pq_jit pq_doc)
# The twins are the bar: compiled as a DSP engineer would let the compiler (a·b + c contracted to FMA).
set_source_files_properties(math_corpus/math_corpus.cpp TARGET_DIRECTORY pq_bench_math_corpus PROPERTIES COMPILE_OPTIONS /fp:contract)
# JF.1: meta modules built only from Math modules vs the stock blocks they re-implement, through the playback path.
pq_add_bench(pq_bench_meta_math SOURCES meta_math_corpus/bench_meta_math.cpp meta_math_corpus/meta_math_corpus.cpp DEPS pq_app)
# T1b.3: the stdlib subcircuits (JIT, interpreter) vs their hand-written C++ references (tests/stdlib/).
pq_add_bench(pq_bench_stdlib SOURCES jit/bench_stdlib.cpp DEPS pq_jit)
pq_use_build_paths(pq_bench_stdlib)
target_compile_definitions(pq_bench_stdlib PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
# (GU.10: pq_bench_devices, the stock devices vs their C++ references, is retired: retired/bench/jit.)
# T4.5: what probes and cost meters cost on the stock devices, and the meter against a benchmark of the same image.
pq_add_bench(pq_bench_inspect SOURCES jit/bench_inspect.cpp DEPS pq_jit)
pq_use_build_paths(pq_bench_inspect)
target_compile_definitions(pq_bench_inspect PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
# T5.1 / T5.2: decode throughput per format, probes, PCM conversion, content hashes, the RT streaming read side.
pq_add_bench(pq_bench_media SOURCES media/bench_media.cpp DEPS pq_media)
pq_use_build_paths(pq_bench_media)
target_compile_definitions(pq_bench_media PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
# T5.9: browser search per keystroke, tags, index save/load on a synthetic 200k-entry index.
pq_add_bench(pq_bench_library SOURCES library/bench_library.cpp DEPS pq_library)
pq_add_bench(pq_bench_hot_swap SOURCES engine/bench_hot_swap.cpp DEPS pq_engine)
pq_add_bench(pq_bench_timeline SOURCES engine/bench_timeline.cpp DEPS pq_engine)
# T2.6: per-voice pitch cost of tuning as a signal (the tuning_hz kernel; a tuned track through the VoiceEngine).
pq_add_bench(pq_bench_tuning_signal SOURCES engine/bench_tuning_signal.cpp DEPS pq_engine)
# T6.2: plugin-delay compensation: one compensated input's cost per block, the plan at 128 tracks.
pq_add_bench(pq_bench_pdc SOURCES engine/bench_pdc.cpp DEPS pq_engine)
# T1.x-arch1: per-track compile units on the 30-track fixture (compile, per-unit vs whole, one-track edits).
pq_add_bench(pq_bench_project SOURCES engine/bench_project.cpp DEPS pq_jit)
# T1b.5: the interpreter -> JIT live swap (background compiler, Instant swaps) on the 30-track fixture.
pq_add_bench(pq_bench_live_swap SOURCES engine/bench_live_swap.cpp DEPS pq_compile)
# T1b.4: the JIT compile cache on the 30-track fixture: cold open with no cache, an empty cache and a warm cache.
pq_add_bench(pq_bench_jit_cache SOURCES engine/bench_jit_cache.cpp DEPS pq_compile)
# T1.x-silence: the idle 30-track stdlib reverb/delay project after its tails (asleep), and the sleep bookkeeping on
# the busy 30-track fixture (interp / JIT, sleep plans on / off).
pq_add_bench(pq_bench_silence SOURCES engine/bench_silence.cpp DEPS pq_compile)
pq_use_build_paths(pq_bench_silence)
target_compile_definitions(pq_bench_silence PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
# MT.1: unit-level parallelism: the fixture, 64 tracks and 16 voices at 1 / 2 / 4 / every-core threads (back-to-back and
# paced like a device), the dispatch cost per block, the idle project's worker CPU.
pq_add_bench(pq_bench_mt SOURCES engine/bench_parallel.cpp DEPS pq_compile pq_app)  # MT.6: clips16 through the link
pq_use_build_paths(pq_bench_mt)
target_compile_definitions(pq_bench_mt PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
target_link_libraries(pq_bench_mt PRIVATE avrt)  # --mmcss
# T3.17-fix2: the lowered mixer through the whole playback path (64 tracks x R returns, silent / notes, interp / JIT).
pq_add_bench(pq_bench_playback SOURCES app/bench_playback.cpp DEPS pq_app)
pq_add_bench(pq_bench_patch_cpu SOURCES app/bench_patch_cpu.cpp DEPS pq_app)  # CP.1: a saved project's CPU, notes held
# DR.1: the Drum Sampler through the playback path (16 loaded pads idle, a busy bar over 6 pads; vs 6 pads, one Sampler).
pq_add_bench(pq_bench_drum_sampler SOURCES app/bench_drum_sampler.cpp DEPS pq_app)
pq_use_build_paths(pq_bench_playback)  # GU.4: the gu4_modules fixture projects
target_compile_definitions(pq_bench_playback PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
# OP.0 (docs/plans/OP.md): whole-engine scenarios (idle, silent tracks, the stock synths, effects, analysers, warp
# modes, a mixed session) through the playback path, and a sampling profile of each (PQ_BENCH_SAMPLE; the linker map
# resolves its addresses: tools/bench/symbolize_samples.py).
pq_add_bench(pq_bench_scenarios SOURCES app/bench_scenarios.cpp DEPS pq_app)
# PF.9: the Math band-pass ticket's project (tests/app/fixtures/mx16_bandpass) steady and while a knob is dragged.
pq_add_bench(pq_bench_math_drag SOURCES app/bench_math_drag.cpp app/bench_math_band.cpp DEPS pq_app)
pq_use_build_paths(pq_bench_math_drag)
target_compile_definitions(pq_bench_math_drag PRIVATE PQ_TEST_DATA_DIR=pq_build_test_data_dir)
target_link_options(pq_bench_scenarios PRIVATE /MAP)
target_link_options(pq_bench_patch_cpu PRIVATE /MAP)  # CX.1: its profile (pq_sample_process) resolves through the map
target_link_options(pq_bench_drum_sampler PRIVATE /MAP)  # DQ.1a: its PQ_BENCH_SAMPLE profile resolves through the map
target_link_libraries(pq_bench_patch_cpu PRIVATE winmm)  # DQ.1b: --paced (timeBeginPeriod)
# AQ audit: what each stock module costs at its defaults, playing and in silence; --dump DIR: its unit schedules.
pq_add_bench(pq_bench_module_cost SOURCES app/bench_module_cost.cpp DEPS pq_app)
target_link_options(pq_bench_module_cost PRIVATE /MAP)
# OP.0: the same kind of profile of a RUNNING pqdaw (its UI thread, the device's audio thread): pq_sample_process <pid>
# <seconds> <out file>; resolve with pqdaw's linker map (link pqdaw with /MAP for that run).
pq_add_bench(pq_sample_process SOURCES support/sample_process.cpp)
# MT.0 (docs/plans/MT.md, docs/reviews/MT-measure.md): what the multithreaded engine could gain. pq_bench_mt_units: per
# unit / voice group / region costs of a project, the unit and region dependency graphs, the list-scheduled speedups at
# 2/4/7 workers (no engine change: every image is wrapped through the UnitBackend). pq_bench_mt_dispatch: wake latencies
# (WaitOnAddress, events, semaphores, spinning; MMCSS), queue / counter costs and a fork-join pool, idle and beside a busy
# neighbour process (standalone: MT.1 reuses it).
pq_add_bench(pq_bench_mt_units SOURCES mt/bench_mt_units.cpp DEPS pq_app)
pq_add_bench(pq_bench_mt_dispatch SOURCES mt/bench_mt_dispatch.cpp)
pq_add_bench(pq_bench_arrangement SOURCES views/bench_arrangement.cpp DEPS pq_views)
# T5.6: the arrangement over 64 audio tracks × 200 clips (waveform tiles; scroll / zoom / playhead frames, memory, idle).
pq_add_bench(pq_bench_arrangement_audio SOURCES views/bench_arrangement_audio.cpp DEPS pq_views)
pq_add_bench(pq_bench_mos_chart SOURCES views/bench_mos_chart.cpp DEPS pq_views)
pq_add_bench(pq_bench_mos_wheel SOURCES views/bench_mos_wheel.cpp DEPS pq_views)
pq_add_bench(pq_bench_mixer SOURCES views/bench_mixer.cpp DEPS pq_views)
pq_add_bench(pq_bench_automation SOURCES views/bench_automation.cpp DEPS pq_views)
# T1.11: the 32-op voice patch at 1/8/64 voices (interpreter, JIT) and the golden offline renders (T1.10).
# T1.11-fix1: + the proto-Operator at 64 voices (interpreter, JIT, crossfade; SPEC §13 calibration, bench/patches).
pq_add_bench(pq_bench_render SOURCES engine/bench_render.cpp DEPS pq_pqc)
pq_use_build_paths(pq_bench_render)
target_compile_definitions(pq_bench_render PRIVATE PQ_SOURCE_DIR=pq_build_source_dir)

# The bench tests: the T1.11 runner's options and CSV output (a few ms of measuring, any build), and
# tools/bench/append_results.py's checks (T1.11-fix1; needs a Python 3 interpreter, skipped without one).
add_test(NAME pq_bench_runner_smoke
  COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:pq_bench_dsp> -DCSV=${CMAKE_CURRENT_BINARY_DIR}/runner_smoke.csv
          -DPRESET=${PQ_BENCH_PRESET} -P ${CMAKE_CURRENT_SOURCE_DIR}/runner_smoke.cmake)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME pq_tools_append_results
    COMMAND Python3::Interpreter -B -I ${PROJECT_SOURCE_DIR}/tools/bench/test_append_results.py)
else()
  message(STATUS "pqdaw: no Python 3 interpreter; the append_results.py test (pq_tools_append_results) is not registered")
endif()
pq_add_bench(pq_bench_piano_roll SOURCES views/bench_piano_roll.cpp DEPS pq_views)
# T4.2 / T4.3: the circuit canvas over a 10k-atom patch (pan / zoom frames, tiles) and the auto-layout of 500-node patches.
pq_add_bench(pq_bench_circuit SOURCES views/bench_circuit.cpp DEPS pq_views)
# T4.4: the circuit editor on the largest stdlib patch: a keystroke (re-parse + id diff + layout, + scene), the debounced
# check, and the typing latency of the editor window (key -> document -> scene -> frame).
pq_add_bench(pq_bench_circuit_editor SOURCES views/bench_circuit_editor.cpp DEPS pq_views)
pq_use_build_paths(pq_bench_circuit_editor)
target_compile_definitions(pq_bench_circuit_editor PRIVATE PQ_SOURCE_DIR=pq_build_source_dir)
# T4.13: the project patch view over 64 tracks (model / scene builds, whole-project and band paints and pans, the morph).
# GU.3: the frame cost of a 200-element group panel (shared element tiles, direct, a value written).
pq_add_bench(pq_bench_group_panel SOURCES views/bench_group_panel.cpp DEPS pq_views)
pq_use_build_paths(pq_bench_group_panel)
target_compile_definitions(pq_bench_group_panel PRIVATE PQ_SOURCE_DIR=pq_build_source_dir)
pq_add_bench(pq_bench_project_patch SOURCES views/bench_project_patch.cpp DEPS pq_views)
pq_use_build_paths(pq_bench_project_patch)
target_compile_definitions(pq_bench_project_patch PRIVATE PQ_SOURCE_DIR=pq_build_source_dir)
# FD.8: what a click on a lane module's chip costs (the Matrix's Stages / N, the Reverb's preset / N): the compile
# pipeline by stage, and the same clicks in a headless app (views + link + an engine thread).
pq_add_bench(pq_bench_module_switch SOURCES app/bench_module_switch.cpp DEPS pq_app pq_views pq_ui)
# TB.11: several projects open in tabs: switch time, idle CPU, memory (the app's shell without a window).
pq_add_bench(pq_bench_tabs SOURCES app/bench_tabs.cpp DEPS pq_app pq_views pq_ui SDL3::SDL3-static psapi)
target_include_directories(pq_bench_tabs PRIVATE ${CMAKE_SOURCE_DIR}/src/app/src)  # shell_app.h
