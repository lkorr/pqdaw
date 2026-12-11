# SZ.1: SDL3's dynamic API (SDL_dynapi.c) is a jump table of every SDL function, so the linker's /OPT:REF keeps the
# whole library (renderers, gamepads, surfaces, YUV, audio conversion) even though pqdaw calls ~45 functions. It
# exists to let an end user swap in a newer SDL3.dll under a statically linked app (SDL3_DYNAMIC_API); pqdaw does
# not offer that. SDL only allows turning it off by editing this header (a -D is rejected with #error), so the
# FetchContent patch step does exactly that. Idempotent: a second run finds nothing to replace.
set(_h "${CMAKE_CURRENT_SOURCE_DIR}/src/dynapi/SDL_dynapi.h")
file(READ "${_h}" _text)
set(_from "#ifndef SDL_DYNAMIC_API\n#define SDL_DYNAMIC_API 1\n#endif")
set(_to "#ifndef SDL_DYNAMIC_API\n#define SDL_DYNAMIC_API 0 // pqdaw (SZ.1): off, see cmake/patches/sdl3_no_dynapi.cmake\n#endif")
string(FIND "${_text}" "${_from}" _at)
if(_at GREATER -1)
  string(REPLACE "${_from}" "${_to}" _text "${_text}")
  file(WRITE "${_h}" "${_text}")
else()
  string(FIND "${_text}" "pqdaw (SZ.1)" _done)
  if(_done EQUAL -1)
    message(FATAL_ERROR "sdl3_no_dynapi: the SDL_DYNAMIC_API default was not found in ${_h} (SDL changed?)")
  endif()
endif()
