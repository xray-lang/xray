# CMakeLists.txt
# Author: xingleixu@gmail.com
# Xray Language Interpreter Build Configuration

cmake_minimum_required(VERSION 3.21)

# MSVC emits localized /showIncludes lines.  Ninja can record header
# dependencies only when its configured prefix is byte-for-byte identical to
# the compiler output, so request a stable diagnostic language before CMake
# enables and probes the C compiler.
if(CMAKE_HOST_WIN32)
    set(ENV{VSLANG} "1033")
endif()

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(Xray
    VERSION 0.9.2
    DESCRIPTION "Xray Programming Language Interpreter"
    LANGUAGES C CXX ASM
)

if(APPLE)
    # Darwin's owned OS adapters also need BSD declarations in standalone tests.
    add_compile_definitions(_DARWIN_C_SOURCE)
endif()

# ----------------------------------------------------------------------------
# Compiler cache
#
# 1087 translation units means a touched header, a generator flip, or the ASan
# lane's from-scratch rebuild of the whole compiler all pay full compile cost.
# ccache turns the repeats into hash lookups. Opt-out rather than opt-in: it is
# transparent, and XRAY_USE_COMPILER_CACHE=OFF disables it when a build must be
# measured or bit-reproduced.
#
# Silently skipped when no cache program is installed, so this never becomes a
# build prerequisite.
# ----------------------------------------------------------------------------
option(XRAY_USE_COMPILER_CACHE "Route C/C++ compiles through ccache/sccache when available" ON)
if(XRAY_USE_COMPILER_CACHE AND NOT CMAKE_C_COMPILER_LAUNCHER)
    find_program(XRAY_COMPILER_CACHE NAMES ccache sccache)
    if(XRAY_COMPILER_CACHE)
        if(XRAY_COMPILER_CACHE MATCHES "ccache")
            # ccache's fast "direct" mode misses whenever an include's mtime/ctime
            # churns without a content change — routine here, with generated
            # headers and git checkouts — and falls back to the much slower
            # preprocessor mode (measured: only 29% direct hits). Trust the
            # content hash over the timestamp, and ignore the __TIME__ macro
            # family (unused in this tree), so edits land as direct hits. Wrapped
            # through `cmake -E env` so it is set at compile time and stays
            # portable; sccache ignores CCACHE_* and is left unwrapped.
            set(_xray_cache_launcher
                "${CMAKE_COMMAND}" -E env
                "CCACHE_SLOPPINESS=include_file_mtime,include_file_ctime,time_macros"
                "${XRAY_COMPILER_CACHE}")
        else()
            set(_xray_cache_launcher "${XRAY_COMPILER_CACHE}")
        endif()
        set(CMAKE_C_COMPILER_LAUNCHER "${_xray_cache_launcher}")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${_xray_cache_launcher}")
        message(STATUS "Compiler cache: ${XRAY_COMPILER_CACHE}")
    else()
        message(STATUS "Compiler cache: not found (install ccache to speed up rebuilds)")
    endif()
endif()

# Keep the MSVC process language stable for every compile, including build
# invocations launched from an IDE or a shell whose locale differs from the
# configure environment.  This wrapper deliberately preserves an existing
# ccache, sccache, or user-provided launcher as its tail command.
if(CMAKE_HOST_WIN32 AND MSVC)
    if(NOT CMAKE_GENERATOR MATCHES "Ninja")
        message(FATAL_ERROR "Xray requires the Ninja generator for MSVC builds")
    endif()
    # CMake's ENCODING AUTO probe can decode modern cl.exe's UTF-8 diagnostic
    # stream using the active ANSI code page.  On localized Windows hosts that
    # produces mojibake in rules.ninja and silently drops every header
    # dependency.  Repeat the probe with the encoding cl.exe actually emits
    # and install its exact prefix before build rules are written.  VSLANG is
    # still applied to configure and build processes, but this does not assume
    # that every installed cl.exe translates it to English.
    set(_xray_showincludes_dir "${CMAKE_BINARY_DIR}/CMakeFiles/XrayShowIncludes")
    file(MAKE_DIRECTORY "${_xray_showincludes_dir}")
    file(WRITE "${_xray_showincludes_dir}/probe.h" "\n")
    file(WRITE "${_xray_showincludes_dir}/probe.c"
        "#include \"probe.h\"\nint main(void) { return 0; }\n")
    execute_process(
        COMMAND "${CMAKE_C_COMPILER}" /nologo /showIncludes /c probe.c
        WORKING_DIRECTORY "${_xray_showincludes_dir}"
        OUTPUT_VARIABLE _xray_showincludes_output
        ERROR_VARIABLE _xray_showincludes_error
        RESULT_VARIABLE _xray_showincludes_result
        ENCODING UTF-8
    )
    if(NOT _xray_showincludes_result EQUAL 0 OR
       NOT _xray_showincludes_output MATCHES
           "(^|\n)([^:\n][^:\n]+:[^:\n]*[^: \n][^: \n]:?[ \t]+)([A-Za-z]:\\\\|\\./|\\.\\\\|/)")
        message(FATAL_ERROR
            "Unable to determine the UTF-8 MSVC /showIncludes prefix:\n"
            "${_xray_showincludes_output}${_xray_showincludes_error}")
    endif()
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")

    function(_xray_wrap_msvc_launcher language)
        set(_xray_existing_launcher "${CMAKE_${language}_COMPILER_LAUNCHER}")
        set(_xray_vslang_launcher "${CMAKE_COMMAND};-E;env;VSLANG=1033")
        set(_xray_launcher "${_xray_vslang_launcher}")
        if(_xray_existing_launcher)
            list(LENGTH _xray_existing_launcher _xray_existing_launcher_length)
            if(_xray_existing_launcher_length GREATER_EQUAL 4)
                list(SUBLIST _xray_existing_launcher 0 4 _xray_existing_prefix)
            endif()
            if(NOT "${_xray_existing_prefix}" STREQUAL "${_xray_vslang_launcher}")
                list(APPEND _xray_launcher ${_xray_existing_launcher})
            else()
                set(_xray_launcher "${_xray_existing_launcher}")
            endif()
        endif()
        set(CMAKE_${language}_COMPILER_LAUNCHER "${_xray_launcher}" PARENT_SCOPE)
    endfunction()

    _xray_wrap_msvc_launcher(C)
    _xray_wrap_msvc_launcher(CXX)
endif()

# Configure and each identity consumer use the same authentic Git capture.
find_package(Git QUIET)
include("${CMAKE_SOURCE_DIR}/cmake/XrayBuildIdentity.cmake")
xray_capture_build_identity("${CMAKE_SOURCE_DIR}" "${GIT_EXECUTABLE}")

set(XRAY_PREFERRED_ZIG_VERSION "0.16.0" CACHE STRING
    "Preferred managed Zig version for the current toolchain protocol")
set(XRAY_REQUIRED_ZIG_RANGE ">=0.16.0 <0.17.0" CACHE STRING
    "Supported managed Zig version range")
set(XRAY_TOOLCHAIN_PROTOCOL 1 CACHE STRING "AOT toolchain provider protocol version")

if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    list(LENGTH CMAKE_OSX_ARCHITECTURES _XRAY_OSX_ARCH_COUNT)
    if(NOT _XRAY_OSX_ARCH_COUNT EQUAL 1)
        message(FATAL_ERROR
            "Release payload identity requires exactly one CMAKE_OSX_ARCHITECTURES value")
    endif()
    list(GET CMAKE_OSX_ARCHITECTURES 0 _XRAY_RELEASE_PROCESSOR)
else()
    set(_XRAY_RELEASE_PROCESSOR "${CMAKE_SYSTEM_PROCESSOR}")
endif()
function(_xray_normalize_architecture processor output)
    string(TOLOWER "${processor}" architecture)
    if(architecture MATCHES "^(aarch64|arm64)$")
        set(architecture "arm64")
    elseif(architecture MATCHES "^(amd64|x64|x86_64)$")
        set(architecture "x86_64")
    endif()
    set(${output} "${architecture}" PARENT_SCOPE)
endfunction()
_xray_normalize_architecture("${_XRAY_RELEASE_PROCESSOR}" _XRAY_RELEASE_ARCH)
if(APPLE)
    set(XRAY_RELEASE_TARGET "macos-${_XRAY_RELEASE_ARCH}")
    if(_XRAY_RELEASE_ARCH STREQUAL "arm64")
        set(XRAY_HOST_TARGET_ABI "aarch64-apple-darwin")
    else()
        set(XRAY_HOST_TARGET_ABI "x86_64-apple-darwin")
    endif()
    set(XRAY_RUNTIME_OBJECT_FORMAT "macho")
    set(XRAY_RUNTIME_PROVIDERS_JSON "\\\"apple-clang\\\",\\\"llvm-clang\\\",\\\"zig\\\"")
    set(XRAY_RUNTIME_SYSTEM_LIBRARIES_JSON "\\\"m\\\",\\\"pthread\\\"")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(XRAY_RELEASE_TARGET "linux-${_XRAY_RELEASE_ARCH}")
    if(_XRAY_RELEASE_ARCH STREQUAL "arm64")
        set(XRAY_HOST_TARGET_ABI "aarch64-linux-gnu")
    else()
        set(XRAY_HOST_TARGET_ABI "x86_64-linux-gnu")
    endif()
    set(XRAY_RUNTIME_OBJECT_FORMAT "elf")
    set(XRAY_RUNTIME_PROVIDERS_JSON "\\\"llvm-clang\\\",\\\"gcc\\\",\\\"zig\\\"")
    set(XRAY_RUNTIME_SYSTEM_LIBRARIES_JSON "\\\"m\\\",\\\"pthread\\\"")
elseif(WIN32)
    set(XRAY_RELEASE_TARGET "windows-${_XRAY_RELEASE_ARCH}")
    if(_XRAY_RELEASE_ARCH STREQUAL "arm64")
        set(XRAY_HOST_TARGET_ABI "aarch64-windows-msvc")
    else()
        set(XRAY_HOST_TARGET_ABI "x86_64-windows-msvc")
    endif()
    set(XRAY_RUNTIME_OBJECT_FORMAT "coff")
    # Both cl.exe and Zig's Clang frontend can consume the installed MSVC-ABI
    # COFF archives. Zig is the managed fallback for generated C that uses
    # GNU/Clang expression extensions unavailable in cl.exe.
    set(XRAY_RUNTIME_PROVIDERS_JSON "\\\"msvc\\\",\\\"zig\\\"")
    set(XRAY_RUNTIME_SYSTEM_LIBRARIES_JSON
        "\\\"ws2_32\\\",\\\"api-ms-win-core-synch-l1-2-0\\\"")
else()
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" _XRAY_RELEASE_OS)
    set(XRAY_RELEASE_TARGET "${_XRAY_RELEASE_OS}-${_XRAY_RELEASE_ARCH}")
endif()

# Python is a BUILD dependency, not only a test one: the Xi opcode tables, the
# embedded stdlib metadata and bytecode are generated while the
# project builds. The floor is asserted here, at configure time, so an
# unsupported interpreter is named with its version -- rather than surfacing
# later as a ModuleNotFoundError from inside a generator, which reads like a
# broken checkout.
set(XRAY_PYTHON_MIN_VERSION "3.11" CACHE STRING
    "Minimum Python version required to configure and build Xray")

function(_xray_probe_python exe out_version out_result)
    execute_process(
        COMMAND ${exe} -c "import sys; print('%d.%d' % sys.version_info[:2])"
        OUTPUT_VARIABLE _version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _result
        ERROR_QUIET)
    set(${out_version} "${_version}" PARENT_SCOPE)
    set(${out_result} "${_result}" PARENT_SCOPE)
endfunction()

if(XRAY_PYTHON)
    # An explicit choice is honoured or rejected, never silently replaced.
    _xray_probe_python("${XRAY_PYTHON}" _xray_python_version _xray_python_probe)
    if(NOT _xray_python_probe EQUAL 0)
        message(FATAL_ERROR
            "XRAY_PYTHON=${XRAY_PYTHON} is not a usable Python interpreter.")
    endif()
    if(_xray_python_version VERSION_LESS XRAY_PYTHON_MIN_VERSION)
        message(FATAL_ERROR
            "XRAY_PYTHON=${XRAY_PYTHON} is Python ${_xray_python_version}, "
            "but Xray requires ${XRAY_PYTHON_MIN_VERSION} or newer.")
    endif()
else()
    # Versioned names first, so a host whose bare `python3` is older still
    # builds when a qualifying interpreter is installed beside it.
    set(_xray_python_candidates
        python3.14 python3.13 python3.12 python3.11 python3 python)
    set(_xray_python_seen "")
    foreach(_xray_candidate IN LISTS _xray_python_candidates)
        find_program(_xray_python_exe NAMES ${_xray_candidate})
        if(_xray_python_exe)
            _xray_probe_python("${_xray_python_exe}" _xray_candidate_version
                               _xray_candidate_probe)
            if(_xray_candidate_probe EQUAL 0)
                string(APPEND _xray_python_seen
                       "  ${_xray_python_exe} (Python ${_xray_candidate_version})\n")
                if(NOT _xray_candidate_version VERSION_LESS XRAY_PYTHON_MIN_VERSION)
                    set(XRAY_PYTHON "${_xray_python_exe}" CACHE FILEPATH
                        "Python interpreter for build-time generators and gates")
                    set(_xray_python_version "${_xray_candidate_version}")
                    unset(_xray_python_exe CACHE)
                    break()
                endif()
            endif()
            unset(_xray_python_exe CACHE)
        endif()
    endforeach()

    if(NOT XRAY_PYTHON)
        if(_xray_python_seen)
            set(_xray_python_detail "Interpreters found:\n${_xray_python_seen}")
        else()
            set(_xray_python_detail "No Python interpreter was found on PATH.\n")
        endif()
        message(FATAL_ERROR
            "Xray requires Python ${XRAY_PYTHON_MIN_VERSION} or newer to build.\n"
            "Python runs the build-time generators for the Xi opcode tables, the "
            "embedded stdlib metadata.\n"
            "${_xray_python_detail}"
            "Install a newer Python, or point CMake at one:\n"
            "  cmake -DXRAY_PYTHON=/path/to/python3 ...")
    endif()
endif()
message(STATUS "Python: ${XRAY_PYTHON} (${_xray_python_version})")

# Each build tree owns its version header: trees that share one source
# checkout configure at the same time, and configuring leaves the checkout clean.
configure_file(
    "${CMAKE_SOURCE_DIR}/include/xray_version.h.in"
    "${CMAKE_BINARY_DIR}/include/xray_version.h"
    @ONLY
    NEWLINE_STYLE LF
)
include_directories("${CMAKE_BINARY_DIR}/include")

# ============================================================================
# Semantic Owner Generation (Python xisagen: .def → generated header)
# ============================================================================
# The checked-in header is regenerated when its definitions change, and is
# rewritten only when its bytes differ.

set(XISAGEN ${CMAKE_SOURCE_DIR}/tools/xisagen/xisagen.py)
set(CORESPECGEN ${CMAKE_SOURCE_DIR}/tools/corespecgen/corespecgen.py)
set(TARGETQUERYGEN ${CMAKE_SOURCE_DIR}/tools/targetquerygen/targetquerygen.py)
set(STDLIBGEN ${CMAKE_SOURCE_DIR}/tools/stdlibgen/stdlibgen.py)
set(GEN_STDLIB_TYPES ${CMAKE_SOURCE_DIR}/scripts/gen_stdlib_types.py)
file(GLOB XRAY_STDLIB_DEF_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/stdlib/defs/*.def")
file(GLOB_RECURSE XRAY_STDLIB_METADATA_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/stdlib/*/*.xr")
add_custom_command(OUTPUT ${CMAKE_SOURCE_DIR}/src/shared/xr_semantic_owner_ids_gen.h
    COMMAND ${XRAY_PYTHON} ${XISAGEN} semantic-ops
        ${CMAKE_SOURCE_DIR}/xisa/xi/ops.def ${CMAKE_SOURCE_DIR}
    DEPENDS ${XISAGEN} ${CMAKE_SOURCE_DIR}/xisa/xi/ops.def
    COMMENT "Projecting shared semantic owner identifiers")
add_custom_target(gen-semantic-owners DEPENDS ${CMAKE_SOURCE_DIR}/src/shared/xr_semantic_owner_ids_gen.h)
set(XRAY_GEN_STDLIB_METADATA_DEPS
    ${CMAKE_SOURCE_DIR}/src/app/lsp/xlsp_stdlib_generated.inc.c)
add_custom_command(OUTPUT ${XRAY_GEN_STDLIB_METADATA_DEPS}
    COMMAND ${XRAY_PYTHON} ${GEN_STDLIB_TYPES}
    DEPENDS ${STDLIBGEN} ${GEN_STDLIB_TYPES}
        ${XRAY_STDLIB_DEF_FILES} ${XRAY_STDLIB_METADATA_SOURCES}
    COMMENT "Projecting current standard-library tooling metadata")
add_custom_target(gen-stdlib-metadata DEPENDS ${XRAY_GEN_STDLIB_METADATA_DEPS})
add_custom_command(
    OUTPUT ${CMAKE_SOURCE_DIR}/src/shared/xprelude_source.inc.c
           ${CMAKE_SOURCE_DIR}/src/shared/xnative_registry.inc.c
           ${CMAKE_SOURCE_DIR}/src/shared/xnative_operations_gen.h
           ${CMAKE_SOURCE_DIR}/include/xray_native_entries.h
           ${CMAKE_SOURCE_DIR}/src/vm/register/xrbc_native_entries.inc.c
    COMMAND ${XRAY_PYTHON} ${CMAKE_SOURCE_DIR}/scripts/gen_native_declarations.py
            --root ${CMAKE_SOURCE_DIR}
    DEPENDS ${CMAKE_SOURCE_DIR}/scripts/gen_native_declarations.py
            ${XRAY_STDLIB_DEF_FILES} ${XRAY_STDLIB_METADATA_SOURCES}
            ${CMAKE_SOURCE_DIR}/tools/stdlibgen/stdlibgen.py
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/builtin_symbols.def
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/test_failure.xr
            ${CMAKE_SOURCE_DIR}/src/xir/xcore_declarations.xr
            ${CMAKE_SOURCE_DIR}/stdlib/json/types.xr
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/context_key.xr
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/functions.xr
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/range.xr
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/stringable.xr
            ${CMAKE_SOURCE_DIR}/stdlib/prelude/task_failures.xr
            ${CMAKE_SOURCE_DIR}/src/shared/xr_target_query_registry_gen.h
    COMMENT "projecting governed native value declarations"
)

add_custom_target(gen-native-type-defs DEPENDS
    ${CMAKE_SOURCE_DIR}/src/shared/xprelude_source.inc.c
    ${CMAKE_SOURCE_DIR}/src/shared/xnative_registry.inc.c
    ${CMAKE_SOURCE_DIR}/src/shared/xnative_operations_gen.h
    ${CMAKE_SOURCE_DIR}/include/xray_native_entries.h
    ${CMAKE_SOURCE_DIR}/src/vm/register/xrbc_native_entries.inc.c)
# CoreSpec is the target-neutral semantic registry introduced by Task 295.
# Checked-in projections make reviews explicit; this build edge only verifies
# that the registry, KAT oracle and C metadata are an exact deterministic set.
set(XRAY_CORE_SPEC_CHECK_STAMP
    "${CMAKE_CURRENT_BINARY_DIR}/generated/checks/core-spec.check.stamp")
add_custom_command(
    OUTPUT ${XRAY_CORE_SPEC_CHECK_STAMP}
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_CURRENT_BINARY_DIR}/generated/checks"
    COMMAND ${XRAY_PYTHON} ${CORESPECGEN}
            --root ${CMAKE_SOURCE_DIR}
            --check
    COMMAND ${CMAKE_COMMAND} -E touch ${XRAY_CORE_SPEC_CHECK_STAMP}
    DEPENDS ${CORESPECGEN}
            ${CMAKE_SOURCE_DIR}/xisa/core/schema.json
            ${CMAKE_SOURCE_DIR}/xisa/core/registry.json
            ${CMAKE_SOURCE_DIR}/xisa/core/kats.json
            ${CMAKE_SOURCE_DIR}/src/core/xr_core_spec_gen.h
            ${CMAKE_SOURCE_DIR}/src/core/xr_core_spec_gen.c
    COMMENT "corespecgen: verifying canonical CoreSpec projections"
    VERBATIM
)
add_custom_target(gen-core-spec DEPENDS ${XRAY_CORE_SPEC_CHECK_STAMP})

# Compiler-facing TargetOs/TargetArch/TargetAbi/TargetEndian declarations and
# the lightweight runtime ABI values are two projections of one registry.
# This read-only edge rejects either stale projection before compilation.
set(XRAY_TARGET_QUERY_CHECK_STAMP
    "${CMAKE_CURRENT_BINARY_DIR}/generated/checks/target-query.check.stamp")
add_custom_command(
    OUTPUT ${XRAY_TARGET_QUERY_CHECK_STAMP}
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_CURRENT_BINARY_DIR}/generated/checks"
    COMMAND ${XRAY_PYTHON} ${TARGETQUERYGEN}
            --root ${CMAKE_SOURCE_DIR}
    COMMAND ${CMAKE_COMMAND} -E touch ${XRAY_TARGET_QUERY_CHECK_STAMP}
    DEPENDS ${TARGETQUERYGEN}
            ${CMAKE_SOURCE_DIR}/xisa/target/query-enums.json
            ${CMAKE_SOURCE_DIR}/src/shared/xr_target_query_values_gen.h
            ${CMAKE_SOURCE_DIR}/src/shared/xr_target_query_registry_gen.h
    COMMENT "targetquerygen: verifying target enum value and compiler projections"
    VERBATIM
)
add_custom_target(gen-target-query-registry DEPENDS ${XRAY_TARGET_QUERY_CHECK_STAMP})

# Linux: expose POSIX/GNU extensions (CLOCK_MONOTONIC, CPU_SET, pthread_setaffinity_np, etc.)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_compile_definitions(_GNU_SOURCE)
endif()

# ============================================================================
# Compiler Options
# ============================================================================

# C Standard
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# C++ Standard (for LLVM backend)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Default build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(XRAY_BUILD_PROFILE "${CMAKE_BUILD_TYPE}")
if(NOT XRAY_BUILD_PROFILE)
    set(XRAY_BUILD_PROFILE "MultiConfig")
endif()
xray_render_build_identity("${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")

# macOS Universal Binary support (Intel + Apple Silicon)
if(APPLE)
    option(XR_UNIVERSAL_BINARY "Build Universal Binary (x86_64 + arm64)" OFF)
    if(XR_UNIVERSAL_BINARY)
        set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64")
        message(STATUS "Building Universal Binary: x86_64 + arm64")
    endif()
endif()

# Compiler options.  clang-cl reports compiler id "Clang" while using the
# MSVC command-line frontend.  Keep that frontend out of the GNU-style flag
# branch: otherwise private /WX targets turn every ignored `-f...` option into
# a hard error on the first clean rebuild.
set(XRAY_C_MSVC_FRONTEND OFF)
if(MSVC OR (CMAKE_C_COMPILER_ID STREQUAL "Clang"
        AND CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"))
    set(XRAY_C_MSVC_FRONTEND ON)
endif()

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang" AND NOT XRAY_C_MSVC_FRONTEND)
    add_compile_options(-Wall -Wextra)

    # Disable floating-point contraction (FMA fusion). The interpreter rounds
    # every arithmetic op independently, so a*b+c must not fuse into a single
    # rounding here either, or the same .xr would observably diverge between
    # the VM and an AOT binary built by the host compiler.
    add_compile_options(-ffp-contract=off)

    # Optimization + debug info, per build type.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_compile_options(-O0 -g3)
    elseif(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        # The explicit "optimized, with symbols" build — keep -g here.
        add_compile_options(-O2 -g)
    else()
        # Release / MinSizeRel: optimize, no -g. Debug info on every object slows
        # both compile and link, bloats libxray_core.a to ~35MB (which is what
        # makes the per-test static link expensive), and cuts ccache's hit rate.
        # To debug a release-only crash, rebuild with the RelWithDebInfo preset
        # rather than paying -g on every ordinary build.
        add_compile_options(-O2)
    endif()

    # Enable linker dead-code elimination (for xray build output size).
    # Compile: split each function/data item into its own section.
    # Link: discard sections that are never referenced.
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_compile_options(-ffunction-sections -fdata-sections)
        if(APPLE)
            add_link_options(-Wl,-dead_strip)
        else()
            add_link_options(-Wl,--gc-sections)
        endif()
    endif()

elseif(XRAY_C_MSVC_FRONTEND)
    if(ENABLE_ASAN AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
        # clang-cl's Windows ASan runtime interposes the dynamic release CRT.
        # Keep this a build invariant instead of allowing a Debug generator to
        # silently select the incompatible static debug runtime.
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    elseif(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    # MSVC needs explicit opt-in for C11 atomics. /std:c11 sets the
    # language version; /experimental:c11atomics turns on the
    # _Atomic keyword path (still flagged "experimental" in VS 2022
    # but the implementation is stable and required by the
    # runtime's lock-free queues / GC marker / IC counters).
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        add_compile_options(/std:c11 /experimental:c11atomics)
    else()
        # Preserve the no-contraction semantic contract under clang-cl while
        # using its native pass-through spelling instead of ignored GNU flags.
        add_compile_options($<$<COMPILE_LANGUAGE:C>:/clang:-ffp-contract=off>)
        if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
            add_compile_options(/Gy /Gw)
            add_link_options(/OPT:REF)
        endif()
    endif()
    # Silence the wall of CRT "deprecated" warnings on strerror,
    # strncpy and friends. These are POSIX functions whose Windows
    # _s replacements have a different signature; our portable code
    # uses the plain forms deliberately.
    # WIN32_LEAN_AND_MEAN: keep <windows.h> from pulling in the
    # legacy <winsock.h>, which collides with <winsock2.h>'s
    # struct definitions whenever the latter is included second.
    add_compile_definitions(
        _CRT_SECURE_NO_WARNINGS
        _CRT_NONSTDC_NO_WARNINGS
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    # UTF-8 source / execution charset so string literals and the
    # console match what every other platform uses.
    add_compile_options(/utf-8)
endif()

# Clang's GNU-style Windows frontend consumes the same UCRT headers as the
# MSVC frontend. The portable sources intentionally use the standard/POSIX
# spellings, so sanitizer builds must suppress the UCRT replacement warnings
# before promoting diagnostics to errors.
if(WIN32 AND NOT XRAY_C_MSVC_FRONTEND)
    add_compile_definitions(
        _CRT_SECURE_NO_WARNINGS
        _CRT_NONSTDC_NO_WARNINGS
    )
endif()

# ============================================================================
# Project Configuration Options
# ============================================================================

option(BUILD_TESTS "Build unit tests" ON)
option(ENABLE_ASAN "Enable AddressSanitizer memory detection" OFF)
option(XR_XIR_PARANOID "Revalidate immutable compiler artifacts in sanitizer builds" ${ENABLE_ASAN})
if(XR_XIR_PARANOID)
    add_compile_definitions(XR_XIR_PARANOID=1)
endif()

option(XR_SCHEDULER_TRACE "Build diagnostic scheduler timing for native benchmarks" OFF)
if(XR_SCHEDULER_TRACE)
    add_compile_definitions(XR_SCHEDULER_TRACE=1)
endif()
option(XR_APPKIT_BENCHMARK "Build the hosted AppKit latency fixture" OFF)
if(XR_APPKIT_BENCHMARK)
    if(NOT APPLE OR NOT XR_SCHEDULER_TRACE)
        message(FATAL_ERROR "XR_APPKIT_BENCHMARK requires macOS and XR_SCHEDULER_TRACE=ON")
    endif()
    enable_language(OBJC)
endif()
include(cmake/XrayWindowsAsanRuntime.cmake)
xray_discover_windows_asan_runtime(XRAY_WINDOWS_ASAN_RUNTIME_DIR)
set(_xray_windows_asan_output_dirs "${CMAKE_BINARY_DIR}")
if(BUILD_TESTS)
    list(APPEND _xray_windows_asan_output_dirs
        "${CMAKE_BINARY_DIR}/tests/unit")
endif()
xray_stage_windows_asan_runtime(${_xray_windows_asan_output_dirs})
option(ENABLE_TLS "Enable HTTPS/TLS support (requires OpenSSL)" ON)
option(XR_USE_MIMALLOC "Use mimalloc high-performance allocator" OFF)

# Modular build options
option(XR_BUILD_MCP "Build MCP server for AI assistants" ON)
option(XRAY_BUNDLE_ZIG "Install a Zig executable with Xray for AOT cross targets" OFF)
set(XRAY_BUNDLED_ZIG "" CACHE FILEPATH "Zig executable to install when XRAY_BUNDLE_ZIG=ON")
option(XRAY_SOURCE_TREE_STDLIB
    "Let an uninstalled build fall back to this checkout's stdlib; release packages turn it OFF" ON)

# Stdlib modular options (for security control / binary size)
option(XR_STDLIB_FULL       "Full stdlib (ignores group options below)" ON)
option(XR_STDLIB_FILESYSTEM "Filesystem modules (io, os)" ON)
option(XR_STDLIB_NET        "Network modules (net, http, http2, cluster)" ON)
option(XR_STDLIB_DATA       "Data format modules (csv, toml, yaml, xml)" ON)
option(XR_STDLIB_COMPRESS  "Compression standard-library module" ON)
option(XR_STDLIB_WS        "WebSocket standard-library module" ON)

# AddressSanitizer configuration
if(ENABLE_ASAN)
    message(STATUS "AddressSanitizer enabled")
    add_compile_definitions(XR_BUILD_ASAN=1)
    if(MSVC)
        # MSVC's ASan instrumentation is a compiler option.  The object files
        # carry the runtime directives consumed by link.exe; /INCREMENTAL:NO
        # is required by the Windows ASan runtime and /Oy- preserves frames.
        add_compile_options(/fsanitize=address /Oy-)
        add_link_options(/INCREMENTAL:NO)
        # A generated-C fallback may be compiled by Zig while consuming the
        # MSVC-instrumented build-tree archives.  Zig does not auto-link the
        # Visual C++ ASan import library or its dynamic-runtime thunk, so make
        # those exact developer-toolchain artifacts available to the verified
        # probe and AOT link plan.  Release payloads never define these paths.
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
            set(_XRAY_MSVC_ASAN_LIB_DIR "${XRAY_WINDOWS_ASAN_RUNTIME_DIR}")
        else()
            get_filename_component(_XRAY_MSVC_BIN_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
            get_filename_component(_XRAY_MSVC_HOST_DIR "${_XRAY_MSVC_BIN_DIR}" DIRECTORY)
            get_filename_component(_XRAY_MSVC_BIN_ROOT "${_XRAY_MSVC_HOST_DIR}" DIRECTORY)
            get_filename_component(_XRAY_MSVC_TOOL_ROOT "${_XRAY_MSVC_BIN_ROOT}" DIRECTORY)
            set(_XRAY_MSVC_ASAN_LIB_DIR "${_XRAY_MSVC_TOOL_ROOT}/lib/x64")
        endif()
        set(_XRAY_MSVC_ASAN_IMPORT
            "${_XRAY_MSVC_ASAN_LIB_DIR}/clang_rt.asan_dynamic-x86_64.lib")
        set(_XRAY_MSVC_ASAN_THUNK
            "${_XRAY_MSVC_ASAN_LIB_DIR}/clang_rt.asan_dynamic_runtime_thunk-x86_64.lib")
        if(NOT EXISTS "${_XRAY_MSVC_ASAN_IMPORT}" OR NOT EXISTS "${_XRAY_MSVC_ASAN_THUNK}")
            message(FATAL_ERROR "MSVC x64 ASan runtime libraries are missing")
        endif()
        add_compile_definitions(
            XRT_BUILD_ASAN_WINDOWS_IMPORT="${_XRAY_MSVC_ASAN_IMPORT}"
            XRT_BUILD_ASAN_WINDOWS_THUNK="${_XRAY_MSVC_ASAN_THUNK}"
        )
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
            # CMake invokes lld-link directly for clang-cl's MSVC frontend, so
            # the compiler driver cannot inject its ASan runtime link plan.
            # Mirror clang-cl's own plan exactly for every executable created
            # below this directory: dynamic runtime plus whole-archive thunk.
            add_link_options(
                "${_XRAY_MSVC_ASAN_IMPORT}"
                "/INCLUDE:__asan_seh_interceptor"
                "/WHOLEARCHIVE:${_XRAY_MSVC_ASAN_THUNK}"
            )
            get_filename_component(_XRAY_ASAN_LINKER_NAME "${CMAKE_LINKER}" NAME)
            string(TOLOWER "${_XRAY_ASAN_LINKER_NAME}" _XRAY_ASAN_LINKER_NAME)
            if(_XRAY_ASAN_LINKER_NAME MATCHES "^lld-link(\\.exe)?$")
                # Tail merging can place a literal inside another ASan global's
                # redzone. Preserve each instrumented object's storage extent.
                add_link_options("/OPT:NOLLDTAILMERGE")
            endif()
        endif()
        # MSVC AddressSanitizer is incompatible with /RTC and incremental
        # linking. CMake's Debug defaults enable both, so remove only those
        # incompatible defaults and retain debuginfo plus frame pointers.
        foreach(_xray_flag_var
                CMAKE_C_FLAGS_DEBUG CMAKE_CXX_FLAGS_DEBUG
                CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_RELWITHDEBINFO)
            string(REPLACE "/RTC1" "" ${_xray_flag_var} "${${_xray_flag_var}}")
            string(REPLACE "/RTCsu" "" ${_xray_flag_var} "${${_xray_flag_var}}")
            string(REPLACE "/ZI" "/Zi" ${_xray_flag_var} "${${_xray_flag_var}}")
        endforeach()
        add_compile_options(/fsanitize=address /Oy-)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

# UndefinedBehaviorSanitizer configuration
option(ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
if(ENABLE_UBSAN)
    message(STATUS "UndefinedBehaviorSanitizer enabled")
    add_compile_definitions(XR_BUILD_UBSAN=1)
    # Core UBSan checks for undefined behavior
    # Note: We only use -fsanitize=undefined (excludes unsigned-integer-overflow)
    # which catches real undefined behavior like:
    # - Signed integer overflow
    # - Null pointer dereference
    # - Out-of-bounds array access
    # - Use after scope, etc.
    if(XRAY_C_MSVC_FRONTEND)
        add_compile_options(
            /clang:-fsanitize=undefined
            /clang:-fno-sanitize=function
            /Oy-
        )
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_HOST_WIN32 AND NOT ENABLE_ASAN)
            # clang-cl's dynamic ASan runtime already owns sanitizer-common and
            # the undefined-behavior handlers. Linking standalone UBSan into a
            # combined ASan+UBSan executable duplicates that runtime and makes
            # lld-link reject conflicting alternatename directives.
            set(_XRAY_WINDOWS_UBSAN_RUNTIME
                "${XRAY_WINDOWS_ASAN_RUNTIME_DIR}/clang_rt.ubsan_standalone-x86_64.lib")
            if(NOT EXISTS "${_XRAY_WINDOWS_UBSAN_RUNTIME}")
                message(FATAL_ERROR "Clang x64 UBSan runtime library is missing")
            endif()
            link_libraries("${_XRAY_WINDOWS_UBSAN_RUNTIME}")
            add_compile_definitions(
                XRT_BUILD_UBSAN_WINDOWS_RUNTIME="${_XRAY_WINDOWS_UBSAN_RUNTIME}")
        endif()
    else()
        add_compile_options(
            -fsanitize=undefined
            -fno-sanitize=function
            -fno-omit-frame-pointer
        )
        add_link_options(-fsanitize=undefined -fno-sanitize=function)
    endif()
endif()

# ThreadSanitizer configuration
option(ENABLE_TSAN "Enable ThreadSanitizer data race detection" OFF)
if(ENABLE_TSAN)
    message(STATUS "ThreadSanitizer enabled")
    add_compile_definitions(XR_BUILD_TSAN=1)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

# MemorySanitizer configuration (Clang only, Linux only)
# Detects reads of uninitialized memory across heap / stack / register.
# Required by Clang; GCC has no MSan. Best effort on macOS.
option(ENABLE_MSAN "Enable MemorySanitizer (Clang only)" OFF)
if(ENABLE_MSAN)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ENABLE_MSAN requires Clang (current: ${CMAKE_C_COMPILER_ID})")
    endif()
    message(STATUS "MemorySanitizer enabled (track-origins=2)")
    add_compile_definitions(XR_BUILD_MSAN=1)
    add_compile_options(
        -fsanitize=memory
        -fsanitize-memory-track-origins=2
        -fno-omit-frame-pointer
        -fno-optimize-sibling-calls
    )
    add_link_options(-fsanitize=memory)
endif()

# Code Coverage configuration (gcov/lcov)
option(ENABLE_COVERAGE "Enable code coverage reporting" OFF)
if(ENABLE_COVERAGE)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        message(STATUS "Code coverage enabled")
        add_compile_options(--coverage -fprofile-arcs -ftest-coverage)
        add_link_options(--coverage)
    else()
        message(WARNING "Code coverage requires GCC or Clang")
    endif()
endif()

# libFuzzer searches by the coverage that it sees, and ASan only checks the code that
# it instruments, so a fuzz build instruments every target. "fuzzer-no-link" adds the
# counters without a main function, which each target of tests/fuzz links itself. This
# stands before the first target, since the options apply to later ones only.
option(ENABLE_FUZZING "Build the fuzz targets (requires Clang)" OFF)
if(ENABLE_FUZZING)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ENABLE_FUZZING requires Clang")
    endif()
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer -g -O1)
    add_link_options(-fsanitize=fuzzer-no-link,address,undefined)
endif()

# Combined Sanitizer mode (ASan + UBSan, useful for thorough testing)
option(ENABLE_SANITIZERS "Enable both ASan and UBSan" OFF)
if(ENABLE_SANITIZERS)
    message(STATUS "Combined Sanitizers enabled (ASan + UBSan)")
    add_compile_definitions(XR_BUILD_ASAN=1 XR_BUILD_UBSAN=1)
    add_compile_options(
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
        -fno-sanitize-recover=all
    )
    add_link_options(-fsanitize=address,undefined)
endif()

# Sanitizer builds (ASan/UBSan/TSan/MSan) run tests 5-9x slower, so every CTest
# timeout is scaled there to avoid spurious sanitizer-only timeouts; tests
# register the ordinary limit and xray_scale_test_timeouts applies the scale at
# the end of configuration. Non-sanitizer builds keep the tight timeouts as a
# real perf guard.
if(ENABLE_SANITIZERS OR ENABLE_ASAN OR ENABLE_UBSAN OR ENABLE_TSAN OR ENABLE_MSAN)
    set(XR_TEST_TIMEOUT_SCALE 8)
else()
    set(XR_TEST_TIMEOUT_SCALE 1)
endif()

# Target architecture detection.
# When cross-compiling on macOS (CMAKE_OSX_ARCHITECTURES), use that instead of
# CMAKE_SYSTEM_PROCESSOR which always reports the host CPU.
if(CMAKE_OSX_ARCHITECTURES)
    set(XR_TARGET_ARCH "${CMAKE_OSX_ARCHITECTURES}")
else()
    set(XR_TARGET_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
endif()

# macOS and Linux link native executables on x86_64 and arm64. The runtime SDK
# bundle records the architecture under this name; other hosts emit C only.
set(XR_XIR_POSIX_SDK_ARCHITECTURE "")
if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(XR_TARGET_ARCH MATCHES "^(x86_64|amd64|AMD64)$")
        set(XR_XIR_POSIX_SDK_ARCHITECTURE x86_64)
    elseif(XR_TARGET_ARCH MATCHES "^(arm64|aarch64|ARM64)$")
        set(XR_XIR_POSIX_SDK_ARCHITECTURE arm64)
    endif()
endif()

# mimalloc high-performance allocator configuration
if(XR_USE_MIMALLOC)
    find_package(mimalloc QUIET)
    if(mimalloc_FOUND)
        add_compile_definitions(XR_USE_MIMALLOC=1)
        # Ensure include/link paths are available globally
        get_target_property(MIMALLOC_INC mimalloc INTERFACE_INCLUDE_DIRECTORIES)
        if(MIMALLOC_INC)
            include_directories(${MIMALLOC_INC})
        endif()
        link_libraries(mimalloc)
        message(STATUS "mimalloc enabled (system install)")
    else()
        # Try using pkg-config
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(MIMALLOC mimalloc)
            if(MIMALLOC_FOUND)
                add_compile_definitions(XR_USE_MIMALLOC=1)
                message(STATUS "mimalloc enabled (pkg-config)")
            else()
                message(WARNING "mimalloc not found, using system malloc")
            endif()
        else()
            message(WARNING "mimalloc not found, using system malloc")
        endif()
    endif()
endif()

# ============================================================================
# Common Include Directories
# ============================================================================

set(XRAY_COMMON_INCLUDES
    # The public headers are reachable by bare name everywhere in the tree, the
    # way the installed SDK reaches them through <prefix>/include/xray. A header
    # that walks out of src/ to find them instead resolves only in a source
    # checkout and breaks once it is installed under lib/xray/sdk/src/.
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/base
    ${CMAKE_CURRENT_SOURCE_DIR}/src/os
    ${CMAKE_CURRENT_SOURCE_DIR}/src/frontend
    ${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/lexer
    ${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/parser
    ${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/format
    ${CMAKE_CURRENT_SOURCE_DIR}/src/toolchain
    ${CMAKE_CURRENT_SOURCE_DIR}/src/module
    ${CMAKE_CURRENT_SOURCE_DIR}/src/api
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/cli
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/toolchain
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/lsp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/mcp
)

file(GLOB XRAY_STDLIB_SCRIPT_SOURCES CONFIGURE_DEPENDS "stdlib/*/*.xr")
# Namespace entries own public descriptors and native factories. Selected
# dependency sources are embedded separately by exact logical path.
foreach(XRAY_STDLIB_CANDIDATE IN LISTS XRAY_STDLIB_SCRIPT_SOURCES)
    get_filename_component(XRAY_STDLIB_CANDIDATE_DIR "${XRAY_STDLIB_CANDIDATE}" DIRECTORY)
    get_filename_component(XRAY_STDLIB_CANDIDATE_NAMESPACE "${XRAY_STDLIB_CANDIDATE_DIR}" NAME)
    get_filename_component(XRAY_STDLIB_CANDIDATE_NAME "${XRAY_STDLIB_CANDIDATE}" NAME_WE)
    if(NOT XRAY_STDLIB_CANDIDATE_NAME STREQUAL XRAY_STDLIB_CANDIDATE_NAMESPACE)
        list(REMOVE_ITEM XRAY_STDLIB_SCRIPT_SOURCES "${XRAY_STDLIB_CANDIDATE}")
    endif()
endforeach()
# Native type declarations are compiler inputs, not loadable source modules.
list(FILTER XRAY_STDLIB_SCRIPT_SOURCES EXCLUDE REGEX "stdlib/types/[^/]+\\.xr$")
if(NOT XR_STDLIB_FULL)
    # The generated embedded-source table is the binary's source-module
    # descriptor set. Keep it aligned with the same feature gates that select
    # native factories and private-leaf binders; a source file that merely
    # exists in the repository must not make a disabled module loadable.
    if(NOT XR_STDLIB_FILESYSTEM)
        list(FILTER XRAY_STDLIB_SCRIPT_SOURCES EXCLUDE REGEX
            "stdlib/(io|os)/[^/]+\\.xr$")
    endif()
    if(NOT XR_STDLIB_NET)
        list(FILTER XRAY_STDLIB_SCRIPT_SOURCES EXCLUDE REGEX
            "stdlib/(net|http|http2|cluster)/[^/]+\\.xr$")
    endif()
    if(NOT XR_STDLIB_DATA)
        list(FILTER XRAY_STDLIB_SCRIPT_SOURCES EXCLUDE REGEX
            "stdlib/(csv|toml|yaml|xml)/[^/]+\\.xr$")
    endif()
    if(NOT XR_STDLIB_WS)
        list(FILTER XRAY_STDLIB_SCRIPT_SOURCES EXCLUDE REGEX
            "stdlib/ws/[^/]+\\.xr$")
    endif()
endif()
set(XRAY_STDLIB_EMBEDDED_DEPENDENCIES)
if("${CMAKE_CURRENT_SOURCE_DIR}/stdlib/cluster/cluster.xr" IN_LIST XRAY_STDLIB_SCRIPT_SOURCES)
    list(APPEND XRAY_STDLIB_EMBEDDED_DEPENDENCIES
        "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/cluster/_task_watch.xr")
endif()
list(APPEND XRAY_STDLIB_EMBEDDED_DEPENDENCIES
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/array.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/array_order.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/array_search.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/array_text.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/bool.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/equality.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/f64.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/functions.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/i64.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/map.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/map_search.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/order.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/regex.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/set.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/string.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/string_case.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/string_regex.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/string_replace.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/string_shape.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/string_trim.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/text.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/unequal.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/prelude/unicode_table.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/io/_error.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/io/_host.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/path/_lexical.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/path/logical.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/path/posix.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/path/windows.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/syntax.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/inspection.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/lexical-string.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/number-decoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/float-decoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/string-decoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/dynamic-document.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/types.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/dynamic-encoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/float-encoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/string-encoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/path-editing.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/merge-rest.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/value.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/typed-encoding.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/token-index.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/decoding-order.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/value-reading.xr"
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/json/text-reading.xr")
set(XRAY_STDLIB_DEPENDENCY_ARGS)
foreach(source IN LISTS XRAY_STDLIB_EMBEDDED_DEPENDENCIES)
    list(APPEND XRAY_STDLIB_DEPENDENCY_ARGS --submodule-source "${source}")
endforeach()
set(XRAY_STDLIB_EMBEDDED_SOURCE_INC
    "${CMAKE_CURRENT_BINARY_DIR}/generated/stdlib_embedded_sources.inc")
set(XRAY_STDLIB_EMBED_GENERATOR
    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_stdlib_embedded.py")
add_custom_command(
    OUTPUT
        ${XRAY_STDLIB_EMBEDDED_SOURCE_INC}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
            ${XRAY_STDLIB_EMBED_GENERATOR}
            --root ${CMAKE_CURRENT_SOURCE_DIR}
            --source-output ${XRAY_STDLIB_EMBEDDED_SOURCE_INC}
            ${XRAY_STDLIB_DEPENDENCY_ARGS}
            ${XRAY_STDLIB_SCRIPT_SOURCES}
    DEPENDS
        ${XRAY_STDLIB_EMBED_GENERATOR}
        ${XRAY_STDLIB_SCRIPT_SOURCES}
        ${XRAY_STDLIB_EMBEDDED_DEPENDENCIES}
    COMMENT "Generating embedded stdlib source table"
    VERBATIM
)
add_custom_target(gen-stdlib-embedded-sources
    DEPENDS ${XRAY_STDLIB_EMBEDDED_SOURCE_INC})

# Expose development-tree paths for cmd_build's C compiler. Multi-config
# generators place static archives under the active configuration directory.
if(CMAKE_CONFIGURATION_TYPES)
    set(XRAY_BUILD_LIB_DIR "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
else()
    set(XRAY_BUILD_LIB_DIR "${CMAKE_CURRENT_BINARY_DIR}")
endif()
add_compile_definitions(
    XRT_SOURCE_INCLUDE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/include"
    XRT_BUILD_LIB_DIR="${XRAY_BUILD_LIB_DIR}"
    XTC_BUILD_HOST_TARGET="${XRAY_HOST_TARGET_ABI}"
    XTC_STATIC_LIBRARY_PREFIX="${CMAKE_STATIC_LIBRARY_PREFIX}"
    XTC_STATIC_LIBRARY_SUFFIX="${CMAKE_STATIC_LIBRARY_SUFFIX}"
)

# ============================================================================
# Build Target - Main Executable (optional LSP and DAP)
# ============================================================================

# Base CLI source files
# The public executable is composed only from consumers of the single
# Source -> Checked -> Lowered pipeline. The Source adapter, path policy and
# graph authority live in xray_source_compile and are linked, not recompiled here.
set(XRAY_CLI_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/src/app/cli)
include("${XRAY_CLI_ROOT}/toolchain_config.cmake")
set(XRAY_CLI_SOURCES
    ${XRAY_CLI_ROOT}/xcli.c
    ${XRAY_CLI_ROOT}/xcli_dispatch.c
    ${XRAY_CLI_ROOT}/xcli_spec.c
    ${XRAY_CLI_ROOT}/xcli_parser.c
    ${XRAY_CLI_ROOT}/xcli_help.c
    ${XRAY_CLI_ROOT}/xcli_diag.c
    ${XRAY_CLI_ROOT}/xcli_output.c
    ${XRAY_CLI_ROOT}/xcli_installation.c
    ${XRAY_CLI_ROOT}/xcli_fs.c
    ${XRAY_CLI_ROOT}/xcmd_repl.c
    ${XRAY_CLI_ROOT}/xcmd_run.c
    ${XRAY_CLI_ROOT}/xcli_vm_package.c
    ${XRAY_CLI_ROOT}/xcmd_build.c
    ${XRAY_CLI_ROOT}/xcmd_deps.c
    ${XRAY_CLI_ROOT}/xcmd_toolchain.c
    ${XRAY_CLI_ROOT}/xcmd_check.c
    ${XRAY_CLI_ROOT}/xcmd_fmt.c
    ${XRAY_CLI_ROOT}/xcmd_test.c
    ${XRAY_CLI_ROOT}/xcmd_self.c
)
if(WIN32)
    list(APPEND XRAY_CLI_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/os/win/thread_win.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/os/win/proc_parent_win.c)
else()
    list(APPEND XRAY_CLI_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/os/unix/thread_unix.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/os/unix/proc_parent_unix.c)
endif()
list(REMOVE_DUPLICATES XRAY_CLI_SOURCES)
set(XRAY_CLI_INCLUDES
    ${XRAY_COMMON_INCLUDES}
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/cli
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app/toolchain
)

add_custom_target(regen-language-docs
    COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_language_docs.py
        --root ${CMAKE_CURRENT_SOURCE_DIR}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    VERBATIM
    COMMENT "Regenerating language specs and MCP knowledge projection files"
)

# Auto-regenerate LANGUAGE_SPEC*.md + docs/knowledge/ at configure time
# from spec/source/ (tracked in-repo). Keeps committed generated files
# in sync with spec source without manual developer intervention.
set(_spec_source "${CMAKE_CURRENT_SOURCE_DIR}/spec/source")
if(IS_DIRECTORY "${_spec_source}/cards")
    file(GLOB_RECURSE _spec_render_inputs CONFIGURE_DEPENDS
        "${_spec_source}/sections/*.md"
        "${_spec_source}/cards/*.json"
        "${_spec_source}/examples/*.json"
        "${_spec_source}/grammar/*.ebnf"
        "${_spec_source}/grammar/*.json"
        "${_spec_source}/lexical/*.json"
        "${_spec_source}/knowledge/*.md")
    # Refresh projections when inputs change in an existing Ninja tree.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${_spec_render_inputs}
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_language_docs.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/spec_sources.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/lexer/xkeywords.def"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shared/xr_exact_scalar_registry.def")
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_language_docs.py
            --root ${CMAKE_CURRENT_SOURCE_DIR}
            --check
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        RESULT_VARIABLE _docs_check_result
        OUTPUT_QUIET ERROR_QUIET
    )
    if(_docs_check_result EQUAL 1)
        message(STATUS "Language docs stale — regenerating")
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
                ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_language_docs.py
                --root ${CMAKE_CURRENT_SOURCE_DIR}
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            RESULT_VARIABLE _docs_regen_result
        )
        if(NOT _docs_regen_result EQUAL 0)
            message(FATAL_ERROR "Language docs regeneration failed (exit ${_docs_regen_result})")
        endif()
    elseif(_docs_check_result EQUAL 0)
        message(STATUS "Language docs: up-to-date")
    else()
        message(FATAL_ERROR "Language docs check failed (exit ${_docs_check_result})")
    endif()
else()
    message(STATUS "Spec source not found — using committed generated files")
endif()

# MCP consumes owned Source/Program/HostCall through one service library.
if(XR_BUILD_MCP)
    include(src/app/mcp/mcp.cmake)
    list(APPEND XRAY_CLI_SOURCES ${XRAY_CLI_ROOT}/xcmd_mcp_server.c)
    list(APPEND XRAY_CLI_INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src/app/mcp)

    add_compile_definitions(XR_HAS_MCP=1)
    set(_xmcp_api_inventory ${CMAKE_CURRENT_BINARY_DIR}/xray_api_inventory.json)
    set(_xmcp_api_inventory_html ${CMAKE_CURRENT_BINARY_DIR}/xray_api_inventory.html)
    add_custom_target(api-inventory
        COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_api_inventory.py
            --root ${CMAKE_CURRENT_SOURCE_DIR}
            --json ${_xmcp_api_inventory}
            --html ${_xmcp_api_inventory_html}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        VERBATIM
        COMMENT "Generating source-derived Xray API inventory JSON and HTML"
    )
    add_custom_target(regen-mcp-knowledge
        COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_language_docs.py
            --root ${CMAKE_CURRENT_SOURCE_DIR}
        COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_api_inventory.py
            --root ${CMAKE_CURRENT_SOURCE_DIR}
            --json ${_xmcp_api_inventory}
            --check-docs
        COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 ${XRAY_PYTHON}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gen_mcp_knowledge.py
            --docs ${CMAKE_CURRENT_SOURCE_DIR}/docs/knowledge
            --spec ${CMAKE_CURRENT_SOURCE_DIR}/LANGUAGE_SPEC_CN.md
            --api-inventory ${_xmcp_api_inventory}
            --out ${CMAKE_CURRENT_SOURCE_DIR}/src/app/mcp/xmcp_knowledge_generated.c
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        VERBATIM
        COMMENT "Regenerating language docs, source API inventory, and MCP knowledge tables"
    )
    message(STATUS "MCP: enabled")
else()
    message(STATUS "MCP: disabled")
endif()

list(APPEND XRAY_CLI_SOURCES ${XRAY_CLI_ROOT}/xcmd_dap.c)
add_executable(xray ${XRAY_CLI_SOURCES})
target_link_libraries(xray PRIVATE xray_cli_toolchain_config)
if(TARGET xray_cli_toolchain_update)
    target_link_libraries(xray PRIVATE xray_cli_toolchain_update)
endif()

# The compiler's recursive IR/AOT passes can exceed the PE/COFF default 1 MiB
# stack on larger programs. Match the usual Unix main-thread allowance so
# native Windows builds do not fail with STATUS_STACK_OVERFLOW.
if(MSVC OR CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
    target_link_options(xray PRIVATE "LINKER:/STACK:8388608")
endif()

# The executable links only the single-pipeline libraries; none of them reach
# the retired analyzer/Xi/Program core.
target_link_libraries(xray PRIVATE xray_source_compile xray_frontend_format
    xray_lir_lower xray_lir_c xray_lir_bytecode xray_native_runtime
    xray_compile_resources xray_toolchain_process xray_xir_publication
    xray_xir_workspace xray_host_toolchain)

if(XR_BUILD_MCP)
    target_link_libraries(xray PRIVATE xray_mcp)
endif()

target_include_directories(xray PRIVATE ${XRAY_CLI_INCLUDES})

if(WIN32 AND CMAKE_VERSION VERSION_GREATER_EQUAL "3.21")
    add_custom_command(TARGET xray POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                -DOUTPUT_DIR=$<TARGET_FILE_DIR:xray>
                -DRUNTIME_DLLS=$<JOIN:$<TARGET_RUNTIME_DLLS:xray>,\;>
                -P ${CMAKE_SOURCE_DIR}/cmake/copy_runtime_dlls.cmake
    )
endif()

# Build configuration summary
set(MODULES_ENABLED "")
if(XR_BUILD_MCP)
    string(APPEND MODULES_ENABLED "MCP ")
endif()
if(MODULES_ENABLED STREQUAL "")
    set(MODULES_ENABLED "core")
endif()
message(STATUS "Main executable: xray (${MODULES_ENABLED})")

# ============================================================================
# Unit Tests
# ============================================================================

add_subdirectory(src/base)
add_subdirectory(src/lir)
if(ENABLE_TLS)
    find_package(OpenSSL 3.0 QUIET COMPONENTS SSL Crypto)
endif()
# The runtime of a product has the network streams with TLS or those without.
set(XRAY_PRODUCT_NET_TLS OFF)
if((APPLE OR MSVC) AND ENABLE_TLS AND OPENSSL_USE_STATIC_LIBS)
    set(XRAY_PRODUCT_NET_TLS ON)
endif()
add_subdirectory(src/runtime/native)
add_subdirectory(src/vm/register)
target_link_libraries(xray PRIVATE xray_compile_resources)
add_subdirectory(src/types)
add_subdirectory(src/xir)
add_subdirectory(src/hir)

# Build-time executable linked only to compiler libraries. Its generated C
# enters this build's artifact with the same compiler and target settings.
# Target-only builds continue to use the regular SDK build without running a
# target executable on the build machine.
set(_XRAY_STDLIB_PRODUCER_RUNNABLE ON)
if(CMAKE_CROSSCOMPILING)
    set(_XRAY_STDLIB_PRODUCER_RUNNABLE OFF)
elseif(WIN32)
    # An architecture-only Windows build can also leave CMAKE_CROSSCOMPILING false.
    _xray_normalize_architecture("${CMAKE_HOST_SYSTEM_PROCESSOR}" _XRAY_BUILD_ARCH)
    set(_XRAY_STDLIB_TARGET_PROCESSOR "${CMAKE_C_COMPILER_ARCHITECTURE_ID}")
    if(CMAKE_C_COMPILER_TARGET)
        string(REGEX MATCH "^[^-]+" _XRAY_STDLIB_TARGET_PROCESSOR "${CMAKE_C_COMPILER_TARGET}")
    endif()
    _xray_normalize_architecture("${_XRAY_STDLIB_TARGET_PROCESSOR}" _XRAY_STDLIB_TARGET_ARCH)
    if(NOT _XRAY_BUILD_ARCH MATCHES "^(arm64|x86_64)$" OR
        NOT _XRAY_STDLIB_TARGET_ARCH STREQUAL _XRAY_BUILD_ARCH)
        set(_XRAY_STDLIB_PRODUCER_RUNNABLE OFF)
    endif()
elseif(APPLE AND CMAKE_OSX_ARCHITECTURES)
    # An architecture-only Darwin cross build does not set CMAKE_CROSSCOMPILING.
    _xray_normalize_architecture("${CMAKE_HOST_SYSTEM_PROCESSOR}" _XRAY_BUILD_ARCH)
    set(_XRAY_STDLIB_PRODUCER_RUNNABLE OFF)
    foreach(processor IN LISTS CMAKE_OSX_ARCHITECTURES)
        _xray_normalize_architecture("${processor}" architecture)
        if(architecture STREQUAL _XRAY_BUILD_ARCH)
            set(_XRAY_STDLIB_PRODUCER_RUNNABLE ON)
            break()
        endif()
    endforeach()
endif()
if(_XRAY_STDLIB_PRODUCER_RUNNABLE)
    add_executable(xray_stdlib_scalar_producer tools/stdlibgen/stdlib_scalar_export.c)
    target_link_libraries(xray_stdlib_scalar_producer PRIVATE xray_lir_lower xray_lir_c)
    target_compile_features(xray_stdlib_scalar_producer PRIVATE c_std_11)
    set_target_properties(xray_stdlib_scalar_producer PROPERTIES C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(xray_stdlib_scalar_producer PRIVATE /W4 /WX /utf-8)
        target_compile_definitions(xray_stdlib_scalar_producer PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_options(xray_stdlib_scalar_producer PRIVATE "LINKER:/STACK:8388608")
    else()
        target_compile_options(xray_stdlib_scalar_producer PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
    if(MINGW)
        target_link_options(xray_stdlib_scalar_producer PRIVATE -municode)
    endif()

    # A changed path inventory invalidates outputs even when a dependency disappears.
    file(GLOB_RECURSE _XRAY_STDLIB_SOURCE_PATHS CONFIGURE_DEPENDS
        RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/stdlib" "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/*.xr")
    list(SORT _XRAY_STDLIB_SOURCE_PATHS)
    list(JOIN _XRAY_STDLIB_SOURCE_PATHS "\n" _XRAY_STDLIB_SOURCE_LIST)
    list(TRANSFORM _XRAY_STDLIB_SOURCE_PATHS PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/"
        OUTPUT_VARIABLE XRAY_STDLIB_SOURCE_DEPENDENCIES)
    set(_XRAY_STDLIB_SOURCE_INVENTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/stdlib_scalar_source_paths.txt")
    file(CONFIGURE OUTPUT "${_XRAY_STDLIB_SOURCE_INVENTORY}"
        CONTENT "${_XRAY_STDLIB_SOURCE_LIST}\n" @ONLY NEWLINE_STYLE UNIX)
    set(XRAY_STDLIB_SCALAR_EXPORT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
    set(XRAY_STDLIB_SCALAR_EXPORT_C "${XRAY_STDLIB_SCALAR_EXPORT_DIR}/stdlib_scalar_math_lerp.c")
    set(_XRAY_STDLIB_SCALAR_EXPORT_SOURCES "${XRAY_STDLIB_SCALAR_EXPORT_C}"
        "${XRAY_STDLIB_SCALAR_EXPORT_DIR}/stdlib_scalar_math_abs.c")

    # A runnable universal producer reports only the architecture it ran on.
    # The scalar C is portable across slices. The Checked interface is target-specific.
    set(_XRAY_STDLIB_ARCH_COUNT 1)
    if(APPLE AND CMAKE_OSX_ARCHITECTURES)
        list(LENGTH CMAKE_OSX_ARCHITECTURES _XRAY_STDLIB_ARCH_COUNT)
    endif()
    if(_XRAY_STDLIB_ARCH_COUNT EQUAL 1)
        set(XRAY_STDLIB_CHECKED_INTERFACE_C "${XRAY_STDLIB_SCALAR_EXPORT_DIR}/stdlib_checked_math_interface.c")
        list(APPEND _XRAY_STDLIB_SCALAR_EXPORT_SOURCES "${XRAY_STDLIB_CHECKED_INTERFACE_C}")
    endif()

    set(_XRAY_STDLIB_PENDING)
    set(_XRAY_STDLIB_PUBLISH)
    foreach(generated IN LISTS _XRAY_STDLIB_SCALAR_EXPORT_SOURCES)
        list(APPEND _XRAY_STDLIB_PENDING "${generated}.pending")
        list(APPEND _XRAY_STDLIB_PUBLISH COMMAND ${CMAKE_COMMAND} -E rename "${generated}.pending" "${generated}")
    endforeach()
    add_custom_command(
        OUTPUT ${_XRAY_STDLIB_SCALAR_EXPORT_SOURCES}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${XRAY_STDLIB_SCALAR_EXPORT_DIR}"
        COMMAND ${CMAKE_COMMAND} -E rm -f ${_XRAY_STDLIB_PENDING}
        COMMAND xray_stdlib_scalar_producer "${CMAKE_CURRENT_SOURCE_DIR}/stdlib" --bundle ${_XRAY_STDLIB_PENDING}
        ${_XRAY_STDLIB_PUBLISH}
        DEPENDS xray_stdlib_scalar_producer "${_XRAY_STDLIB_SOURCE_INVENTORY}" ${XRAY_STDLIB_SOURCE_DEPENDENCIES}
        COMMENT "Compiling the built-in math bundle from one Checked module"
        VERBATIM)
    add_library(xray_stdlib_scalar_export STATIC ${_XRAY_STDLIB_SCALAR_EXPORT_SOURCES}
        $<TARGET_OBJECTS:xray_native_runtime_objects>)
    if(WIN32)
        target_link_libraries(xray_stdlib_scalar_export PRIVATE ws2_32)
    else()
        target_link_libraries(xray_stdlib_scalar_export PRIVATE m)
    endif()
    set_target_properties(xray_native_runtime PROPERTIES OUTPUT_NAME xray_native_runtime_bootstrap)
    set_target_properties(xray_stdlib_scalar_export PROPERTIES OUTPUT_NAME xray_native_runtime
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/src/runtime/native")
    target_compile_definitions(xray_lir_c PRIVATE XR_LIR_C_HAS_STDLIB_MATH=1)
    target_include_directories(xray_stdlib_scalar_export PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(xray_stdlib_scalar_export PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(xray_stdlib_scalar_export PRIVATE /W4 /WX /utf-8)
        if(CMAKE_C_COMPILER_ID MATCHES "Clang")
            target_compile_options(xray_stdlib_scalar_export PRIVATE /clang:-ffp-contract=off)
        else()
            target_compile_options(xray_stdlib_scalar_export PRIVATE /fp:precise)
        endif()
    else()
        target_compile_options(xray_stdlib_scalar_export PRIVATE -Wall -Wextra -Werror -pedantic -ffp-contract=off)
    endif()
    # Both backends share the generated objects. The producer links only the core.
    # The VM also needs the Checked interface for its exact target.
    if(XRAY_STDLIB_CHECKED_INTERFACE_C)
        target_link_libraries(xray_register_vm PRIVATE xray_stdlib_scalar_export)
        target_compile_definitions(xray_register_vm PUBLIC XR_RBC_LINKED_MATH_LERP=1)
    endif()
    add_dependencies(xray xray_stdlib_scalar_export)
endif()

include(src/frontend/format/xformatter.cmake)
target_link_libraries(xray PRIVATE xray_frontend_format)
include(src/api/xsource_compile.cmake)
include(src/app/toolchain/xir_process.cmake)
include(src/app/toolchain/xir_target.cmake)
add_subdirectory(tools/hirdump)

add_library(xray_host_toolchain STATIC src/app/toolchain/xtc_host_toolchain.c
    src/app/toolchain/xtc_discovery.c
    src/base/xio_policy.c src/base/xio_refusal.c src/base/xfileio.c src/os/${XIR_NATIVE_OS}/fs_${XIR_NATIVE_OS}.c)
target_link_libraries(xray_host_toolchain PUBLIC xray_toolchain_process xray_xir_target)
if(WIN32)
    target_link_libraries(xray_host_toolchain PRIVATE shell32 ole32 uuid)
endif()
target_include_directories(xray_host_toolchain PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_compile_features(xray_host_toolchain PUBLIC c_std_11)
set_target_properties(xray_host_toolchain PROPERTIES C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_definitions(xray_host_toolchain PRIVATE ${XIR_NATIVE_DEFINITIONS})
if(MSVC)
    target_compile_options(xray_host_toolchain PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(xray_host_toolchain PRIVATE -Wall -Wextra -Werror -pedantic)
endif()

add_library(xray_cli_lir STATIC src/app/cli/xcli_lir.c src/app/cli/xcli_lir_native.c)
target_link_libraries(xray_cli_lir PUBLIC xray_source_compile xray_lir_lower xray_lir_c
    xray_host_toolchain xray_xir_workspace xray_xir_publication xray_cli_toolchain_config)
if(APPLE OR WIN32)
    target_link_libraries(xray_cli_lir PRIVATE xray_toolchain_dependencies)
endif()
if(WIN32)
    target_sources(xray_cli_lir PRIVATE src/app/cli/xcli_pe_scalar.c)
endif()
target_include_directories(xray_cli_lir PUBLIC "${PROJECT_SOURCE_DIR}/src"
    PRIVATE "${PROJECT_BINARY_DIR}/generated")
target_compile_features(xray_cli_lir PUBLIC c_std_11)
set_target_properties(xray_cli_lir PROPERTIES C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(xray_cli_lir PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(xray_cli_lir PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
target_link_libraries(xray PRIVATE xray_cli_lir)
if(TARGET xray_stdlib_scalar_export AND XRAY_STDLIB_CHECKED_INTERFACE_C)
    target_link_libraries(xray_cli_lir PRIVATE xray_stdlib_scalar_export)
    target_compile_definitions(xray_cli_lir PRIVATE XR_LIR_CLI_HAS_MATH_ARCHIVE=1)
endif()

set(_native_link_target xray_native_runtime)
if(TARGET xray_stdlib_scalar_export)
    set(_native_link_target xray_stdlib_scalar_export)
endif()
set(_native_link_archive "$<TARGET_FILE:${_native_link_target}>")
if(XRAY_PRODUCT_NET_TLS)
    if(NOT TARGET xray_native_tls_client)
        message(FATAL_ERROR "The static native SDK requires an OpenSSL TLS client")
    endif()
    if(MSVC)
        string(TOUPPER "${CMAKE_BUILD_TYPE}" _tls_config)
        if(NOT _tls_config STREQUAL "DEBUG")
            set(_tls_config RELEASE)
        endif()
        foreach(_part IN ITEMS SSL Crypto)
            get_target_property(_archive OpenSSL::${_part} IMPORTED_LOCATION_${_tls_config})
            if(NOT _archive)
                get_target_property(_archive OpenSSL::${_part} IMPORTED_LOCATION)
            endif()
            # An MSVC import library also ends in .lib. Check its members before
            # advertising a standalone TLS provider in the installed SDK.
            execute_process(COMMAND "${CMAKE_AR}" /NOLOGO /LIST "${_archive}"
                RESULT_VARIABLE _list_status OUTPUT_VARIABLE _members)
            string(TOLOWER "${_members}" _members)
            if(NOT _list_status STREQUAL "0" OR NOT _members MATCHES "[.]obj" OR _members MATCHES "[.]dll")
                message(FATAL_ERROR "Expected a static OpenSSL ${_part} object archive at ${_archive}")
            endif()
            string(TOUPPER "${_part}" _part_upper)
            set(OPENSSL_${_part_upper}_LIBRARY "${_archive}")
        endforeach()
    elseif(NOT OPENSSL_SSL_LIBRARY MATCHES "[.]a$" OR NOT OPENSSL_CRYPTO_LIBRARY MATCHES "[.]a$")
        message(FATAL_ERROR "The static TLS SDK requires OpenSSL SSL and Crypto static archives")
    endif()
    file(REAL_PATH "${OPENSSL_SSL_LIBRARY}" _native_tls_ssl)
    file(REAL_PATH "${OPENSSL_CRYPTO_LIBRARY}" _native_tls_crypto)
    get_filename_component(_native_tls_provider_dir "${_native_tls_crypto}" DIRECTORY)
    get_filename_component(_native_tls_ssl_dir "${_native_tls_ssl}" DIRECTORY)
    if(NOT _native_tls_ssl_dir STREQUAL _native_tls_provider_dir)
        message(FATAL_ERROR "The static TLS SDK requires SSL and Crypto from the same provider")
    endif()
    find_file(XRAY_NATIVE_TLS_LICENSE NAMES LICENSE.txt LICENSE copyright
        PATHS "${_native_tls_provider_dir}/.." "${_native_tls_provider_dir}/../share/openssl"
              "${_native_tls_provider_dir}/../../share/openssl" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    set(_native_sdk_dir "${CMAKE_CURRENT_BINARY_DIR}/native-sdk")
    set(_native_link_archive "${_native_sdk_dir}/${CMAKE_STATIC_LIBRARY_PREFIX}xray_native_runtime${CMAKE_STATIC_LIBRARY_SUFFIX}")
    if(MSVC)
        set(_native_tls_merge "${CMAKE_AR}" /NOLOGO "/OUT:${_native_link_archive}.pending")
    else()
        find_program(XRAY_NATIVE_ARCHIVE_TOOL libtool PATHS /usr/bin NO_DEFAULT_PATH REQUIRED)
        set(_native_tls_merge "${XRAY_NATIVE_ARCHIVE_TOOL}" -static -no_warning_for_no_symbols -o "${_native_link_archive}.pending")
    endif()
    add_custom_command(OUTPUT "${_native_link_archive}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_native_sdk_dir}"
        COMMAND ${_native_tls_merge}
            "$<TARGET_FILE:${_native_link_target}>" "$<TARGET_FILE:xray_native_tls_client>"
            "$<TARGET_FILE:xray_os_tls_client>" "${_native_tls_ssl}" "${_native_tls_crypto}"
        COMMAND ${CMAKE_COMMAND} -E rename "${_native_link_archive}.pending" "${_native_link_archive}"
        DEPENDS ${_native_link_target} xray_native_tls_client xray_os_tls_client
            "${_native_tls_ssl}" "${_native_tls_crypto}"
        COMMENT "Assembling the static native SDK with its TLS provider"
        VERBATIM)
    add_custom_target(xray_native_tls_sdk DEPENDS "${_native_link_archive}")
    target_link_libraries(xray_register_vm PRIVATE xray_native_tls_client)
    add_dependencies(xray xray_native_tls_sdk)
    install(FILES "${XRAY_NATIVE_TLS_LICENSE}" DESTINATION lib/xray/native
        RENAME OpenSSL-LICENSE.txt COMPONENT XrayRuntime)
endif()
# Direct generated-C clients and the CLI use the same runtime archive.
set(XRAY_NATIVE_RUNTIME_LINK_INPUTS "${_native_link_archive}")
if(WIN32)
    list(APPEND XRAY_NATIVE_RUNTIME_LINK_INPUTS ws2_32.lib advapi32.lib userenv.lib)
endif()
set(_native_crt_name "$<TARGET_GENEX_EVAL:xray_native_runtime_objects,$<TARGET_PROPERTY:xray_native_runtime_objects,MSVC_RUNTIME_LIBRARY>>")
set(_native_crt "$<IF:$<STREQUAL:${_native_crt_name},MultiThreaded>,0,$<IF:$<STREQUAL:${_native_crt_name},MultiThreadedDebug>,1,$<IF:$<STREQUAL:${_native_crt_name},MultiThreadedDebugDLL>,3,2>>>")
set(_native_link_header "#ifndef XRAY_NATIVE_LINK_PATHS_H\n#define XRAY_NATIVE_LINK_PATHS_H\n#define XRT_NATIVE_LIBRARY_COUNT 1\n")
string(APPEND _native_link_header "#define XRT_NATIVE_CRT ${_native_crt}\n#define XRT_NATIVE_ASAN $<OR:$<BOOL:${ENABLE_ASAN}>,$<BOOL:${ENABLE_SANITIZERS}>>\n#define XRT_NATIVE_UBSAN $<OR:$<BOOL:${ENABLE_UBSAN}>,$<BOOL:${ENABLE_SANITIZERS}>>\n")
file(TO_CMAKE_PATH "${CMAKE_C_COMPILER}" _native_build_compiler)
string(APPEND _native_link_header "#define XRT_NATIVE_BUILD_COMPILER \"${_native_build_compiler}\"\n")
string(APPEND _native_link_header "#define XRT_NATIVE_BUILD_DIRECTORY \"$<TARGET_FILE_DIR:xray>\"\n")
string(APPEND _native_link_header "static const char *const xrt_native_development_libraries[] = {\n")
string(APPEND _native_link_header "    \"${_native_link_archive}\",\n")
install(FILES "${_native_link_archive}" DESTINATION lib/xray/native COMPONENT XrayRuntime)
string(APPEND _native_link_header "};\nstatic const char *const xrt_native_library_names[] = {\n")
string(APPEND _native_link_header "    \"$<TARGET_FILE_NAME:${_native_link_target}>\",\n")
string(APPEND _native_link_header "};\n#endif\n")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/xray_native_link_paths.h" CONTENT "${_native_link_header}")
install(FILES include/xray_native_runtime.h include/xray_native_state.h include/xray_native_array.h include/xray_native_array_slice.h
    include/xray_native_window.h
    include/xray_native_map.h
    include/xray_native_pod.h include/xray_string_cursor.h include/xray_export.h include/xray_native_entries.h
    include/xray_native_managed.h include/xray_native_managed_root.h include/xray_native_place.h
    include/xray_native_value_image.h include/xray_native_values.h include/xray_native_string_value.h
    include/xray_native_function.h include/xray_native_task.h include/xray_native_channel.h
    include/xray_native_iterator.h include/xray_native_overflow.h
    DESTINATION lib/xray/native/include COMPONENT XrayRuntime)

if(BUILD_TESTS)
    enable_testing()
    include("${CMAKE_CURRENT_SOURCE_DIR}/tests/registrations.cmake")
endif()

if(ENABLE_FUZZING)
    add_subdirectory(tests/fuzz)
endif()

# ============================================================================
# Build Information Output
# ============================================================================

message(STATUS "========================================")
message(STATUS "Xray Build Configuration:")
message(STATUS "  Version: ${PROJECT_VERSION}")
message(STATUS "  Build Type: ${CMAKE_BUILD_TYPE}")
message(STATUS "  C Compiler: ${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
message(STATUS "  Build Tests: ${BUILD_TESTS}")
message(STATUS "  Bundle Zig: ${XRAY_BUNDLE_ZIG}")
message(STATUS "  Sanitizers:")
message(STATUS "    ASan:  ${ENABLE_ASAN}")
message(STATUS "    UBSan: ${ENABLE_UBSAN}")
message(STATUS "    TSan:  ${ENABLE_TSAN}")
message(STATUS "    MSan:  ${ENABLE_MSAN}")
message(STATUS "    Combined: ${ENABLE_SANITIZERS}")
message(STATUS "========================================")

# ============================================================================
# clang-format Integration
# ============================================================================

find_program(CLANG_FORMAT clang-format)
if(CLANG_FORMAT)
    # Collect all source files
    file(GLOB_RECURSE ALL_SOURCE_FILES CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h
        ${CMAKE_CURRENT_SOURCE_DIR}/include/*.h
        ${CMAKE_CURRENT_SOURCE_DIR}/stdlib/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/stdlib/*.h
    )

    # Format target: make format
    add_custom_target(format
        COMMAND ${CLANG_FORMAT} -i ${ALL_SOURCE_FILES}
        COMMENT "Formatting all source files..."
        VERBATIM
    )

    # Check target: make format-check
    add_custom_target(format-check
        COMMAND ${CLANG_FORMAT} --dry-run --Werror ${ALL_SOURCE_FILES}
        COMMENT "Checking code format..."
        VERBATIM
    )

    message(STATUS "clang-format: ${CLANG_FORMAT}")
    message(STATUS "  make format       - Format all source files")
    message(STATUS "  make format-check - Check code format")
else()
    message(STATUS "clang-format: not found (optional)")
endif()

# ============================================================================
# clang-tidy Integration (Static Analysis)
# ============================================================================

find_program(CLANG_TIDY clang-tidy)
if(CLANG_TIDY)
    # Core source files for static analysis (critical modules)
    file(GLOB_RECURSE CORE_ANALYSIS_FILES CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/vm/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/mem/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/value/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/object/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/analyzer/*.c
    )
    # *.inc.c files are dispatch case bodies, analyzed transitively
    # through xvm.c — running clang-tidy on them standalone breaks
    # because they reference locals defined inside the switch.
    list(FILTER CORE_ANALYSIS_FILES EXCLUDE REGEX "\\.inc\\.c$")

    # Full analysis target: make tidy (analyze core modules)
    add_custom_target(tidy
        COMMAND ${CLANG_TIDY} -p ${CMAKE_BINARY_DIR} ${CORE_ANALYSIS_FILES}
        COMMENT "Running clang-tidy on core modules..."
        VERBATIM
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    # Quick check target: make tidy-check (errors only, no warnings)
    add_custom_target(tidy-check
        COMMAND ${CLANG_TIDY} -p ${CMAKE_BINARY_DIR}
            --warnings-as-errors='bugprone-*,clang-analyzer-core.*'
            ${CORE_ANALYSIS_FILES}
        COMMENT "Running clang-tidy check (errors only)..."
        VERBATIM
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    message(STATUS "clang-tidy: ${CLANG_TIDY}")
    message(STATUS "  make tidy         - Run static analysis (all warnings)")
    message(STATUS "  make tidy-check   - Run static analysis (errors only)")
    message(STATUS "  Note: Run cmake with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON for best results")
else()
    message(STATUS "clang-tidy: not found (optional)")
endif()

# ========== Stdlib Source and Native Entry Metadata ==========
# Canonical stdlib .xr text and native-entry metadata share one generator.
# Native factories may still anchor modules and set module->requires_script=true.

# ============================================================================
# Install Configuration
# ============================================================================

# Install path
set(XRAY_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}" CACHE PATH "Xray install path")

set(_XRAY_INSTALL_METADATA_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/install")
file(MAKE_DIRECTORY "${_XRAY_INSTALL_METADATA_DIR}")
# This small always-run producer precedes the actual header consumers. Git
# observes HEAD, index, worktree and untracked state without reconfiguring.
configure_file("${CMAKE_SOURCE_DIR}/cmake/XrayBuildIdentity.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/XrayBuildIdentityRefresh.cmake" @ONLY)
add_custom_target(xray-build-identity-refresh
    COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/generated/XrayBuildIdentityRefresh.cmake"
    BYPRODUCTS
        "${CMAKE_CURRENT_BINARY_DIR}/generated/xray_build_identity.h"
        "${_XRAY_INSTALL_METADATA_DIR}/install-marker.json"
        "${_XRAY_INSTALL_METADATA_DIR}/GeneratePayloadManifest.cmake"
    VERBATIM
    COMMENT "Refreshing authentic build and installation identity")

# Install executable
install(TARGETS xray
    RUNTIME DESTINATION bin
    COMPONENT XrayCore
)
if(CMAKE_HOST_WIN32 AND ENABLE_ASAN)
    install(FILES "${XRAY_WINDOWS_ASAN_RUNTIME_DIR}/clang_rt.asan_dynamic-x86_64.dll"
        DESTINATION bin COMPONENT XrayCore)
endif()

# Native generated C consumes the closed XIR runtime bundle installed by XraySDK.
# Legacy build targets remain private until their remaining tests are migrated.

# Install stdlib source files
install(DIRECTORY ${CMAKE_SOURCE_DIR}/stdlib/
    DESTINATION lib/xray/stdlib
    COMPONENT XrayCore
    FILES_MATCHING PATTERN "*.xr"
    PATTERN "_probe" EXCLUDE
)

install(FILES
    ${CMAKE_SOURCE_DIR}/README.md
    ${CMAKE_SOURCE_DIR}/LICENSE
    DESTINATION .
    COMPONENT XrayCore
)

install(FILES "${_XRAY_INSTALL_METADATA_DIR}/install-marker.json"
    DESTINATION share/xray/install
    COMPONENT XrayCore
)

if(XRAY_BUNDLE_ZIG)
    set(_XRAY_ZIG_TO_INSTALL "${XRAY_BUNDLED_ZIG}")
    if(NOT _XRAY_ZIG_TO_INSTALL)
        find_program(_XRAY_ZIG_TO_INSTALL NAMES zig)
    endif()
    if(NOT _XRAY_ZIG_TO_INSTALL OR NOT EXISTS "${_XRAY_ZIG_TO_INSTALL}")
        message(FATAL_ERROR
            "XRAY_BUNDLE_ZIG=ON requires XRAY_BUNDLED_ZIG=/path/to/zig or zig in PATH")
    endif()
    get_filename_component(_XRAY_ZIG_REALPATH "${_XRAY_ZIG_TO_INSTALL}" REALPATH)
    get_filename_component(_XRAY_ZIG_ROOT "${_XRAY_ZIG_REALPATH}" DIRECTORY)
    if(EXISTS "${_XRAY_ZIG_ROOT}/lib")
        install(DIRECTORY "${_XRAY_ZIG_ROOT}/"
            DESTINATION libexec/xray/zig
            USE_SOURCE_PERMISSIONS
            COMPONENT XrayBundledZig
        )
    else()
        message(WARNING
            "Bundled Zig root '${_XRAY_ZIG_ROOT}' has no lib directory; installing executable only")
        install(PROGRAMS "${_XRAY_ZIG_REALPATH}"
            DESTINATION libexec/xray/zig
            RENAME "zig${CMAKE_EXECUTABLE_SUFFIX}"
            COMPONENT XrayBundledZig
        )
    endif()
endif()

# Run after component payload rules so staged installs record their actual files.
install(SCRIPT "${_XRAY_INSTALL_METADATA_DIR}/GeneratePayloadManifest.cmake"
    ALL_COMPONENTS
)

# ============================================================================
# Packaging Configuration (CPack)
# ============================================================================

set(CPACK_PACKAGE_NAME "xray")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_VENDOR "Xray Language")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Xray Programming Language")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://xray-lang.org")
set(CPACK_COMPONENTS_ALL XrayCore XrayRuntime XrayToolchainIntegration)
if(XRAY_BUNDLE_ZIG)
    list(APPEND CPACK_COMPONENTS_ALL XrayBundledZig)
endif()
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)
set(CPACK_ARCHIVE_COMPONENT_INSTALL OFF)

# Set package type based on system
if(APPLE)
    set(CPACK_GENERATOR "TGZ")
    set(CPACK_SYSTEM_NAME "${XRAY_RELEASE_TARGET}")
elseif(UNIX)
    set(CPACK_GENERATOR "TGZ;DEB")
    set(CPACK_SYSTEM_NAME "${XRAY_RELEASE_TARGET}")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "xingleixu@gmail.com")
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6, libpthread-stubs0-dev")
    set(CPACK_DEB_COMPONENT_INSTALL OFF)
elseif(WIN32)
    set(CPACK_GENERATOR "ZIP")
    set(CPACK_SYSTEM_NAME "${XRAY_RELEASE_TARGET}")
endif()

set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CPACK_SYSTEM_NAME}")

include(CPack)

message(STATUS "Install configuration:")
message(STATUS "  make install      - Install to ${CMAKE_INSTALL_PREFIX}")
message(STATUS "  make package      - Generate install package")

# Source properties have directory scope; cover all identity consumers after
# their targets and subdirectories have been declared.
include(cmake/XrayIdentityKernel.cmake)
xray_optimize_identity_kernel("${CMAKE_CURRENT_SOURCE_DIR}")

# Bind only configured targets that compile the actual identity sources.
xray_bind_identity_consumers("${CMAKE_CURRENT_SOURCE_DIR}")

# Scale every test timeout in sanitizer builds once all directories, and their
# own deferred calls, have registered their tests.
include(cmake/XrayTestTimeouts.cmake)
cmake_language(DEFER CALL xray_scale_test_timeouts)
get_property(_XRAY_IDENTITY_CONSUMERS GLOBAL PROPERTY XRAY_BUILD_IDENTITY_CONSUMERS)
message(STATUS "Build identity consumers: ${_XRAY_IDENTITY_CONSUMERS}")
