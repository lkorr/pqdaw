# The `fast` preset (BS.3): the edit-compile-look loop. Not for verification (`check`) or measurement (`release`, `ship`).
#
# Most of the compile time of the document, views, app and their tests is parsing the same headers and optimising code
# whose speed nobody is measuring. In this preset those targets (pq_fast_target) compile unoptimised, with a precompiled
# header of the headers nearly all of them include; every other target (core, dsp, engine, jit, ui, dependencies: what
# audio and drawing run on) stays optimised, so the app is usable. Asserts are on. PQ_OPTIMIZED is not defined.
#
# A compile that uses a precompiled header cannot go through sccache, so these targets have no launcher: a fresh fast
# tree compiles them all once. Keep the lists below to headers that almost every file of the target includes anyway: a
# change to one recompiles everything that uses the PCH.
option(PQ_FAST "Fast-iteration build: UI, document and test code unoptimised with precompiled headers (preset fast)" OFF)

if(PQ_FAST)
  # The preset leaves CMAKE_<LANG>_FLAGS_RELEASE empty: the optimisation level is chosen here, per target.
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:$<IF:$<BOOL:$<TARGET_PROPERTY:PQ_UNOPTIMIZED>>,/Od;/Ob1;/bigobj,/O2;/Ob2>>")
endif()

set(_pq_pch_std
  <algorithm> <array> <atomic> <chrono> <cmath> <condition_variable> <cstdint> <filesystem> <functional> <map> <memory>
  <mutex> <numeric> <optional> <set> <span> <string> <string_view> <thread> <unordered_map> <utility> <variant> <vector>)
set(_pq_pch_doc pq/document/commands.h pq/document/model.h pq/document/store.h)
set(_pq_pch_ui ${_pq_pch_doc} pq/ui/controls.h pq/ui/widget.h)

# pq_fast_target(<target> <deps…>): does nothing outside the fast preset, or for a target that uses neither the
# document nor the views.
function(pq_fast_target target)
  if(NOT PQ_FAST)
    return()
  endif()
  if(target STREQUAL "pq_views" OR target STREQUAL "pq_app" OR "pq_views" IN_LIST ARGN OR "pq_app" IN_LIST ARGN)
    set(_headers ${_pq_pch_ui})
  elseif(target STREQUAL "pq_doc" OR "pq_doc" IN_LIST ARGN)
    set(_headers ${_pq_pch_doc})
  else()
    return()
  endif()
  set(_pch "")
  foreach(_h IN LISTS _pq_pch_std)
    string(REPLACE ">" "$<ANGLE-R>" _h "${_h}")
    list(APPEND _pch "$<$<COMPILE_LANGUAGE:CXX>:${_h}>")
  endforeach()
  foreach(_h IN LISTS _headers)
    list(APPEND _pch "$<$<COMPILE_LANGUAGE:CXX>:\"${_h}\">")
  endforeach()
  set_target_properties(${target} PROPERTIES PQ_UNOPTIMIZED ON DISABLE_PRECOMPILE_HEADERS OFF
                        C_COMPILER_LAUNCHER "" CXX_COMPILER_LAUNCHER "")
  target_precompile_headers(${target} PRIVATE ${_pch})
  if(ARGN)  # tests: locals that only PQ_OPTIMIZED checks read are unused here; `check` still fails on warnings
    target_compile_options(${target} PRIVATE /WX-)
  endif()
endfunction()

# Links with LLVM's lld-link when it is there (the app: ~2 s instead of ~7 s), and makes pqdaw's static libraries thin
# (llvm-lib /llvmlibthin: an index of the objects; pq_views.lib is 240 MB otherwise). Called after PqLLVM, which sets
# PQ_LLVM_DIR. The preset also turns off the JIT AOT seed (PQ_JIT_AOT_SEED), which runs the app after every link (~6 s).
macro(pq_fast_linker)
  if(PQ_FAST AND EXISTS "${PQ_LLVM_DIR}/bin/lld-link.exe")
    set(CMAKE_LINKER "${PQ_LLVM_DIR}/bin/lld-link.exe")
    if(EXISTS "${PQ_LLVM_DIR}/bin/llvm-lib.exe")
      set(CMAKE_AR "${PQ_LLVM_DIR}/bin/llvm-lib.exe")
      string(APPEND CMAKE_STATIC_LINKER_FLAGS " /llvmlibthin")
    endif()
    message(STATUS "pqdaw: fast preset links with ${CMAKE_LINKER}")
  endif()
endmacro()
