# Test plugins (VP.3, tests/plugins/pq_test_plugin_api.h): built into <build>/test_plugins (PQ_TEST_PLUGINS_DIR via
# pq_build_paths), never installed. Plain DLLs with our warning flags; no allocation trap (they are third-party code to
# the host under test).
set(PQ_TEST_PLUGINS_OUT "${CMAKE_BINARY_DIR}/test_plugins" CACHE INTERNAL "")

function(pq_test_plugin name)
  cmake_parse_arguments(A "" "SUFFIX;DIR;OUTPUT_NAME" "SOURCES;DEPS;DEFS" ${ARGN})
  add_library(${name} MODULE ${A_SOURCES})
  target_link_libraries(${name} PRIVATE ${A_DEPS})
  target_compile_definitions(${name} PRIVATE ${A_DEFS})
  pq_target_defaults(${name})
  target_compile_options(${name} PRIVATE /external:W0)
  set_target_properties(${name} PROPERTIES PREFIX "" SUFFIX "${A_SUFFIX}" OUTPUT_NAME "${A_OUTPUT_NAME}"
    LIBRARY_OUTPUT_DIRECTORY "${A_DIR}" ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib/${name}")
endfunction()

# OBJECT: its exported functions go into each DLL whole.
add_library(pq_test_synth_core OBJECT synth_core.cpp)
pq_target_defaults(pq_test_synth_core)
target_link_libraries(pq_test_synth_core PUBLIC user32 gdi32 ole32 opengl32)

# pq_test_synth.vst3 as a bundle (Contents/x86_64-win/), the rest as single files.
pq_test_plugin(pq_test_synth_vst3 SUFFIX .vst3 OUTPUT_NAME pq_test_synth
  DIR "${PQ_TEST_PLUGINS_OUT}/pq_test_synth.vst3/Contents/x86_64-win"
  SOURCES synth_vst3.cpp ${PQ_VST3SDK_PLUGIN_MAIN} DEPS pq_test_synth_core pq_vst3sdk_plugin)
pq_test_plugin(pq_test_synth_clap SUFFIX .clap OUTPUT_NAME pq_test_synth DIR "${PQ_TEST_PLUGINS_OUT}"
  SOURCES synth_clap.cpp DEPS pq_test_synth_core pq_clap)
pq_test_plugin(pq_test_fx_vst3 SUFFIX .vst3 OUTPUT_NAME pq_test_fx DIR "${PQ_TEST_PLUGINS_OUT}"
  SOURCES fx.cpp ${PQ_VST3SDK_PLUGIN_MAIN} DEPS pq_vst3sdk_plugin DEFS PQ_FX_VST3)
pq_test_plugin(pq_test_fx_clap SUFFIX .clap OUTPUT_NAME pq_test_fx DIR "${PQ_TEST_PLUGINS_OUT}"
  SOURCES fx.cpp DEPS pq_clap DEFS PQ_FX_CLAP)
pq_test_plugin(pq_test_crash_vst3 SUFFIX .vst3 OUTPUT_NAME pq_test_crash DIR "${PQ_TEST_PLUGINS_OUT}/crash"
  SOURCES crash.cpp DEFS PQ_CRASH_VST3)
pq_test_plugin(pq_test_crash_clap SUFFIX .clap OUTPUT_NAME pq_test_crash DIR "${PQ_TEST_PLUGINS_OUT}/crash"
  SOURCES crash.cpp DEPS pq_clap DEFS PQ_CRASH_CLAP)
pq_test_plugin(pq_test_hang_clap SUFFIX .clap OUTPUT_NAME pq_test_hang DIR "${PQ_TEST_PLUGINS_OUT}/hang"
  SOURCES crash.cpp DEPS pq_clap DEFS PQ_HANG_CLAP)

add_custom_target(pq_test_plugins DEPENDS pq_test_synth_vst3 pq_test_synth_clap pq_test_fx_vst3 pq_test_fx_clap
  pq_test_crash_vst3 pq_test_crash_clap pq_test_hang_clap)
