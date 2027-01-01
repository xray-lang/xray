# Unit tests for xray
# All unit tests are managed here (no glob in root CMakeLists.txt)

# Child and standalone gates share one interpreter discovery in this build.
add_executable(test_unit_framework_probe framework/test_reporting.c)
set_target_properties(test_unit_framework_probe PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
xray_strict_warnings(test_unit_framework_probe)
add_test(NAME unit_framework_reports COMMAND ${XRAY_PYTHON} -X utf8
    ${CMAKE_CURRENT_SOURCE_DIR}/framework/check_reporting.py $<TARGET_FILE:test_unit_framework_probe>)
set_tests_properties(unit_framework_reports PROPERTIES TIMEOUT 120)
include(core/identity_sha256.cmake)

# Macro for adding independent syntax and shared-kernel tests
# Clang's Windows ASan instrumentation expands analyzer/VM recursion far
# beyond the PE default stack.  Keep the sanitizer lane representative by
# reserving the same explicit stack budget for every unit-test executable;
# otherwise unrelated deep-path tests die in __chkstk before ASan can report
# a memory violation.  Directory link options also cover the few standalone
# unit-test targets that do not use add_xray_unit_test().
if(ENABLE_ASAN AND (MSVC OR CMAKE_C_SIMULATE_ID STREQUAL "MSVC"))
    add_link_options("LINKER:/STACK:16777216")
endif()

include(base/request_resources.cmake)
include(base/compiler_arena.cmake)
include(base/compiler_producer.cmake)
include(base/compiler_parser.cmake)
include(module/package_compile_resources.cmake)
xray_c_test(test_hashmap_owner base/hashmap_owner/test_hashmap_owner.c "${PROJECT_SOURCE_DIR}/src/base/xhashmap.c"
    "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    LABELS "metadata" TIMEOUT 120)
if(NOT WIN32)
    add_subdirectory(base/file_read_unix)
    add_subdirectory(cli/publication_posix)
    if(XR_XIR_POSIX_SDK_ARCHITECTURE)
        add_subdirectory(cli/native_posix)
    endif()
endif()
# Decimal conversion does bounded work, and a call that passes no resources is refused.
xray_c_test(test_xir_compile_decimal_work xir/test_xir_compile_decimal_work.c
    LINK xray_xir_scalar TIMEOUT 120)

add_test(NAME test_xir_compile_api_rejection
    COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/xir/check_compile_api_rejection.py"
        --compiler "${CMAKE_C_COMPILER}" --msvc "$<IF:$<BOOL:${MSVC}>,1,0>" --root "${PROJECT_SOURCE_DIR}"
        --output "${CMAKE_CURRENT_BINARY_DIR}/compile-api-rejections")
set_tests_properties(test_xir_compile_api_rejection PROPERTIES TIMEOUT 120)
include(aot/cgen_compile_resources.cmake)

xray_c_test(test_native_declaration_admission shared/native_admission/test_native_admission.c
    "${PROJECT_SOURCE_DIR}/src/shared/xnative_registry.c" TIMEOUT 120)
add_subdirectory(shared/bits_wide)
xray_c_test(test_core_intrinsic_owner shared/core_intrinsic_owner/test_core_intrinsic_owner.c
    "${PROJECT_SOURCE_DIR}/src/shared/xr_core_intrinsic_registry.c"
    "${PROJECT_SOURCE_DIR}/src/base/xcompile_resources.c"
    TIMEOUT 120)
add_subdirectory(module/stdlib_source_owner)
if(WIN32)
    add_subdirectory(os/thread_join_owner)
    add_subdirectory(module/module_owner)
    add_subdirectory(module/project_owner)
endif()
include(cli/toolchain_config.cmake)
include(cli/workspace_owner.cmake)
include(cli/source_paths_owner.cmake)
include(cli/check_owner.cmake)
include(base/windows_path_owner.cmake)

macro(add_xray_unit_test name source)
    xray_c_test(${name} ${source} ${ARGN} LINK xray_compiler_parser)
endmacro()

if(WIN32)
    xray_c_test(test_windows_utf8 base/test_windows_utf8.c ${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c
        LINK xray_compile_resources)
    add_executable(test_windows_paths base/test_windows_paths.c
        ${PROJECT_SOURCE_DIR}/src/base/xfileio.c
        ${PROJECT_SOURCE_DIR}/src/os/win/fs_win.c
        ${PROJECT_SOURCE_DIR}/src/os/win/fs_mutation_win.c
        ${PROJECT_SOURCE_DIR}/src/os/win/file_read_win.c)
    target_link_libraries(test_windows_paths PRIVATE xray_compile_resources)
    target_sources(test_windows_paths PRIVATE ${PROJECT_SOURCE_DIR}/src/base/xio_policy.c ${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c)
    target_include_directories(test_windows_paths PRIVATE ${PROJECT_SOURCE_DIR}/src)
    xray_strict_warnings(test_windows_paths)
    add_test(NAME test_windows_paths
        COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_LIST_DIR}/base/test_windows_paths.py
            $<TARGET_FILE:test_windows_paths>)
    add_test(NAME test_windows_unicode_paths
        COMMAND ${XRAY_PYTHON} ${PROJECT_SOURCE_DIR}/tests/cli/test_windows_unicode_paths.py
            --xray $<TARGET_FILE:xray>)
    set_tests_properties(test_windows_unicode_paths PROPERTIES
        LABELS "vm;aot" TIMEOUT 600 COST 180
        ENVIRONMENT "XRAY_STDLIB_PATH=${PROJECT_SOURCE_DIR}/stdlib")
    add_executable(test_file_read_windows base/test_file_read_windows.c
        ${PROJECT_SOURCE_DIR}/src/base/xio_policy.c ${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c
        ${PROJECT_SOURCE_DIR}/src/os/win/file_read_win.c)
    target_include_directories(test_file_read_windows PRIVATE ${PROJECT_SOURCE_DIR}/src)
    xray_strict_warnings(test_file_read_windows)
    add_test(NAME test_file_read_windows
        COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_LIST_DIR}/base/test_file_read_windows.py
            $<TARGET_FILE:test_file_read_windows>)
    set_tests_properties(test_file_read_windows PROPERTIES LABELS "metadata")
    xray_c_test(test_random_windows stdlib/test_random_windows.c ${PROJECT_SOURCE_DIR}/src/os/win/random_win.c
        LINK bcrypt LABELS "runtime")
endif()

add_test(NAME lir_counters
    COMMAND ${XRAY_PYTHON} -B ${PROJECT_SOURCE_DIR}/scripts/check_lir_counters.py
        --report ${CMAKE_BINARY_DIR}/lir-counters.json)
set_tests_properties(lir_counters PROPERTIES LABELS "lir" TIMEOUT 120)
foreach(XRAY_SCRIPT_TEST test_path_prelude_projection release/test_stage_windows_gnu_runtime
        stdlib/test_stdlib_source_provider_bridge)
    get_filename_component(XRAY_SCRIPT_TEST_NAME ${XRAY_SCRIPT_TEST} NAME)
    add_test(NAME ${XRAY_SCRIPT_TEST_NAME}
        COMMAND ${XRAY_PYTHON} -B ${CMAKE_CURRENT_LIST_DIR}/${XRAY_SCRIPT_TEST}.py)
    set_tests_properties(${XRAY_SCRIPT_TEST_NAME} PROPERTIES TIMEOUT 120)
endforeach()
xray_c_test(test_module_fingerprint_owner module/test_module_fingerprint_owner.c
    ${PROJECT_SOURCE_DIR}/src/module/xmodule_fingerprint.c ${PROJECT_SOURCE_DIR}/src/base/xsha256.c)

xray_c_test(test_xtoml base/test_xtoml.c ${PROJECT_SOURCE_DIR}/src/base/xtoml.c
    ${PROJECT_SOURCE_DIR}/src/base/xio_policy.c ${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c
    ${PROJECT_SOURCE_DIR}/src/base/xcompile_resources.c LABELS "metadata")
xray_c_test(test_xtoml_allocations base/test_xtoml_allocations.c ${PROJECT_SOURCE_DIR}/src/base/xio_policy.c
    ${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c LABELS "metadata")

# value/ — Value system
xray_c_test(test_xir_stages xir/test_xir_stages.c LINK xray_xir LABELS "metadata")
xray_c_test(test_xir_interfaces xir/test_xir_interfaces.c LINK xray_xir LABELS "metadata")

add_executable(test_xir_checked xir/test_xir_checked.c)
target_link_libraries(test_xir_checked PRIVATE xray_xir)
add_executable(test_xir_checked_allocations xir/test_xir_checked_allocations.c
    ${PROJECT_SOURCE_DIR}/src/base/xsha256.c
    ${PROJECT_SOURCE_DIR}/src/module/xmodule_identity_view.c
    ${PROJECT_SOURCE_DIR}/src/shared/xnative_registry.c
    ${PROJECT_SOURCE_DIR}/src/types/xty_inline_bytes.c
    ${PROJECT_SOURCE_DIR}/src/types/xty_move_only.c
    ${PROJECT_SOURCE_DIR}/src/types/xty_container.c
    ${PROJECT_SOURCE_DIR}/src/xir/xxir_escape.c
    ${PROJECT_SOURCE_DIR}/src/xir/xxir_storage_flow.c
    ${PROJECT_SOURCE_DIR}/src/xir/xxir_owner_type.c
    ${PROJECT_SOURCE_DIR}/src/xir/xxir_place_loans.c
    ${PROJECT_SOURCE_DIR}/src/xir/xxir_type_reach.c)
target_link_libraries(test_xir_checked_allocations PRIVATE xray_compile_resources)
target_include_directories(test_xir_checked_allocations PRIVATE ${PROJECT_SOURCE_DIR}/src)

add_executable(test_xir_values xir/test_xir_values.c)
target_link_libraries(test_xir_values PRIVATE xray_xir_scalar)

xray_c_test(test_xir_signed_object_rc xir/test_xir_signed_object_rc.c LINK xray_xir_scalar
    LABELS "concurrency" TIMEOUT 120 PROCESSORS 8)

if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(test_xir_values PRIVATE Threads::Threads)
    target_link_libraries(test_xir_signed_object_rc PRIVATE Threads::Threads)
endif()
add_executable(test_xir_value_allocations xir/test_xir_value_allocations.c)
target_include_directories(test_xir_value_allocations PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_xir_value_allocations PRIVATE xray_xir_scalar)
# Owned close/copy tests use the production thread wrapper and join every handle.
target_include_directories(test_xir_value_allocations PRIVATE ${PROJECT_SOURCE_DIR}/src/base)
if(WIN32)
    target_sources(test_xir_value_allocations PRIVATE ${PROJECT_SOURCE_DIR}/src/os/win/thread_win.c)
else()
    target_sources(test_xir_value_allocations PRIVATE ${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c)
    find_package(Threads REQUIRED)
    target_link_libraries(test_xir_value_allocations PRIVATE Threads::Threads)
endif()

xray_c_test(test_xir_module_overlay xir/test_xir_module_overlay.c LINK xray_xir_source
    LABELS "metadata" TIMEOUT 120)

# Count the actual compiler-resource allocator used by the linked Source owner.
xray_c_test(test_xir_source_text xir/test_xir_source_text.c LINK xray_xir_source
    DEFINE XR_SOURCE_TEXT_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" LABELS "metadata" TIMEOUT 240)

xray_c_test(test_xir_class_hierarchy_contract xir/test_xir_class_hierarchy_contract.c LINK xray_xir
    TIMEOUT 120)
xray_c_test(test_xir_class_move_shape xir/test_xir_class_move_shape.c ARGS "${PROJECT_SOURCE_DIR}"
    LINK xray_xir_source xray_xir TIMEOUT 180)
xray_c_test(test_xir_class_stage_contract xir/test_xir_class_stage_contract.c LINK xray_xir TIMEOUT 180)
include(xir/intrinsic_registry.cmake)

foreach(xir_test IN ITEMS test_xir_checked test_xir_checked_allocations test_xir_values test_xir_value_allocations)
    xray_strict_warnings(${xir_test})
    add_test(NAME ${xir_test} COMMAND ${xir_test})
endforeach()
# Values that several threads release.
set_property(TEST test_xir_values APPEND PROPERTY LABELS concurrency)
if(ENABLE_TSAN)
    add_test(NAME test_xir_value_threads COMMAND test_xir_value_allocations closed-threads)
    set_tests_properties(test_xir_value_threads PROPERTIES LABELS "concurrency" TIMEOUT 120)
endif()

# CoreSpec metadata is intentionally independent of xray_core and both
# executors. This target compiles only the generated registry projection.
xray_c_test(test_core_spec core/test_core_spec.c ${PROJECT_SOURCE_DIR}/src/core/xr_core_spec_gen.c
    LABELS "metadata")
add_dependencies(test_core_spec gen-core-spec)

# util/ — Hash, dynamic array, hashmap, arena
add_xray_unit_test(test_xhash util/test_xhash.c)
add_xray_unit_test(test_dynarray util/test_dynarray.c)
xray_c_test(test_hashmap util/test_hashmap.c "${PROJECT_SOURCE_DIR}/src/base/xhashmap.c"
    "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    LINK xray_compile_resources
    LABELS "metadata" TIMEOUT 120)
# General allocator tests use the explicit system backing without the compiler runtime.
xray_c_test(test_arena util/test_arena.c "${PROJECT_SOURCE_DIR}/src/base/xarena.c"
    "${PROJECT_SOURCE_DIR}/src/base/xarena_backing.c")

# mem/ — RC memory model
add_xray_unit_test(test_obj_header mem/test_obj_header.c)

if(WIN32)
    set(XRAY_PROVIDER_TEST_HOST_SOURCES
        ${PROJECT_SOURCE_DIR}/src/os/win/time_win.c
        ${PROJECT_SOURCE_DIR}/src/os/win/random_win.c
        ${PROJECT_SOURCE_DIR}/src/os/win/pipe_win.c)
else()
    set(XRAY_PROVIDER_TEST_HOST_SOURCES
        ${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c
        ${PROJECT_SOURCE_DIR}/src/os/unix/random_unix.c
        ${PROJECT_SOURCE_DIR}/src/os/unix/pipe_unix.c ${PROJECT_SOURCE_DIR}/src/os/unix/exec_fd_unix.c)
endif()

xray_c_test(test_time_utc_offset runtime/test_time_utc_offset.c LABELS "runtime")
if(NOT WIN32)
    target_compile_definitions(test_time_utc_offset PRIVATE _POSIX_C_SOURCE=200809L)

endif()
xray_c_test(test_windows_time_query os/test_windows_time_query.c LABELS "runtime")
if(NOT WIN32)
    target_include_directories(test_windows_time_query PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/os/clock_api_fixture)
endif()
if(NOT WIN32)
    xray_c_test(test_time_query_failure os/test_time_query_failure.c DEFINE _POSIX_C_SOURCE=200809L
        LABELS "runtime")
    target_compile_options(test_time_query_failure PRIVATE -Wall -Wextra -Werror)
endif()

# The shared typed text kernel is header-only and executor-independent, so its
# boundary and fault tests link nothing but the header.
xray_c_test(test_text_kernel runtime/test_text_kernel.c LABELS "runtime")

xray_c_test(test_byte_compare_core runtime/test_byte_compare_core.c LABELS "runtime")

# object/ — Runtime objects (string, array, utf8)
add_xray_unit_test(test_utf8_diagnostic base/test_utf8_diagnostic.c)
add_xray_unit_test(test_utf8 object/test_utf8.c)

# frontend/ — Lexer, parser, diagnostics
add_xray_unit_test(test_lexer frontend/test_lexer.c)
xray_c_test(test_lexer_keywords ${CMAKE_CURRENT_SOURCE_DIR}/frontend/test_lexer_keywords.c LINK xray_compiler_parser
    TIMEOUT 120)
add_xray_unit_test(test_lexer_positions frontend/test_lexer_positions.c)
add_xray_unit_test(test_lexer_trivia frontend/test_lexer_trivia.c)
xray_c_test(test_parser frontend/test_parser.c LINK xray_compiler_parser)
add_xray_unit_test(test_parser_type_scope frontend/test_parser_type_scope.c)
xray_c_test(test_parser_recoverable frontend/test_parser_recoverable.c LINK xray_compiler_parser)
xray_c_test(test_parser_where_limits frontend/test_parser_where_limits.c LINK xray_compiler_parser)
add_executable(test_ast_allocation_failure frontend/test_ast_allocation_failure.c)
target_link_libraries(test_ast_allocation_failure PRIVATE xray_compiler_parser)
target_compile_features(test_ast_allocation_failure PRIVATE c_std_11)
xray_strict_warnings(test_ast_allocation_failure)
add_test(NAME test_ast_allocation_failure
    COMMAND ${CMAKE_COMMAND} -DTEST_EXECUTABLE=$<TARGET_FILE:test_ast_allocation_failure>
        -P ${CMAKE_CURRENT_LIST_DIR}/frontend/check_ast_allocation_failure.cmake)
set_tests_properties(test_ast_allocation_failure PROPERTIES TIMEOUT 120)
xray_c_test(test_parser_asi frontend/test_parser_asi.c LINK xray_compiler_parser)
add_xray_unit_test(test_diag_fmt frontend/test_diag_fmt.c)
include(frontend/format_owner.cmake)
xray_c_test(test_parser_errors frontend/test_parser_errors.c LINK xray_frontend_format
    TIMEOUT 120)
include(cli/fmt_owner/CMakeLists.txt)

# vm/ — Instruction encoding, opcode
add_test(
    NAME test_release_evidence_contract
    COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_LIST_DIR}/release/test_release_evidence.py
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
)

# ir/ — New typed SSA IR (Xi)
function(xr_enable_pure_aot_symbol_map target_name)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC"
            OR (CMAKE_C_COMPILER_ID STREQUAL "Clang"
                AND CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"))
        target_link_options(${target_name} PRIVATE
            "/MAP:${CMAKE_CURRENT_BINARY_DIR}/${target_name}.map")
    elseif(WIN32)
        target_link_options(${target_name} PRIVATE
            "LINKER:/MAP:${CMAKE_CURRENT_BINARY_DIR}/${target_name}.map")
    endif()
endfunction()

add_test(NAME test_enum_namespace_execution
    COMMAND ${XRAY_PYTHON} ${PROJECT_SOURCE_DIR}/tests/cli/run_enum_namespace_tests.py
        --compiler $<TARGET_FILE:xray>)
set_tests_properties(test_enum_namespace_execution PROPERTIES
    LABELS "vm;aot" TIMEOUT 300)

set(XR_LEAF_PRODUCT_NATIVE_SOURCE
    ${CMAKE_CURRENT_BINARY_DIR}/generated/leaf_product_native.c)

set_source_files_properties(${XR_LEAF_PRODUCT_NATIVE_SOURCE}
    PROPERTIES GENERATED TRUE)

xray_c_test(test_xir_fixed_bytes xir/test_xir_fixed_bytes.c xir/fixed_bytes_value_alloc.c
    NAME xir_fixed_bytes LINK xray_xir_scalar TIMEOUT 120)

add_xray_unit_test(test_fs_atomic os/test_fs_atomic.c)
add_xray_unit_test(test_lock os/test_lock.c)
if(WIN32)
    add_xray_unit_test(test_native_output_spans os/test_native_output_spans.c)
else()
    add_xray_unit_test(test_native_output_spans os/test_native_output_spans.c
        ${PROJECT_SOURCE_DIR}/src/os/native_output/native_output_unix.c)
endif()
set_tests_properties(test_native_output_spans PROPERTIES LABELS "native-runtime")
# The CPU limit query lives with the production thread wrapper.
if(WIN32)
    add_xray_unit_test(test_cpu_limit os/test_cpu_limit.c ${PROJECT_SOURCE_DIR}/src/os/win/thread_win.c)
else()
    add_xray_unit_test(test_cpu_limit os/test_cpu_limit.c ${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c)
    find_package(Threads REQUIRED)
    target_link_libraries(test_cpu_limit PRIVATE Threads::Threads)
endif()
set_tests_properties(test_cpu_limit PROPERTIES TIMEOUT 120)

xray_c_test(test_cgen_verify_output aot/test_cgen_verify_output.c LINK xray_lir_c LABELS "aot")

# Generated AOT cores are also compiled as C++ by governed compatibility
# workflows.  Keep this target at the minimum supported C++ dialect and avoid
# linking xray_core so the header-only ABI/atomic contract is tested directly.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR
   CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR
   CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    xray_c_test(test_xr_atomic_cxx aot/test_xr_atomic_cxx.cpp LABELS "aot")
    set_target_properties(test_xr_atomic_cxx PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON)
endif()

# base/ — Config, logging, SIMD, SWAR, mutex, intmap, mem_profiler
add_xray_unit_test(test_config base/test_config.c)
add_xray_unit_test(test_log base/test_log.c)
add_xray_unit_test(test_swar base/test_swar.c)
add_xray_unit_test(test_hash_core base/test_hash_core.c)
add_xray_unit_test(test_cstr_core base/test_cstr_core.c)
add_xray_unit_test(test_error_core base/test_error_core.c)
add_xray_unit_test(test_builtin_schema base/test_builtin_schema.c)
add_xray_unit_test(test_map_set_abi base/test_map_set_abi.c)
add_xray_unit_test(test_native_type_core base/test_native_type_core.c)
# This allocation-free header has no compiler, stdlib or runtime owner.
xray_c_test(test_value_format_core base/test_value_format_core.c)
add_xray_unit_test(test_swiss_index base/test_swiss_index.c)
add_xray_unit_test(test_typed_ops base/test_typed_ops.c)
add_xray_unit_test(test_simd base/test_simd.c)
add_xray_unit_test(test_intmap base/test_intmap.c)
add_xray_unit_test(test_mem_profiler base/test_mem_profiler.c)
add_xray_unit_test(test_xmalloc base/test_xmalloc.c)

# coro/ — MPSC queue, work-stealing queue
xray_c_test(test_channel_buffer runtime/test_channel_buffer.c LABELS "runtime")

# module/ — Resolver, semver, lockfile, source cache
add_xray_unit_test(test_resolver module/test_resolver.c)
if(NOT WIN32)
  add_xray_unit_test(test_module_resolver module/test_module_resolver.c)
  target_link_libraries(test_module_resolver PRIVATE xray_xir_source)
endif()

add_xray_unit_test(test_source_cache module/test_source_cache.c)

# encoding/ — Base64, hex, URL encoding, Unicode
add_xray_unit_test(test_unicode encoding/test_unicode.c)
add_xray_unit_test(test_unicode_grapheme_table encoding/test_unicode_grapheme_table.c)
add_xray_unit_test(test_unicode_grapheme_cursor encoding/test_unicode_grapheme_cursor.c)
target_compile_definitions(test_unicode_grapheme_cursor PRIVATE
    XR_GRAPHEME_BREAK_TEST_FILE="${PROJECT_SOURCE_DIR}/third_party/unicode/17.0.0/GraphemeBreakTest.txt"
)
add_test(
    NAME test_unicode_grapheme_generator
    COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_LIST_DIR}/encoding/test_unicode_grapheme_generator.py
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
)
set_tests_properties(test_unicode_grapheme_generator PROPERTIES
    LABELS "unicode;generator"
)

# http/ — HTTP/2 helpers
add_xray_unit_test(test_http2_huffman http/test_http2_huffman.c)
# The HPACK Huffman table now lives in Xray. This test parses the six
# HUFFMAN_* constant arrays out of the .xr source at run time, so hand it an
# absolute path instead of depending on the test's working directory.
target_compile_definitions(test_http2_huffman PRIVATE
    XRAY_HTTP2_XR_SOURCE="${PROJECT_SOURCE_DIR}/stdlib/http2/http2.xr"
)

# stdlib/ — DateTime, crypto, compress, XML, buffer pool
add_xray_unit_test(test_array_core stdlib/test_array_core.c)
add_xray_unit_test(test_byte_array_copy_core stdlib/test_byte_array_copy_core.c)
add_xray_unit_test(test_byte_array_repeat_core stdlib/test_byte_array_repeat_core.c)
xray_c_test(test_byte_array_append_core stdlib/test_byte_array_append_core.c)
add_xray_unit_test(test_math_core stdlib/test_math_core.c)
add_xray_unit_test(test_numeric_core stdlib/test_numeric_core.c)
xray_strict_warnings(test_math_core)
xray_strict_warnings(test_numeric_core)
add_xray_unit_test(test_null_test_core stdlib/test_null_test_core.c)
add_xray_unit_test(test_compare_core stdlib/test_compare_core.c)

add_xray_unit_test(test_slice_window_core stdlib/test_slice_window_core.c)

add_xray_unit_test(test_range_core stdlib/test_range_core.c)
xray_c_test(test_data_pointer_core stdlib/test_data_pointer_core.c)

xray_c_test(test_cell_access_core stdlib/test_cell_access_core.c)

xray_c_test(test_enum_metadata_core stdlib/test_enum_metadata_core.c)

add_xray_unit_test(test_string_core stdlib/test_string_core.c)
xray_c_test(test_decimal_string_core stdlib/test_string_core.c
    LABELS "stdlib" TIMEOUT 120)
if(NOT MSVC)
    target_link_libraries(test_decimal_string_core PRIVATE m)
endif()
xray_c_test(test_decimal_rounding base/test_decimal_rounding.c
    LABELS "stdlib" TIMEOUT 120)
add_test(NAME test_decimal_rounding_vectors COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/base/generate_decimal_rounding_vectors.py" --check)
set_tests_properties(test_decimal_rounding_vectors PROPERTIES TIMEOUT 120 LABELS "stdlib;generated")
add_xray_unit_test(test_strbuf_core stdlib/test_strbuf_core.c)
add_xray_unit_test(test_truthy_core stdlib/test_truthy_core.c)
add_xray_unit_test(test_type_identity_core stdlib/test_type_identity_core.c)
add_xray_unit_test(test_os_core stdlib/test_os_core.c)
xray_c_test(test_os_system_queries base/test_system_queries.c NAME os_system_queries TIMEOUT 120)
if(NOT WIN32)
    target_compile_definitions(test_os_system_queries PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
xray_c_test(test_os_file_metadata base/test_file_metadata.c "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    NAME os_file_metadata TIMEOUT 120)
if(NOT WIN32)
    target_compile_definitions(test_os_file_metadata PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
xray_c_test(test_os_file_mutation base/test_file_mutation.c "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    NAME os_file_mutation TIMEOUT 120)
if(NOT WIN32)
    target_compile_definitions(test_os_file_mutation PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
xray_c_test(test_os_file_links base/test_file_links.c
    "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c" NAME os_file_links TIMEOUT 120)
if(NOT WIN32)
    target_compile_definitions(test_os_file_links PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
if(WIN32)
    add_test(NAME os_file_links_following_path COMMAND test_os_file_links --following-path)
    add_test(NAME os_file_links_mount_point_readlink COMMAND test_os_file_links --mount-point-readlink)
    set_tests_properties(os_file_links_following_path os_file_links_mount_point_readlink PROPERTIES
        TIMEOUT 120)
endif()
xray_c_test(test_os_file_temp base/test_file_temp.c NAME os_file_temp
    LINK xray_native_runtime TIMEOUT 120)
if(WIN32)
    target_link_libraries(test_os_file_temp PRIVATE xray_lir_bytecode native_test_process bcrypt)
endif()
if(NOT WIN32)
    target_compile_definitions(test_os_file_temp PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
xray_c_test(test_os_file_owned base/test_file_owned.c
    "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c" NAME os_file_owned TIMEOUT 120)
add_test(NAME os_file_standard COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/base/test_file_standard.py"
    $<TARGET_FILE:test_os_file_owned>)
set_tests_properties(os_file_standard PROPERTIES TIMEOUT 120)
xray_c_test(test_os_directory_owned base/test_directory_owned.c
    "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c" NAME os_directory_owned TIMEOUT 120)
if(NOT WIN32)
    target_compile_definitions(test_os_directory_owned PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
xray_c_test(test_os_pipe_owned base/test_pipe_owned.c NAME os_pipe_owned
    LABELS "concurrency" TIMEOUT 120 SERIAL)
if(NOT WIN32)
    target_sources(test_os_pipe_owned PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/exec_fd_unix.c")
    target_compile_definitions(test_os_pipe_owned PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
    target_link_libraries(test_os_pipe_owned PRIVATE Threads::Threads)
endif()
if(NOT WIN32)
    xray_c_test(test_os_process_owned_unix base/test_process_owned_unix.c
        "${PROJECT_SOURCE_DIR}/src/os/unix/process_owned_unix.c" NAME os_process_owned_unix
        LINK xray_host_toolchain DEFINE _POSIX_C_SOURCE=200809L TIMEOUT 120)
    # The process library's macOS self-path resolver calls the file-system
    # helpers that only the host toolchain library compiles, so a build without
    # dead stripping needs that library rather than the process library alone.
    target_compile_options(test_os_process_owned_unix PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
xray_c_test(test_os_host_text base/test_host_text.c NAME os_host_text TIMEOUT 120)
xray_c_test(test_os_thread_token base/test_thread_token.c NAME os_thread_token
    LABELS "concurrency" TIMEOUT 120 SERIAL)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(test_os_thread_token PRIVATE Threads::Threads)
    target_compile_definitions(test_os_thread_token PRIVATE _POSIX_C_SOURCE=200809L)
endif()
xray_c_test(test_os_signal base/test_signal.c NAME os_signal TIMEOUT 120 SERIAL)
if(NOT WIN32)
    target_compile_definitions(test_os_signal PRIVATE _POSIX_C_SOURCE=200809L _GNU_SOURCE)
endif()
if(NOT WIN32)
    target_link_libraries(test_os_signal PRIVATE pthread)
endif()
add_xray_unit_test(test_crypto stdlib/test_crypto.c)
if(XR_STDLIB_COMPRESS)
    add_xray_unit_test(test_compress stdlib/test_compress.c)
endif()
add_xray_unit_test(test_xml_node stdlib/test_xml_node.c)

add_test(NAME test_native_declaration_schema
    COMMAND ${XRAY_PYTHON} ${PROJECT_SOURCE_DIR}/tests/unit/frontend/test_native_declaration_schema.py)
set_tests_properties(test_native_declaration_schema PROPERTIES LABELS "stdlib;metadata")
add_test(
    NAME test_stdlib_generators_content_stable
    COMMAND ${XRAY_PYTHON}
            ${CMAKE_CURRENT_LIST_DIR}/stdlib/test_stdlib_generators_content_stable.py
            --cc ${CMAKE_C_COMPILER}
)
set_tests_properties(test_stdlib_generators_content_stable PROPERTIES
    LABELS "stdlib;metadata;tooling"
)
# api/ — Public API defense tests
add_test(NAME test_api_inventory COMMAND ${XRAY_PYTHON} -B -X utf8 -m unittest discover
    -s "${CMAKE_CURRENT_LIST_DIR}/api" -p "test_api_inventory_*.py")
set_tests_properties(test_api_inventory PROPERTIES LABELS "metadata;tooling")
add_test(
    NAME test_param_mode_tooling_display
    COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_LIST_DIR}/api/test_param_mode_tooling_display.py
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
)
set_tests_properties(test_param_mode_tooling_display PROPERTIES
    LABELS "metadata;tooling;lsp;mcp"
)
add_test(NAME test_native_package_source_contract
    COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_LIST_DIR}/api/test_native_package_source_contract.py
            $<TARGET_FILE:xray>)
set_tests_properties(test_native_package_source_contract PROPERTIES TIMEOUT 120)
add_test(NAME test_native_package_vm_authority
    COMMAND ${XRAY_PYTHON} -B ${CMAKE_CURRENT_LIST_DIR}/api/test_native_package_vm_authority.py
            $<TARGET_FILE:xray> ${XRAY_HOST_TARGET_ABI} $<TARGET_FILE:test_rbc_package_bindings>)
set_tests_properties(test_native_package_vm_authority PROPERTIES
    LABELS "vm" TIMEOUT 120)
if(XRAY_HOST_TARGET_ABI STREQUAL "x86_64-windows-msvc" AND CMAKE_C_COMPILER_ID STREQUAL "MSVC"
        AND NOT (ENABLE_ASAN OR ENABLE_UBSAN OR ENABLE_SANITIZERS))
    add_test(NAME test_native_package_msvc_products
        COMMAND ${XRAY_PYTHON} -B ${CMAKE_CURRENT_LIST_DIR}/api/test_native_package_vm_authority.py
                $<TARGET_FILE:xray> --msvc-products)
    set_tests_properties(test_native_package_msvc_products PROPERTIES
        LABELS "aot;vm" TIMEOUT 120)
endif()
add_test(NAME test_native_package_aot
    COMMAND ${XRAY_PYTHON} -B ${CMAKE_CURRENT_LIST_DIR}/api/test_native_package_aot.py
            $<TARGET_FILE:xray>)
set_tests_properties(test_native_package_aot PROPERTIES
    LABELS "aot;generated-c" TIMEOUT 180)

# lsp/ — Language Server Protocol
xray_c_test(test_lsp_json lsp/test_lsp_json.c ${PROJECT_SOURCE_DIR}/src/base/xjson.c
    ${PROJECT_SOURCE_DIR}/src/base/xutf8.c)

xray_c_test(test_lsp_stdlib lsp/test_lsp_stdlib.c ${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_stdlib.c
    INCLUDE ${PROJECT_SOURCE_DIR}/src/app/lsp)
add_test(NAME test_lsp_stdlib_generator COMMAND ${XRAY_PYTHON} -B -X utf8
    ${CMAKE_CURRENT_LIST_DIR}/lsp/test_gen_stdlib_types.py)
set_tests_properties(test_lsp_stdlib_generator PROPERTIES LABELS "lsp;metadata" TIMEOUT 120)

# mcp/ — MCP protocol, tools, resources, prompts
if(XR_BUILD_MCP)
    include(mcp/knowledge.cmake)
    include(mcp/source_tools.cmake)

    xray_c_test(test_mcp_transport mcp/test_mcp_transport.c
        ${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_transport_stdio.c INCLUDE ${PROJECT_SOURCE_DIR}/src/app/mcp)

    xray_c_test(test_mcp_protocol mcp/test_mcp_protocol.c LINK xray_mcp LABELS "mcp"
        PROPERTIES ENVIRONMENT "XRAY_STDLIB_PATH=${PROJECT_SOURCE_DIR}/stdlib")
    add_test(NAME test_mcp_knowledge_generation
        COMMAND ${XRAY_PYTHON}
            ${PROJECT_SOURCE_DIR}/tests/unit/mcp/test_knowledge_generation.py
            --root ${PROJECT_SOURCE_DIR}
            --xray $<TARGET_FILE:xray>
    )
    set_tests_properties(test_mcp_knowledge_generation
        PROPERTIES LABELS "mcp" ENVIRONMENT "XRAY_STDLIB_PATH=${PROJECT_SOURCE_DIR}/stdlib")
endif()

# cli/ — CLI spec, parser, dispatch, help
add_test(NAME test_program_native_entropy_cli
    COMMAND ${XRAY_PYTHON} ${PROJECT_SOURCE_DIR}/tests/cli/test_program_native_entropy.py
            --xray $<TARGET_FILE:xray>)
set_tests_properties(test_program_native_entropy_cli PROPERTIES
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    LABELS "native"
    TIMEOUT 600 COST 180)

xray_c_test(test_cli_spec cli/test_cli_spec.c ${PROJECT_SOURCE_DIR}/src/app/cli/xcli_spec.c
    ${PROJECT_SOURCE_DIR}/src/app/cli/xcli_parser.c ${PROJECT_SOURCE_DIR}/src/app/cli/xcli_help.c
    ${PROJECT_SOURCE_DIR}/src/app/cli/xcli_diag.c ${PROJECT_SOURCE_DIR}/src/app/cli/xcli_output.c
    INCLUDE ${PROJECT_SOURCE_DIR}/src/app/cli)
if(WIN32)
    target_sources(test_cli_spec PRIVATE
        ${PROJECT_SOURCE_DIR}/src/os/win/fd_win.c
        ${PROJECT_SOURCE_DIR}/src/os/win/time_win.c)
else()
    target_sources(test_cli_spec PRIVATE
        ${PROJECT_SOURCE_DIR}/src/os/unix/fd_unix.c
        ${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c)
endif()
add_xray_unit_test(test_pe_scalar cli/test_pe_scalar.c ${PROJECT_SOURCE_DIR}/src/app/cli/xcli_pe_scalar.c)

include(cli/toolchain_process_owned.cmake)
include(cli/toolchain_algorithms.cmake)
if(WIN32)
    add_subdirectory(cli/dependency_facts)
endif()

add_test(NAME xray_test_report COMMAND ${XRAY_PYTHON} -B -X utf8
    ${CMAKE_CURRENT_LIST_DIR}/cli/test_harness_report_oracle.py $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/tests/test_harness)
set_tests_properties(xray_test_report PROPERTIES TIMEOUT 120)

# Include every test, even when new declarations are appended later.
cmake_language(DEFER CALL xray_prepend_windows_asan_runtime_to_directory_tests)

xray_c_test(test_xir_channel_endpoints xir/test_xir_channel_endpoints.c LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_xir_atomic_source_admission_owner xir/test_xir_atomic_source_admission_owner.c
    LINK xray_xir_source DEFINE XR_ATOMIC_STDLIB="${PROJECT_SOURCE_DIR}/stdlib"
    LABELS "metadata" TIMEOUT 300)
add_dependencies(test_xir_atomic_source_admission_owner gen-xir-core-source gen-stdlib-embedded-sources)
# Governed logical-source graph inclusion and ordinary edge ownership.
xray_c_test(test_module_graph_logical_source module/test_module_graph_logical_source.c LINK xray_xir_source
    TIMEOUT 120)
xray_c_test(test_xir_channel_select xir/test_xir_channel_select.c LINK xray_xir xray_native_runtime
    LABELS "runtime" TIMEOUT 120)

xray_c_test(test_xir_select_arm_types xir/test_xir_select_arm_types.c LINK xray_xir_source TIMEOUT 120)

xray_c_test(test_xir_scope_syntax frontend/test_scope_syntax.c NAME xir_scope_syntax
    LINK xray_frontend_format TIMEOUT 120)

xray_c_test(test_xir_byte_array_value xir/test_xir_byte_array_value.c LINK xray_xir_scalar TIMEOUT 120)
include(xir/root_effects.cmake)
xray_c_test(test_xir_callable_bounds xir/test_xir_callable_bounds.c
    LINK xray_xir LABELS "metadata" TIMEOUT 180)
include(xir/owned_string_source_resources.cmake)
# Canonical typed-error edges retain complete facts and owned failure cleanup.
xray_c_test(test_xir_error_edge_snapshot xir/test_xir_error_edge_snapshot.c LINK xray_xir
    LABELS "metadata" TIMEOUT 300)
include(xir/root_parameters.cmake)

xray_c_test(test_lsp_document_store xir/test_lsp_document_store.c LINK xray_lsp_document_open
    LABELS "lsp" TIMEOUT 120)
include(xir/lsp_source_owners.cmake)
add_test(NAME test_cli_source_dependencies COMMAND ${XRAY_PYTHON} -X utf8
    ${CMAKE_CURRENT_SOURCE_DIR}/xir/run_cli_dependencies.py
    $<TARGET_FILE:xray> ${PROJECT_SOURCE_DIR}/stdlib)
set_tests_properties(test_cli_source_dependencies PROPERTIES TIMEOUT 120)

xray_c_test(test_cli_dependency_output xir/test_cli_dependency_output.c LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_json_parse_error_owner xir/json_parse_error/owner.c
    LINK xray_xir_source DEFINE XR_JSON_STDLIB_ROOT="${PROJECT_SOURCE_DIR}/stdlib"
    LABELS "stdlib" TIMEOUT 120)
include(module/json_dependencies.cmake)
xray_c_test(test_xir_owned_instruction_inventory
    ${CMAKE_CURRENT_SOURCE_DIR}/xir/test_xir_owned_instruction_inventory.c TIMEOUT 120 PROCESSORS 1)
xray_c_test(test_xir_move_values xir/test_xir_move_values.c LINK xray_xir_scalar
    TIMEOUT 120)
# Independent physical CFG initialization regression for the compiler core.
xray_c_test(test_xir_cfg_storage ${CMAKE_CURRENT_SOURCE_DIR}/xir/test_xir_cfg_storage.c LINK xray_xir_admission
    TIMEOUT 120)
# Literal normal/fault dominance and bounded local scheduling controls.
xray_c_test(test_xir_cfg_dominance_order ${CMAKE_CURRENT_SOURCE_DIR}/xir/test_xir_cfg_dominance_order.c
    LINK xray_xir_admission TIMEOUT 120)
# Long vectors and literal call order provide independent specialization keys.
xray_c_test(test_xir_specialize_key_controls ${CMAKE_CURRENT_SOURCE_DIR}/xir/test_xir_specialize_key_controls.c
    LINK xray_xir_source TIMEOUT 300)

# Component tests consume the actual private implementation and an independent oracle.
xray_c_test(test_xir_specialize_index ${CMAKE_CURRENT_SOURCE_DIR}/xir/test_xir_specialize_index.c
    LINK xray_xir_admission TIMEOUT 300)

xray_c_test(test_xir_specialize_scale ${CMAKE_CURRENT_SOURCE_DIR}/xir/test_xir_specialize_scale.c LINK xray_xir
    LABELS "performance" TIMEOUT 300)

# Actual receiving bodies and Source run under synchronous borrowed controls.

add_subdirectory(xir/p10_reference)
xray_c_test(test_xir_ctfe_cleanup xir/ctfe_cleanup/test_ctfe_cleanup.c LINK xray_xir_source
    DEFINE XR_CTFE_CLEANUP_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/xir/ctfe_cleanup/cleanup_owned.xr"
    XR_CTFE_CLEANUP_ORIGINAL="${CMAKE_CURRENT_SOURCE_DIR}/xir/ctfe_cleanup/panic_cleanup.xr"
    XR_CTFE_CLEANUP_FAULTS="${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/comptime_faults"
    XR_CTFE_CLEANUP_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" TIMEOUT 120)
if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND ENABLE_ASAN AND ENABLE_UBSAN)
    set_tests_properties(test_xir_ctfe_cleanup PROPERTIES COST 653)
endif()
xray_c_test(test_xir_typed_numeric_literal xir/typed_literal/test_literal.c NAME xir_typed_numeric_literal
    LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_xir_typed_contextual_conversion xir/typed_conversion/test_conversion.c NAME xir_typed_contextual_conversion
    LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_xir_typed_binary xir/typed_binary/test_binary.c NAME xir_typed_binary LINK xray_xir_source TIMEOUT 120)
add_subdirectory(xir/typed_conditional)
add_subdirectory(xir/typed_unary)
add_subdirectory(xir/typed_boolean)
add_subdirectory(xir/typed_cast)
add_subdirectory(xir/typed_nullable)
add_subdirectory(xir/typed_body)
add_subdirectory(hir/tree)
xray_c_test(test_source_global_callable xir/global_callable/test_global_callable.c NAME source_global_callable
    LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_suspend_type_syntax frontend/suspend_type/test_suspend_type.c NAME suspend_type_syntax
    LINK xray_compiler_parser TIMEOUT 120)

xray_c_test(test_lsp_document_position xir/lsp_document_position.c LINK xray_lsp_document_open
    INCLUDE ${PROJECT_SOURCE_DIR}/tests/unit/xir LABELS "lsp" TIMEOUT 120)
xray_c_test(test_lsp_import_observations xir/lsp_imports/test_imports.c
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_imports.c" INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir"
    LINK xray_lsp_source_syntax LABELS "lsp;metadata" TIMEOUT 120)
add_library(test_lsp_implementation_tu OBJECT "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_call_hierarchy.c")
target_link_libraries(test_lsp_implementation_tu PRIVATE xray_lsp_source_workspace)
xray_strict_warnings(test_lsp_implementation_tu)
xray_c_test(test_lsp_source_alias_spans xir/lsp_alias_spans/test_alias_spans.c
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_index.c" INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir"
    LINK xray_lsp_source_syntax LABELS "lsp;metadata" TIMEOUT 120)
add_executable(test_lsp_json_clone xir/lsp_json_clone/test_clone.c
    xir/lsp_json_clone/test_allocator.c xir/lsp_json_clone/json_owner.c
    "${PROJECT_SOURCE_DIR}/src/base/xutf8.c")
target_include_directories(test_lsp_json_clone PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/src/base")
target_compile_features(test_lsp_json_clone PRIVATE c_std_11)
xray_strict_warnings(test_lsp_json_clone)

add_test(NAME test_lsp_json_clone COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/xir/lsp_json_clone/test_clone.py" "$<TARGET_FILE:test_lsp_json_clone>")
set_tests_properties(test_lsp_json_clone PROPERTIES TIMEOUT 120 LABELS "lsp")
if(NOT TARGET test_lsp_json)
    xray_c_test(test_lsp_json "${PROJECT_SOURCE_DIR}/tests/unit/lsp/test_lsp_json.c"
        "${PROJECT_SOURCE_DIR}/src/base/xjson.c" "${PROJECT_SOURCE_DIR}/src/base/xutf8.c"
        INCLUDE "${PROJECT_SOURCE_DIR}/src/runtime/object" TIMEOUT 120)
endif()
xray_c_test(test_lsp_source_params xir/lsp_hierarchy_task/test_params.c
    INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir" LINK xray_lsp_hierarchy_handlers LABELS "lsp" TIMEOUT 120)
include(xir/lsp_call_syntax/CMakeLists.txt)
xray_c_test(test_lsp_envelope xir/lsp_envelope/test_envelope.c
    "${PROJECT_SOURCE_DIR}/src/base/xutf8.c" INCLUDE "${PROJECT_SOURCE_DIR}/src/app/lsp"
    LABELS "lsp" TIMEOUT 120)
include(xir/lsp_json_decode/CMakeLists.txt)
xray_c_test(test_lsp_selection xir/lsp_selection/test_selection.c
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_selection.c"
    INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir" LINK xray_lsp_source_syntax
    LABELS "lsp;metadata" TIMEOUT 120)
xray_c_test(test_lsp_format_owner xir/lsp_format/test_format.c
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_format.c" INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir"
    LINK xray_lsp_source_syntax xray_frontend_format LABELS "lsp;metadata" TIMEOUT 120)
xray_c_test(test_lsp_source_on_type xir/lsp_on_type/test_on_type.c
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_on_type.c" "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_on_type.c"
    INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir" LINK xray_lsp_hierarchy_handlers
    LABELS "lsp;metadata" TIMEOUT 120)
if(WIN32)
    target_link_libraries(test_lsp_source_on_type PRIVATE bcrypt)
endif()
xray_c_test(test_lsp_source_index_store xir/lsp_source_index_store/test_index_store.c
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_index.c"
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_index_store.c" LINK xray_lsp_source_syntax
    LABELS "lsp;metadata" TIMEOUT 120)
include(xir/lsp_completion_resolve/CMakeLists.txt)
include(xir/lsp_completion_resolve_errors/CMakeLists.txt)
include(xir/lsp_enum_payload/CMakeLists.txt)

if(WIN32)
    add_test(NAME test_xir_materialization_construction_interface COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/xir/p11_materialization/verify_construction_interface.py" --archive "$<TARGET_FILE:xray_xir_admission>" --header "${PROJECT_SOURCE_DIR}/src/xir/xxir_construction.h")
    set_tests_properties(test_xir_materialization_construction_interface PROPERTIES TIMEOUT 120)
endif()
xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
xray_c_test(test_parameter_names xir/parameter_names/test_parameter_names.c NAME parameter_names_owner LINK xray_xir_source
    DEFINE NAMESPACE_LIBRARY_ROOT="${CMAKE_CURRENT_BINARY_DIR}" TIMEOUT 120)
xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
xray_c_test(test_enum_key_source xir/enum_key_domain/test_enum_key_source.c NAME enum_key_source_control LINK xray_xir_source
    TIMEOUT 120)
xray_c_test(test_several_mistakes xir/several_mistakes/test_several_mistakes.c NAME several_mistakes_control LINK xray_xir_source
    TIMEOUT 120)
xray_c_test(test_inferred_rounds xir/inferred_rounds/test_inferred_rounds.c NAME inferred_function_type_rounds
    LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_xir_data_union xir/data_union/test_data_union.c LINK xray_xir_source TIMEOUT 180)
xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
add_subdirectory(xir/hashable_witness)
xray_c_test(test_xir_json_domain xir/json_domain/test_json_domain.c LINK xray_xir_source
    DEFINE JSON_LIBRARY_ROOT="${CMAKE_CURRENT_BINARY_DIR}" TIMEOUT 600)
xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
add_executable(test_lsp_named_arguments xir/lsp_named_arguments/test_named_arguments.c)
target_include_directories(test_lsp_named_arguments PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/xir")
target_link_libraries(test_lsp_named_arguments PRIVATE xray_lsp_document_open)
target_compile_features(test_lsp_named_arguments PRIVATE c_std_11)
if(WIN32)
    target_link_libraries(test_lsp_named_arguments PRIVATE bcrypt)
endif()
xray_strict_warnings(test_lsp_named_arguments)
add_test(NAME test_lsp_named_arguments COMMAND "${XRAY_PYTHON}" -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/xir/lsp_named_arguments/test_named_arguments.py" "$<TARGET_FILE:test_lsp_named_arguments>"
    "${PROJECT_SOURCE_DIR}/stdlib")
set_tests_properties(test_lsp_named_arguments PROPERTIES TIMEOUT 120 LABELS "lsp")
xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
xray_c_test(test_override_calls xir/override_calls/test_override_calls.c NAME override_call_check_cost LINK xray_xir_source
    TIMEOUT 120)
# Twice this size took minutes when each call compared all targets with one another.
# Register independent legacy controls without replacing product-owned tests.
# Ordinary source classes retain the language receiver contract.
add_executable(test_stdlib_class_receivers ${CMAKE_CURRENT_SOURCE_DIR}/stdlib/test_stdlib_class_receivers.c)
target_link_libraries(test_stdlib_class_receivers PRIVATE xray_xir_source)
target_include_directories(test_stdlib_class_receivers PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/include)
set_target_properties(test_stdlib_class_receivers PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
xray_strict_warnings(test_stdlib_class_receivers)
add_test(NAME test_stdlib_class_receivers
    COMMAND ${XRAY_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/stdlib/check_class_receivers.py
        --binary $<TARGET_FILE:test_stdlib_class_receivers> --root ${PROJECT_SOURCE_DIR})
set_tests_properties(test_stdlib_class_receivers PROPERTIES
    TIMEOUT 120 LABELS "stdlib")
xray_c_test(test_xir_buffer_slice xir/test_xir_buffer_slice.c NAME xir_buffer_slice
    LINK xray_xir_scalar xray_compile_resources TIMEOUT 120)

xray_c_test(test_xir_buffer_slice_fault xir/test_xir_buffer_slice.c xir/xir_buffer_slice_probe.c
    NAME xir_buffer_slice_fault LINK xray_xir_scalar xray_compile_resources DEFINE XR_BUFFER_SLICE_FAULT=1
    TIMEOUT 120)
xray_c_test(test_xir_never_type xir/test_xir_never_type.c LINK xray_xir_source xray_xir_scalar
    DEFINE XR_SOURCE_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" LABELS "metadata")
include(base/independent_tests.cmake)
