# SW.8: starts EXE N times on PROJECT up to its first frame (PQ_STARTUP_EXIT=1) and fails on any crash, hang or
# non-zero exit. Before the fix about 1 start in 40 crashed in RivaTuner's Vulkan layer (two threads in the loader at
# startup); 77 from the first start = no display (skipped).
#   cmake -DEXE=<pqdaw> -DPROJECT=<dir> -DSETTINGS=<dir> -DN=40 -P startup_repeat.cmake
foreach(v EXE PROJECT SETTINGS N)
  if(NOT DEFINED ${v})
    message(FATAL_ERROR "startup_repeat.cmake: -D${v}=... is required")
  endif()
endforeach()

set(ENV{PQ_STARTUP_EXIT} 1)
set(ENV{PQ_SETTINGS_DIR} "${SETTINGS}")
set(ENV{PQ_NO_MIDI} 1)
set(ENV{PQ_NO_PLUGIN_SCAN} 1)
set(failures 0)
foreach(i RANGE 1 ${N})
  execute_process(COMMAND "${EXE}" --project "${PROJECT}" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out
    TIMEOUT 30)
  if(i EQUAL 1 AND rc STREQUAL "77")
    message(STATUS "no display")
    return()
  endif()
  if(NOT rc STREQUAL "0")
    math(EXPR failures "${failures} + 1")
    message(STATUS "start ${i}: '${rc}'\n${out}")
  endif()
endforeach()
if(failures GREATER 0)
  message(FATAL_ERROR "${failures} of ${N} starts failed")
endif()
message(STATUS "${N} of ${N} starts reached the first frame")
