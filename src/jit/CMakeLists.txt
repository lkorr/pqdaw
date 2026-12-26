pq_add_module(pq_jit
  SOURCES
    src/cache.cpp
    src/codegen.cpp
    src/compiler.cpp
    src/ir_key.cpp
    src/jit_image.cpp
    src/runtime.cpp
  DEPS pq_core pq_dsp pq_graph pq_engine
  PRIVATE_DEPS pq_llvm
)
# LLVM's inline header code trips C4702 (unreachable code) when instantiated in our /WX translation units; the
# warning is reported at the header lines, which /external:W0 does not cover for code-generation warnings.
target_compile_options(pq_jit PRIVATE /wd4702)

# OPT G1: what compiles a stage code's IR to its object, as a number in the stage codes' keys (src/cache.h stageKey): the files
# that decide the passes, the target options and the key itself, and the LLVM libraries linked. A change of any configures again.
set(_pipeline "")
foreach(_f compiler.cpp ir_key.cpp)
  set(_f "${CMAKE_CURRENT_SOURCE_DIR}/src/${_f}")
  file(SHA256 "${_f}" _hash)
  string(APPEND _pipeline "${_hash};")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
endforeach()
foreach(_l LLVMCodeGen LLVMSelectionDAG LLVMX86CodeGen LLVMScalarOpts LLVMTransformUtils)
  get_target_property(_f ${_l} LOCATION)
  file(SIZE "${_f}" _size)
  file(TIMESTAMP "${_f}" _time "%s" UTC)
  string(APPEND _pipeline "${_size}@${_time};")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
endforeach()
string(SHA256 _pipeline "${_pipeline}")
string(SUBSTRING "${_pipeline}" 0 16 _pipeline)
set_source_files_properties(src/cache.cpp PROPERTIES COMPILE_DEFINITIONS "PQ_JIT_PIPELINE=0x${_pipeline}ull")
