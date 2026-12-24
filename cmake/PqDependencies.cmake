# Third-party dependencies. Add new ones here (not ad hoc in module CMakeLists) so versions stay in one place,
# and list each in docs/DEPENDENCIES.md with its archive hash.
#
# Every dependency is a release archive (the project's own release asset where it publishes one, else GitHub's
# tag archive) pinned by a SHA-256 URL_HASH: a tag can move, a hash cannot, and a configure needs neither git
# nor a clone (T0.1-fix1). To bump one: change the URL, download it, sha256sum it, and update the hash here
# and in docs/DEPENDENCIES.md.

include(FetchContent)
set(FETCHCONTENT_QUIET ON)
# Every third-party library is linked statically. Forced into the cache before any dependency is declared:
# RtAudio's CMakeLists declares option(BUILD_SHARED_LIBS ... ON), which would otherwise put ON in the cache
# for every dependency configured after it.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "pqdaw links every third-party library statically" FORCE)

# Downloaded archives are kept in one directory shared by every checkout and worktree (T0.x-buildspeed), keyed
# by their SHA-256, so a fresh worktree does not download them again. Each archive is downloaded to a unique
# temporary name, hash-checked, then renamed into place: concurrent configures never see a partial file. What
# is shared is only the verified archive; extraction and builds stay in each build tree (_deps). The compiler
# cache shares the compiled objects.
set(PQ_DOWNLOAD_CACHE "" CACHE PATH
  "Dependency archives shared by every checkout (empty: %LOCALAPPDATA%/pqdaw/downloads, else <build>/_downloads)")
if(PQ_DOWNLOAD_CACHE)
  set(_pq_download_cache "${PQ_DOWNLOAD_CACHE}")
elseif(DEFINED ENV{LOCALAPPDATA})
  file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/pqdaw/downloads" _pq_download_cache)
else()
  set(_pq_download_cache "${CMAKE_BINARY_DIR}/_downloads")
endif()

# pq_fetch_declare(<name> URL <url> [<mirror>...] URL_HASH SHA256=<hash> <other FetchContent_Declare args>)
# FetchContent_Declare with the archive fetched through the shared download cache.
function(pq_fetch_declare name)
  set(_urls "")
  set(_hash "")
  set(_rest "")
  set(_mode "")
  foreach(_arg IN LISTS ARGN)
    if(_arg STREQUAL "URL" OR _arg STREQUAL "URL_HASH")
      set(_mode "${_arg}")
    elseif(_mode STREQUAL "URL" AND NOT _arg MATCHES "^[A-Z_]+$")
      list(APPEND _urls "${_arg}")
    elseif(_mode STREQUAL "URL_HASH")
      if(NOT _arg MATCHES "^SHA256=([0-9a-f]+)$")
        message(FATAL_ERROR "pq_fetch_declare(${name}): URL_HASH must be SHA256=<lowercase hex>")
      endif()
      set(_hash "${CMAKE_MATCH_1}")
      set(_mode "")
    else()
      set(_mode "")
      list(APPEND _rest "${_arg}")
    endif()
  endforeach()
  if(NOT _urls OR NOT _hash)
    message(FATAL_ERROR "pq_fetch_declare(${name}): URL and URL_HASH SHA256=... are required")
  endif()
  list(GET _urls 0 _first)
  get_filename_component(_fname "${_first}" NAME)
  set(_file "${_pq_download_cache}/${_hash}/${_fname}")
  if(NOT EXISTS "${_file}")
    file(MAKE_DIRECTORY "${_pq_download_cache}/${_hash}")
    string(RANDOM LENGTH 16 _tag)
    set(_part "${_file}.${_tag}.part")
    foreach(_url IN LISTS _urls)
      message(STATUS "pqdaw: downloading ${_url}")
      file(DOWNLOAD "${_url}" "${_part}" STATUS _status TLS_VERIFY ON)
      list(GET _status 0 _code)
      if(_code EQUAL 0)
        file(SHA256 "${_part}" _got)
        if(_got STREQUAL _hash)
          file(RENAME "${_part}" "${_file}" RESULT _renamed)
          break()  # a failed rename means a concurrent configure put the same bytes there first
        endif()
        message(WARNING "pqdaw: ${_url}: SHA-256 ${_got}, expected ${_hash}")
      else()
        message(WARNING "pqdaw: ${_url}: download failed: ${_status}")
      endif()
    endforeach()
    file(REMOVE "${_part}")
    if(NOT EXISTS "${_file}")
      message(FATAL_ERROR "pq_fetch_declare(${name}): could not download a verified archive from: ${_urls}")
    endif()
  endif()
  # FetchContent checks the hash of the local file again before extracting it.
  FetchContent_Declare(${name} URL "${_file}" URL_HASH SHA256=${_hash} ${_rest})
endfunction()

# --- doctest (MIT): unit tests --------------------------------------------------------------
pq_fetch_declare(doctest
  URL      https://github.com/doctest/doctest/archive/refs/tags/v2.4.11.tar.gz
  URL_HASH SHA256=632ed2c05a7f53fa961381497bf8069093f0d6628c5f26286161fbd32a560186
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(DOCTEST_NO_INSTALL ON)
FetchContent_MakeAvailable(doctest)

# --- zlib (zlib) + zstd (BSD): required by the prebuilt LLVM's Support library ----------------
# LLVM's exported targets reference ZLIB::ZLIB and zstd::libzstd_static; we provide them.
pq_fetch_declare(zlib
  URL      https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.xz
  URL_HASH SHA256=38ef96b8dfe510d42707d9c781877914792541133e1870841463bfa73f883e32
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL)
set(ZLIB_BUILD_EXAMPLES OFF)
FetchContent_MakeAvailable(zlib)
if(NOT TARGET ZLIB::ZLIB)
  add_library(ZLIB::ZLIB ALIAS zlibstatic)
endif()

pq_fetch_declare(zstd
  URL      https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
  URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  build/cmake
  EXCLUDE_FROM_ALL)
set(ZSTD_BUILD_PROGRAMS OFF)
set(ZSTD_BUILD_TESTS OFF)
set(ZSTD_BUILD_SHARED OFF)
set(ZSTD_BUILD_STATIC ON)
set(ZSTD_LEGACY_SUPPORT OFF)
set(ZSTD_MULTITHREAD_SUPPORT OFF)
FetchContent_MakeAvailable(zstd)
# SZ.1: nothing in pqdaw compresses with zstd; only LLVM's Support library links it (llvm::compression, which the JIT
# never calls). Keep the fast strategy and drop the other block compressors (zstd maps a level to the nearest
# compiled-in strategy), ~250 KB of code.
target_compile_definitions(libzstd_static PRIVATE
  ZSTD_EXCLUDE_DFAST_BLOCK_COMPRESSOR ZSTD_EXCLUDE_GREEDY_BLOCK_COMPRESSOR ZSTD_EXCLUDE_LAZY_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_LAZY2_BLOCK_COMPRESSOR ZSTD_EXCLUDE_BTLAZY2_BLOCK_COMPRESSOR ZSTD_EXCLUDE_BTOPT_BLOCK_COMPRESSOR
  ZSTD_EXCLUDE_BTULTRA_BLOCK_COMPRESSOR)
if(NOT TARGET zstd::libzstd_static)
  add_library(zstd::libzstd_static ALIAS libzstd_static)
endif()

# --- nlohmann/json (MIT): pq_doc project-file schema migrations; JSON reading in tests (fixtures) --------------
# The release's source tarball (single include tree, ~110 KB) instead of a git clone of the full repository.
pq_fetch_declare(nlohmann_json
  URL      https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(JSON_BuildTests OFF CACHE INTERNAL "")
set(JSON_Install OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(nlohmann_json)

# --- pugixml (MIT): AL.1 — Ableton Live Sets (.als: gzip'd XML, inflated with our zlib) read by pq_doc ----------
pq_fetch_declare(pugixml
  URL      https://github.com/zeux/pugixml/releases/download/v1.14/pugixml-1.14.tar.gz
  URL_HASH SHA256=2f10e276870c64b1db6809050a75e11a897a8d7456c4be5c6b2e35a11168a015
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(PUGIXML_BUILD_TESTS OFF CACHE INTERNAL "")
set(PUGIXML_INSTALL OFF CACHE INTERNAL "")
set(PUGIXML_NO_EXCEPTIONS ON CACHE INTERNAL "")
FetchContent_MakeAvailable(pugixml)
# --- zlib include dirs for direct use (ui PNG encode/decode) ----------------------------------
# zlib 1.3.1's CMake sets directory-scoped include dirs only; zconf.h is generated in its binary dir.
target_include_directories(zlibstatic SYSTEM INTERFACE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})

# --- Vulkan (system SDK, Apache-2.0/MIT headers + loader): ui renderer ------------------------
# Needs $env:VULKAN_SDK (LunarG SDK 1.4.x). glslc compiles the UI shaders at build time.
find_package(Vulkan 1.3 REQUIRED COMPONENTS glslc)

# --- SDL3 (zlib): window, events, Vulkan surface ---------------------------------------------
pq_fetch_declare(SDL3
  URL      https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz
  URL_HASH SHA256=9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/patches/sdl3_no_dynapi.cmake  # SZ.1: no dynamic API
  EXCLUDE_FROM_ALL)
set(SDL_SHARED OFF)
set(SDL_STATIC ON)
set(SDL_TEST_LIBRARY OFF)
set(SDL_TESTS OFF)
set(SDL_EXAMPLES OFF)
set(SDL_INSTALL OFF)
# Subsystems pqdaw does not use (audio is RtAudio, rendering is our own Vulkan code).
set(SDL_AUDIO OFF)
set(SDL_CAMERA OFF)
set(SDL_GPU OFF)
set(SDL_RENDER OFF)
set(SDL_JOYSTICK OFF)
set(SDL_HAPTIC OFF)
set(SDL_HIDAPI OFF)
set(SDL_SENSOR OFF)
# SZ.1: windows only ever get a Vulkan surface (plugin editors' OpenGL is the plugin's own, not SDL's).
set(SDL_OPENGL OFF)
set(SDL_OPENGLES OFF)
FetchContent_MakeAvailable(SDL3)

# --- VulkanMemoryAllocator (MIT): GPU memory for the ui renderer ------------------------------
pq_fetch_declare(VulkanMemoryAllocator
  URL      https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.4.0.tar.gz
  URL_HASH SHA256=822aa850c6ce77346ae96a8a1d351d52e77e85929f35363849a0a4e638e0a2a1
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(VulkanMemoryAllocator)
add_library(pq_vma INTERFACE)
target_include_directories(pq_vma SYSTEM INTERFACE ${vulkanmemoryallocator_SOURCE_DIR}/include)
target_link_libraries(pq_vma INTERFACE Vulkan::Vulkan)


# --- RtAudio (MIT-style, see docs/DEPENDENCIES.md): audio device I/O for pq_engine --------------------------
# Release tarball of tag 6.0.1 (2023-08-01), SHA-256 pinned. Static library, /MT via CMAKE_MSVC_RUNTIME_LIBRARY.
# WASAPI only. RtAudio's ASIO backend is never built: it compiles the Steinberg ASIO SDK files RtAudio bundles,
# which are not permissively licensed; pqdaw has its own clean-room ASIO host (pq_engine AsioDevice, T0.6-fix2).
# SYSTEM: RtAudio's headers are third-party and must not see our /W4 /WX.
pq_fetch_declare(rtaudio
  URL      https://github.com/thestk/rtaudio/archive/refs/tags/6.0.1.tar.gz
  URL_HASH SHA256=7206c8b6cee43b474f43d64988fefaadfdcfc4264ed38d8de5f5d0e6ddb0a123
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SYSTEM
  EXCLUDE_FROM_ALL)
block()
  set(RTAUDIO_BUILD_SHARED_LIBS OFF)
  set(RTAUDIO_BUILD_TESTING OFF)
  set(RTAUDIO_BUILD_PYTHON OFF)
  set(RTAUDIO_API_WASAPI ON)
  set(RTAUDIO_API_ASIO OFF)
  set(RTAUDIO_API_DS OFF)
  set(RTAUDIO_API_JACK OFF)
  set(RTAUDIO_API_PULSE OFF)
  set(RTAUDIO_API_ALSA OFF)
  set(RTAUDIO_API_OSS OFF)
  set(RTAUDIO_API_CORE OFF)
  # RtAudio's "uninstall" target would collide with SDL3's.
  set(RTAUDIO_TARGETNAME_UNINSTALL rtaudio_uninstall CACHE STRING "Name of RtAudio's uninstall target" FORCE)
  set(CMAKE_POLICY_DEFAULT_CMP0090 NEW)  # export(PACKAGE) must not write to the user's package registry
  FetchContent_MakeAvailable(rtaudio)
endblock()
# Third-party code: silence its warnings instead of patching it.
target_compile_options(rtaudio PRIVATE /w)

# --- RtMidi (MIT-style, see docs/DEPENDENCIES.md): MIDI input for pq_app (T6.4) -------------------------------
# GitHub tag archive of 6.0.0 (2023-08-01), SHA-256 pinned. Populated only (its CMake project installs and builds
# tests): RtMidi.cpp is compiled here as `pq_rtmidi` with the WinMM backend only (__WINDOWS_MM__), warnings off, /MT
# via CMAKE_MSVC_RUNTIME_LIBRARY. Linked by pq_app only; the engine never includes it (docs/plans/M6.md).
pq_fetch_declare(rtmidi
  URL      https://github.com/thestk/rtmidi/archive/refs/tags/6.0.0.tar.gz
  URL_HASH SHA256=ef7bcda27fee6936b651c29ebe9544c74959d0b1583b716ce80a1c6fea7617f0
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(rtmidi)
add_library(pq_rtmidi STATIC ${rtmidi_SOURCE_DIR}/RtMidi.cpp)
# AQ.15: names as Windows gives them. RtMidi appends the port's place in the device list, so a port had another name after any
# MIDI device came or went (midi_input.cpp uniquePortNames tells equal devices apart).
target_compile_definitions(pq_rtmidi PUBLIC __WINDOWS_MM__ RTMIDI_DO_NOT_ENSURE_UNIQUE_PORTNAMES)
target_include_directories(pq_rtmidi SYSTEM PUBLIC ${rtmidi_SOURCE_DIR})
target_compile_options(pq_rtmidi PRIVATE /w)
target_link_libraries(pq_rtmidi PRIVATE winmm)

# --- FreeType (FTL, chosen over GPLv2) : hinted glyph rasterisation for ui text ----------------------------
# Built static with no optional dependencies: TrueType/CFF hinting and grayscale rendering need none of
# zlib/bzip2/png/brotli/harfbuzz (those cover compressed fonts, colour emoji and FreeType's own autohinter
# shaping, none of which pqdaw uses).
# The official release tarball: savannah, with the SourceForge mirror as a fallback (identical bytes).
pq_fetch_declare(freetype
  URL      https://download.savannah.gnu.org/releases/freetype/freetype-2.14.3.tar.xz
           https://downloads.sourceforge.net/project/freetype/freetype2/2.14.3/freetype-2.14.3.tar.xz
  URL_HASH SHA256=36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL)
set(FT_DISABLE_ZLIB ON)
set(FT_DISABLE_BZIP2 ON)
set(FT_DISABLE_PNG ON)
set(FT_DISABLE_HARFBUZZ ON)
set(FT_DISABLE_BROTLI ON)
set(FT_ENABLE_ERROR_STRINGS OFF)
set(SKIP_INSTALL_ALL ON)
FetchContent_MakeAvailable(freetype)
set_target_properties(freetype PROPERTIES SYSTEM ON)  # its headers are consumed as external (no /W4 /WX)
# SZ.1: register only the modules pqdaw's TrueType fonts need (cmake/freetype/pq_ftmodule.h); the linker drops the rest.
target_include_directories(freetype PRIVATE ${CMAKE_CURRENT_LIST_DIR}/freetype)
target_compile_definitions(freetype PRIVATE "FT_CONFIG_MODULES_H=\"pq_ftmodule.h\"")
# FreeType adds a Windows version resource (ftver.rc) even to the static library, where it is useless, and
# rc.exe rejects the command line Ninja generates for it here (RC1107). Drop it.
get_target_property(_pq_ft_srcs freetype SOURCES)
list(FILTER _pq_ft_srcs EXCLUDE REGEX "[.]rc$")
set_target_properties(freetype PROPERTIES SOURCES "${_pq_ft_srcs}")

# --- HarfBuzz (MIT): text shaping (kerning, ligatures, contextual alternates) for ui text ---------------------
# Compiled from the single-file amalgamation (src/harfbuzz.cc) rather than through HarfBuzz's own build: no
# ICU, glib, graphite, subsetter or FreeType integration (shaping uses HarfBuzz's own OpenType functions and
# linear advances; FreeType only rasterises, see src/ui/src/text.cpp).
pq_fetch_declare(harfbuzz
  URL      https://github.com/harfbuzz/harfbuzz/releases/download/14.5.1/harfbuzz-14.5.1.tar.xz
  URL_HASH SHA256=7e2fa4e8c7c98e8d8140671f5772542afaaa6acccfbd746506886b6d85f7f8d6
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake   # populate only; the target is defined below
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(harfbuzz)
add_library(pq_harfbuzz STATIC ${harfbuzz_SOURCE_DIR}/src/harfbuzz.cc)
target_include_directories(pq_harfbuzz SYSTEM PUBLIC ${harfbuzz_SOURCE_DIR}/src)
# SZ.1: HB_LEAN drops the APIs pqdaw never calls (serialisation, glyph names, metrics, math, colour, drawing,
# variations: Inter is a static font); HB_NO_AAT the Apple shaping tables (Inter has no morx/kerx). OpenType GSUB /
# GPOS shaping, which is all text.cpp uses, is unchanged. Not HB_MINI / HB_OPTIMIZE_SIZE: those also drop fallback
# shaping or trade shaping speed for size.
target_compile_definitions(pq_harfbuzz PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN HB_LEAN HB_NO_AAT)
target_compile_options(pq_harfbuzz PRIVATE /bigobj /W0 /utf-8)

# --- dr_libs (public domain or MIT-0): dr_wav, dr_flac, dr_mp3 for pq_media (T5.1) ----------------------------
# Single-header C decoders. No release archives: GitHub's archive of one master commit (2026-08-31, dr_wav 0.14.6 /
# dr_flac 0.13.4 / dr_mp3 0.7.4 in development, the newest commit at least two weeks old), SHA-256 pinned.
# Populated only (its own CMake project builds tests); each header is compiled once in its own C file in
# src/media/third_party/ with warnings off for that file only (target pq_media_codecs).
pq_fetch_declare(dr_libs
  URL      https://github.com/mackron/dr_libs/archive/dfe8377631000664666519fdb83da193fd8037f4.tar.gz
  URL_HASH SHA256=4654acb029f4f2a43ac2edb60c4cb09f40615b4b5bee9709954f910cb979e5fd
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(dr_libs)

# --- libFLAC (Xiph, BSD-3-Clause): FLAC encoding for Export Audio (EX.3) ---------------------------------------
# The official release tarball of 1.5.0 (2025-02-11; GitHub release asset, downloads.xiph.org as a fallback, identical
# bytes), SHA-256 pinned. Populated only: its CMake project configures programs, examples, tests, docs, Ogg and
# pthreads; pqdaw compiles libFLAC's C sources itself as the static `pq_flac` (no Ogg, no version resource, /MT via
# CMAKE_MSVC_RUNTIME_LIBRARY, warnings off), with the configure step replaced by cmake/flac/config.h. Decoding stays
# dr_flac's (pq_media_codecs); libFLAC's decoder is compiled only because the encoder's verify mode references it.
pq_fetch_declare(flac
  URL      https://github.com/xiph/flac/releases/download/1.5.0/flac-1.5.0.tar.xz
           https://downloads.xiph.org/releases/flac/flac-1.5.0.tar.xz
  URL_HASH SHA256=f2c1c76592a82ffff8413ba3c4a1299b6c7ab06c734dee03fd88630485c2b920
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(flac)
set(_pq_flac_src ${flac_SOURCE_DIR}/src/libFLAC)
add_library(pq_flac STATIC
  ${_pq_flac_src}/bitmath.c ${_pq_flac_src}/bitreader.c ${_pq_flac_src}/bitwriter.c ${_pq_flac_src}/cpu.c
  ${_pq_flac_src}/crc.c ${_pq_flac_src}/fixed.c ${_pq_flac_src}/fixed_intrin_sse2.c ${_pq_flac_src}/fixed_intrin_ssse3.c
  ${_pq_flac_src}/fixed_intrin_sse42.c ${_pq_flac_src}/fixed_intrin_avx2.c ${_pq_flac_src}/float.c
  ${_pq_flac_src}/format.c ${_pq_flac_src}/lpc.c ${_pq_flac_src}/lpc_intrin_sse2.c ${_pq_flac_src}/lpc_intrin_sse41.c
  ${_pq_flac_src}/lpc_intrin_avx2.c ${_pq_flac_src}/lpc_intrin_fma.c ${_pq_flac_src}/md5.c ${_pq_flac_src}/memory.c
  ${_pq_flac_src}/metadata_iterators.c ${_pq_flac_src}/metadata_object.c ${_pq_flac_src}/stream_decoder.c
  ${_pq_flac_src}/stream_encoder.c ${_pq_flac_src}/stream_encoder_intrin_sse2.c
  ${_pq_flac_src}/stream_encoder_intrin_ssse3.c ${_pq_flac_src}/stream_encoder_intrin_avx2.c
  ${_pq_flac_src}/stream_encoder_framing.c ${_pq_flac_src}/window.c
  ${flac_SOURCE_DIR}/src/share/win_utf8_io/win_utf8_io.c)
target_include_directories(pq_flac PRIVATE ${CMAKE_CURRENT_LIST_DIR}/flac ${_pq_flac_src}/include)
target_include_directories(pq_flac SYSTEM PUBLIC ${flac_SOURCE_DIR}/include)
target_compile_definitions(pq_flac PUBLIC FLAC__NO_DLL PRIVATE HAVE_CONFIG_H _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
# /fp:fast as upstream builds it for MSVC (the LPC analysis only: the bitstream stays lossless); /arch:AVX2 is
# pqdaw's baseline (upstream sets it on the AVX2 kernels alone and picks them at run time, as it still does here).
target_compile_options(pq_flac PRIVATE /W0 /utf-8 /fp:fast /arch:AVX2)

# --- stb (public domain or MIT): stb_vorbis (OGG Vorbis decoding) for pq_media (T5.1) -------------------------
# stb_vorbis.c v1.22 (unchanged since 2021) from one stb master commit (2026-08-02), SHA-256 pinned; populated only.
pq_fetch_declare(stb
  URL      https://github.com/nothings/stb/archive/2c980bb59875b0d32144a71867fbdebb2f77cd20.tar.gz
  URL_HASH SHA256=9a955b1b49a4410088a2e0ee2a9c057c3c907d0c1d75454144cb980aca0ba515
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(stb)

# --- signalsmith-stretch + signalsmith-linear (MIT): Complex / Complex Pro time-stretch for pq_engine (T6.5) ---------
# Header-only. stretch 1.4.0 (2026-09-25) names linear 0.6.4 (2026-09-25) as its dependency (its CMakeLists fetches it
# by git tag; we pin both tag archives by SHA-256 instead and populate them only, so neither CMakeLists runs).
# Included by src/engine/src/stretch_pool.cpp alone (SYSTEM, its warnings off for that TU); no local patch (the T6.5
# spike, tests/engine/test_stretch_pool.cpp, proves process() allocation-free as configured there).
pq_fetch_declare(signalsmith_stretch
  URL      https://github.com/Signalsmith-Audio/signalsmith-stretch/archive/refs/tags/1.4.0.tar.gz
  URL_HASH SHA256=077235709ecf2a358545e3ca7bdf32859f70f5c9afb4493e078bd753c9aff284
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
pq_fetch_declare(signalsmith_linear
  URL      https://github.com/Signalsmith-Audio/linear/archive/refs/tags/0.6.4.tar.gz
  URL_HASH SHA256=2cb10d84b96c626255ab46c4aa4c80f64ae532be487063cff6a08903c1445a56
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(signalsmith_stretch signalsmith_linear)
add_library(pq_signalsmith INTERFACE)
target_include_directories(pq_signalsmith SYSTEM INTERFACE
  ${signalsmith_stretch_SOURCE_DIR}/include ${signalsmith_linear_SOURCE_DIR}/include)

# --- PFFFT (FFTPACK licence, BSD-style): the `convolve` atom's FFT (CV.1) ------------------------------------------
# marton78/pffft v1.3.1 (2026-11-20), the tag archive, SHA-256 pinned. Populated only (its CMake project builds
# benchmarks, tests, double precision and the PFDSP library); pqdaw compiles the float transform alone as the static
# `pq_pffft` (SSE 4-wide; /MT via CMAKE_MSVC_RUNTIME_LIBRARY, warnings off). Measured against pq/dsp/fft.h and
# signalsmith-linear in bench/dsp/bench_convolve.cpp (bench/RESULTS.md, CV.1).
pq_fetch_declare(pffft
  URL      https://github.com/marton78/pffft/archive/refs/tags/v1.3.1.tar.gz
  URL_HASH SHA256=a816b45130762d6db3a1687cfdbd38b9189fce4a3309e781d2f6ab5c1bc034bf
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(pffft)
add_library(pq_pffft STATIC ${pffft_SOURCE_DIR}/src/pffft.c ${pffft_SOURCE_DIR}/src/pffft_common.c)
target_include_directories(pq_pffft PRIVATE ${pffft_SOURCE_DIR}/include/pffft ${pffft_SOURCE_DIR}/src)
target_include_directories(pq_pffft SYSTEM PUBLIC ${pffft_SOURCE_DIR}/include)
target_compile_definitions(pq_pffft PUBLIC PFFFT_STATIC_DEFINE PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_compile_options(pq_pffft PRIVATE /W0 /arch:AVX2)

# --- whisper.cpp (MIT): the dictation's speech recogniser, pq_speech (DC.1) -------------------------------------------
# ggml-org/whisper.cpp v1.9.6 (2026-11-23), the tag archive, SHA-256 pinned. Populated only: its CMake project builds the
# backends as libraries of their own, detects the CPU of the machine it builds on and wants install rules. pqdaw compiles
# the library, ggml and its CPU backend as the static `pq_whisper`: AVX2 + FMA + F16C + BMI2 (what the app requires
# anyway), no OpenMP, no GPU, warnings off, no /GL (nothing to gain, and 30 s of LTCG). whisper-aneforge.cpp is an empty
# stub outside macOS that whisper.cpp calls. The model is no part of the build: scripts/get-voice-model.ps1.
pq_fetch_declare(whisper
  URL      https://github.com/ggml-org/whisper.cpp/archive/refs/tags/v1.9.6.tar.gz
  URL_HASH SHA256=7ab15dc88022d2425ad94dcffd8abbf1b6d7018089b4e48d6b40780738e0b445
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(whisper)
set(_ggml ${whisper_SOURCE_DIR}/ggml/src)
add_library(pq_whisper STATIC
  ${whisper_SOURCE_DIR}/src/whisper.cpp ${whisper_SOURCE_DIR}/src/aneforge/whisper-aneforge.cpp
  ${_ggml}/ggml.c ${_ggml}/ggml.cpp ${_ggml}/ggml-alloc.c ${_ggml}/ggml-backend.cpp ${_ggml}/ggml-backend-meta.cpp
  ${_ggml}/ggml-backend-dl.cpp ${_ggml}/ggml-backend-reg.cpp ${_ggml}/ggml-opt.cpp ${_ggml}/ggml-threading.cpp
  ${_ggml}/ggml-quants.c ${_ggml}/gguf.cpp
  ${_ggml}/ggml-cpu/ggml-cpu.c ${_ggml}/ggml-cpu/ggml-cpu.cpp ${_ggml}/ggml-cpu/repack.cpp ${_ggml}/ggml-cpu/hbm.cpp
  ${_ggml}/ggml-cpu/quants.c ${_ggml}/ggml-cpu/traits.cpp ${_ggml}/ggml-cpu/amx/amx.cpp ${_ggml}/ggml-cpu/amx/mmq.cpp
  ${_ggml}/ggml-cpu/tiled/tiled.cpp ${_ggml}/ggml-cpu/tiled/tiled-kernel.cpp ${_ggml}/ggml-cpu/binary-ops.cpp
  ${_ggml}/ggml-cpu/unary-ops.cpp ${_ggml}/ggml-cpu/vec.cpp ${_ggml}/ggml-cpu/ops.cpp
  ${_ggml}/ggml-cpu/arch/x86/quants.c ${_ggml}/ggml-cpu/arch/x86/repack.cpp)
set(GGML_VERSION 1.0.0)
set(GGML_BUILD_COMMIT v1.9.6)
configure_file(${_ggml}/ggml-version.h.in ${CMAKE_BINARY_DIR}/_deps/whisper-gen/ggml-version.h @ONLY)
target_include_directories(pq_whisper
  PRIVATE ${_ggml} ${_ggml}/ggml-cpu ${whisper_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/_deps/whisper-gen
          ${whisper_SOURCE_DIR}/include ${whisper_SOURCE_DIR}/ggml/include)
target_include_directories(pq_whisper SYSTEM INTERFACE ${whisper_SOURCE_DIR}/include ${whisper_SOURCE_DIR}/ggml/include)
target_compile_definitions(pq_whisper PRIVATE GGML_USE_CPU GGML_USE_CPU_REPACK GGML_AVX2 GGML_FMA GGML_F16C GGML_BMI2 __BMI2__
  _CRT_SECURE_NO_WARNINGS NOMINMAX WHISPER_VERSION="1.9.6")
target_compile_options(pq_whisper PRIVATE /W0 /utf-8 /arch:AVX2 /GL-)
target_link_libraries(pq_whisper PRIVATE advapi32)

# --- VST3 SDK (MIT since 3.8.0) + CLAP (MIT): plugin hosting for pq_plugins (VP.3) ----------------------------------
# VST3: the SDK repository is a set of git submodules, so its tag archive is empty; the three submodules we need are
# pinned one by one, as GitHub tag archives of v3.8.1_build_84 (2026-08-11), SHA-256 pinned, each extracted into one
# common root (<_deps>/vst3sdk/{pluginterfaces,base,public.sdk}) so the SDK's own include paths resolve. The LICENSE.txt
# of all three in that tag is the MIT licence (© 2026 Steinberg Media Technologies GmbH). Populated only: the SDK's
# CMake (vst3_cmake, VSTGUI, samples, validator) is not used. pqdaw compiles the hosting sources itself as the static
# `pq_vst3sdk` (pluginterfaces + base + public.sdk hosting helpers; /MT via CMAKE_MSVC_RUNTIME_LIBRARY, warnings off)
# and, for the test plugins only, `pq_vst3sdk_plugin` (SingleComponentEffect, buses, parameters, CPluginView) plus
# the plug-in entry sources in PQ_VST3SDK_PLUGIN_MAIN (dllmain.cpp, pluginfactory.cpp: compiled into each test .vst3).
set(_pq_vst3_root "${CMAKE_BINARY_DIR}/_deps/vst3sdk")
pq_fetch_declare(vst3_pluginterfaces
  URL      https://github.com/steinbergmedia/vst3_pluginterfaces/archive/refs/tags/v3.8.1_build_84.tar.gz
  URL_HASH SHA256=19e88e225b6ecb4a3c429d3ff2fd511be9c6c8b8b1c7e86b05949b45c0553e2d
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_DIR     ${_pq_vst3_root}/pluginterfaces
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
pq_fetch_declare(vst3_base
  URL      https://github.com/steinbergmedia/vst3_base/archive/refs/tags/v3.8.1_build_84.tar.gz
  URL_HASH SHA256=3ac62b2e271b87863ce50399b40549c204fc21065134247f87d8b84381692ced
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_DIR     ${_pq_vst3_root}/base
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
pq_fetch_declare(vst3_public_sdk
  URL      https://github.com/steinbergmedia/vst3_public_sdk/archive/refs/tags/v3.8.1_build_84.tar.gz
  URL_HASH SHA256=f683db0c831dd6603a1bb8c7747a6e1dd223ac3423e288b08c5706cf30b76ae8
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_DIR     ${_pq_vst3_root}/public.sdk
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(vst3_pluginterfaces vst3_base vst3_public_sdk)
set(_pq_vpi ${_pq_vst3_root}/pluginterfaces)
set(_pq_vb ${_pq_vst3_root}/base)
set(_pq_vps ${_pq_vst3_root}/public.sdk/source)
add_library(pq_vst3sdk STATIC
  ${_pq_vpi}/base/coreiids.cpp ${_pq_vpi}/base/funknown.cpp ${_pq_vpi}/base/ustring.cpp
  ${_pq_vpi}/base/conststringtable.cpp
  ${_pq_vb}/source/baseiids.cpp ${_pq_vb}/source/fbuffer.cpp ${_pq_vb}/source/fdebug.cpp ${_pq_vb}/source/fobject.cpp
  ${_pq_vb}/source/fstreamer.cpp ${_pq_vb}/source/fstring.cpp ${_pq_vb}/source/updatehandler.cpp
  ${_pq_vb}/thread/source/flock.cpp ${_pq_vb}/thread/source/fcondition.cpp
  ${_pq_vps}/common/commoniids.cpp ${_pq_vps}/common/memorystream.cpp ${_pq_vps}/common/commonstringconvert.cpp
  ${_pq_vps}/common/threadchecker_win32.cpp
  ${_pq_vps}/vst/vstinitiids.cpp ${_pq_vps}/vst/utility/stringconvert.cpp
  ${_pq_vps}/vst/hosting/connectionproxy.cpp ${_pq_vps}/vst/hosting/eventlist.cpp
  ${_pq_vps}/vst/hosting/hostclasses.cpp ${_pq_vps}/vst/hosting/module.cpp ${_pq_vps}/vst/hosting/module_win32.cpp
  ${_pq_vps}/vst/hosting/parameterchanges.cpp ${_pq_vps}/vst/hosting/pluginterfacesupport.cpp
  ${_pq_vps}/vst/hosting/plugprovider.cpp ${_pq_vps}/vst/hosting/processdata.cpp)
target_include_directories(pq_vst3sdk SYSTEM PUBLIC ${_pq_vst3_root})
# RELEASE: the SDK's fdebug.h wants DEVELOPMENT or RELEASE (or _DEBUG / NDEBUG, which the check preset has neither of).
target_compile_definitions(pq_vst3sdk PUBLIC RELEASE=1 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
                           _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING)
target_compile_options(pq_vst3sdk PRIVATE /W0 /utf-8 /arch:AVX2 /EHsc)
target_link_libraries(pq_vst3sdk PUBLIC ole32 shell32)
# C++17: module_win32.cpp passes std::filesystem::path::u8string() as std::string (char8_t in C++20).
set_target_properties(pq_vst3sdk PROPERTIES CXX_STANDARD 17)
# Plug-in side (test plugins only).
add_library(pq_vst3sdk_plugin STATIC
  ${_pq_vps}/vst/vstsinglecomponenteffect.cpp ${_pq_vps}/vst/vstcomponentbase.cpp ${_pq_vps}/vst/vstbus.cpp
  ${_pq_vps}/vst/vstparameters.cpp ${_pq_vps}/vst/vstnoteexpressiontypes.cpp
  ${_pq_vps}/common/pluginview.cpp)
target_link_libraries(pq_vst3sdk_plugin PUBLIC pq_vst3sdk)
target_compile_definitions(pq_vst3sdk_plugin PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(pq_vst3sdk_plugin PRIVATE /W0 /utf-8 /arch:AVX2 /EHsc)
set_target_properties(pq_vst3sdk_plugin PROPERTIES CXX_STANDARD 17)
set(PQ_VST3SDK_PLUGIN_MAIN ${_pq_vps}/main/dllmain.cpp ${_pq_vps}/main/pluginfactory.cpp CACHE INTERNAL "")

# CLAP: headers only (the C ABI), GitHub tag archive of 1.2.10 (2026-07-13), SHA-256 pinned, populated only.
pq_fetch_declare(clap
  URL      https://github.com/free-audio/clap/archive/refs/tags/1.2.10.tar.gz
  URL_HASH SHA256=58fdb977c6678859c15d57942378b651399178f49a3a8ecad1813b9f231dc096
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR  pq-no-cmake
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(clap)
add_library(pq_clap INTERFACE)
target_include_directories(pq_clap SYSTEM INTERFACE ${clap_SOURCE_DIR}/include)

# --- MTS-ESP (VP.11): nothing fetched ------------------------------------------------------------------------------------
# pq_app's MTS-ESP master (src/app/src/mts_esp.cpp) is adapted from the MTS-ESP SDK's Master/libMTSMaster.cpp (0BSD,
# github.com/ODDSound/MTS-ESP commit f214739b8832e7f297cb9970d0c0efbf783f1462, 2026-02-04): the export names and
# signatures, loaded at run time from the user's LIBMTS.dll. No SDK file is compiled or vendored; LIBMTS.dll is never
# shipped (docs/DEPENDENCIES.md "Interoperability").
