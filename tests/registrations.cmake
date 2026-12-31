# Registers every test of the tree. The root list includes this file, so the
# tests here share the root directory's scope.
#
# A program whose result can be stated belongs in a catalogue (tests/programs),
# not in a script of its own.

# Generated C clients link the same instrumented archive as the CLI.
# Standalone UBSan on Windows also needs its explicit runtime library.
set(XRAY_NATIVE_TEST_SANITIZERS)
if(ENABLE_ASAN OR ENABLE_SANITIZERS)
    list(APPEND XRAY_NATIVE_TEST_SANITIZERS --asan)
endif()
if(ENABLE_UBSAN OR ENABLE_SANITIZERS)
    list(APPEND XRAY_NATIVE_TEST_SANITIZERS --ubsan)
    if(DEFINED _XRAY_WINDOWS_UBSAN_RUNTIME AND NOT (ENABLE_ASAN OR ENABLE_SANITIZERS))
        list(APPEND XRAY_NATIVE_TEST_SANITIZERS --ubsan-runtime "${_XRAY_WINDOWS_UBSAN_RUNTIME}")
    endif()
endif()

# Every C test compiles without a warning. On MSVC the conversions between widths
# and signs stay out: product sources that a test compiles again have them too.
function(xray_strict_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W3 /WX /wd4018 /wd4244 /wd4267 /utf-8)
        if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(${target} PRIVATE /experimental:c11atomics)
        endif()
    else()
        # GCC follows inlined calls into branches that their arguments rule out, and
        # reports accesses there.
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
            $<$<C_COMPILER_ID:GNU>:-Wno-array-bounds>)
    endif()
endfunction()

# xray_c_test(NAME SOURCE ... [NAME test-name] [ARGS ...] [INCLUDE ...] [LINK ...]
#             [DEFINE ...] [LABELS "label;label"] [TIMEOUT s] [PROCESSORS n]
#             [SERIAL] [PROPERTIES key value ...])
# builds one C program and runs it. Headers of src, include and the generated
# folder are found without INCLUDE.
function(xray_c_test target)
    cmake_parse_arguments(PARSE_ARGV 1 T "SERIAL" "NAME;LABELS;TIMEOUT;PROCESSORS" "ARGS;INCLUDE;LINK;DEFINE;PROPERTIES")
    if(NOT T_NAME)
        set(T_NAME ${target})
    endif()
    if(NOT T_TIMEOUT)
        set(T_TIMEOUT 120)
    endif()
    add_executable(${target} ${T_UNPARSED_ARGUMENTS})
    target_include_directories(${target} PRIVATE ${T_INCLUDE} ${XRAY_COMMON_INCLUDES} "${PROJECT_BINARY_DIR}/generated")
    target_link_libraries(${target} PRIVATE ${T_LINK})
    target_compile_definitions(${target} PRIVATE ${T_DEFINE})
    xray_strict_warnings(${target})
    add_test(NAME ${T_NAME} COMMAND ${target} ${T_ARGS})
    set_tests_properties(${T_NAME} PROPERTIES TIMEOUT ${T_TIMEOUT})
    if(T_LABELS)
        set_tests_properties(${T_NAME} PROPERTIES LABELS "${T_LABELS}")
    endif()
    if(T_PROCESSORS)
        set_tests_properties(${T_NAME} PROPERTIES PROCESSORS ${T_PROCESSORS})
    endif()
    if(T_SERIAL)
        set_tests_properties(${T_NAME} PROPERTIES RUN_SERIAL TRUE)
    endif()
    if(T_PROPERTIES)
        set_tests_properties(${T_NAME} PROPERTIES ${T_PROPERTIES})
    endif()
endfunction()

# xray_script_test(NAME "" SCRIPT [ARGS ...] [ENVIRONMENT ...]
#                  [TIMEOUT s] [PROCESSORS n] [SKIP_RETURN_CODE n])
# runs a Python script of the repository from the repository root.
function(xray_script_test name labels script)
    cmake_parse_arguments(T "" "TIMEOUT;PROCESSORS;SKIP_RETURN_CODE" "ARGS;ENVIRONMENT" ${ARGN})
    if(T_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "${name}: unknown arguments ${T_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT T_TIMEOUT)
        set(T_TIMEOUT 120)
    endif()
    if(NOT T_PROCESSORS)
        set(T_PROCESSORS 1)
    endif()
    add_test(NAME ${name} COMMAND ${XRAY_PYTHON} -B -X utf8 ${script} ${T_ARGS} WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    set_tests_properties(${name} PROPERTIES LABELS "${labels}" TIMEOUT ${T_TIMEOUT} PROCESSORS ${T_PROCESSORS})
    if(T_SKIP_RETURN_CODE)
        set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE ${T_SKIP_RETURN_CODE})
    endif()
    if(T_ENVIRONMENT)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT "${T_ENVIRONMENT}")
    endif()
endfunction()

include(ProcessorCount)
ProcessorCount(XRAY_HOST_PROCESSOR_COUNT)
if(NOT XRAY_HOST_PROCESSOR_COUNT OR XRAY_HOST_PROCESSOR_COUNT LESS 1)
    set(XRAY_HOST_PROCESSOR_COUNT 8)
endif()
set(XRAY_CTEST_DIFF_JOBS 16)
if(XRAY_HOST_PROCESSOR_COUNT LESS XRAY_CTEST_DIFF_JOBS)
    set(XRAY_CTEST_DIFF_JOBS ${XRAY_HOST_PROCESSOR_COUNT})
endif()
set(XRAY_CTEST_DIFF_PROCESSORS ${XRAY_CTEST_DIFF_JOBS})

# The symbol table reader of the tests that look into the native runtime.
if(CMAKE_NM)
    set(XRAY_RUNTIME_SYMBOL_READER "${CMAKE_NM}")
else()
    find_program(XRAY_RUNTIME_SYMBOL_READER NAMES llvm-nm nm HINTS "$ENV{ProgramFiles}/LLVM/bin" REQUIRED)
endif()

add_subdirectory(tests/lir)
add_subdirectory(tests/native_runtime)
include("${PROJECT_SOURCE_DIR}/tests/vm/register_vm.cmake")
target_link_libraries(test_register_vm PRIVATE xray_lir_bytecode)
include("${PROJECT_SOURCE_DIR}/bench/native/native_bench.cmake")
include("${PROJECT_SOURCE_DIR}/tests/programs/program_cases.cmake")
include("${PROJECT_SOURCE_DIR}/tests/cli/lir_commands.cmake")
add_subdirectory(tests/unit)

# The test functions of the language and the standard library.
add_test(NAME regression_corpus
    COMMAND $<TARGET_FILE:xray> test -j 4 tests/regression demos/07-advanced/testing.xr
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
set_tests_properties(regression_corpus PROPERTIES LABELS "vm" TIMEOUT 600 PROCESSORS 4)

# Test tools and rules of the tree.
add_test(NAME test_library COMMAND ${XRAY_PYTHON} -X utf8 -m unittest discover -s ${PROJECT_SOURCE_DIR}/tests/lib/tests)
set_tests_properties(test_library PROPERTIES LABELS "tooling" TIMEOUT 120)
xray_script_test(current_build_verifier "tooling" tests/tools/test_verify_current_build.py)
xray_script_test(platform_sources "tooling" tests/tools/test_platform_sources.py)
xray_script_test(child_process_cleanup "tooling" tests/tools/test_xray_process.py)
xray_script_test(commit_message_rules "tooling" scripts/check_commit_messages.py ARGS --self-test)
xray_script_test(affected_tests_selector "tooling" tests/tools/test_affected_tests.py
    ENVIRONMENT "XRAY_AFFECTED_TESTS_BUILD=${CMAKE_BINARY_DIR}")
xray_script_test(check_architecture "meta" scripts/check_architecture.py ARGS --root ${CMAKE_SOURCE_DIR})
xray_script_test(borrowed_pointers "meta" scripts/check_borrowed_pointers.py)
xray_script_test(subprocess_text_boundaries "meta" scripts/check_subprocess_text_boundaries.py
    ARGS --root ${CMAKE_SOURCE_DIR})
xray_script_test(subprocess_text_boundaries_injection "meta" scripts/check_subprocess_text_boundaries.py
    ARGS --self-test)
xray_script_test(quarantine_table "meta;governance" scripts/check_quarantine.py ARGS --build ${CMAKE_BINARY_DIR})
xray_script_test(test_modules_are_used "meta;governance" scripts/check_test_modules.py)

# Generated files, the standard library and the specification.
xray_script_test(stdlib_lsp_stdlib_sync "stdlib;metadata;generated;lsp" scripts/gen_stdlib_types.py ARGS --check)
xray_script_test(check_unicode_generated "generator" scripts/check_unicode_generated.py)
xray_script_test(stdlib_embedded_generator_self_test "stdlib;generator" scripts/generate_stdlib_embedded.py
    ARGS --self-test --root ${CMAKE_SOURCE_DIR} ${XRAY_STDLIB_DEPENDENCY_ARGS} ${XRAY_STDLIB_SCRIPT_SOURCES})
xray_script_test(perf_family_manifest "performance;metadata" scripts/perf_family_benchmark.py
    ARGS check --root ${CMAKE_SOURCE_DIR})
xray_script_test(narrowing_rules_reconciliation "spec" scripts/check_narrowing_rules.py)
xray_script_test(api_inventory_docs_coverage "stdlib;metadata;docs" scripts/gen_api_inventory.py
    ARGS --root ${CMAKE_SOURCE_DIR} --check-docs)
xray_script_test(builtin_symbol_registry "meta" scripts/check_builtin_symbol_registry.py
    ARGS --root ${CMAKE_SOURCE_DIR})
xray_script_test(core_spec_registry "meta" ${CORESPECGEN} ARGS --root ${CMAKE_SOURCE_DIR} --check)
xray_script_test(core_spec_registry_self_test "meta" ${CORESPECGEN}
    ARGS --root ${CMAKE_SOURCE_DIR} --self-test)
xray_script_test(target_query_registry "meta" ${TARGETQUERYGEN}
    ARGS --root ${CMAKE_SOURCE_DIR})
xray_script_test(spec_source_authority "spec;docs" tests/meta/test_spec_sources.py)
xray_script_test(spec_source_generation "spec;docs" scripts/gen_language_docs.py
    ARGS --root ${CMAKE_SOURCE_DIR} --check --parity strict)
xray_script_test(spec_examples "spec;docs" scripts/check_spec_examples.py
    ARGS --xray $<TARGET_FILE:xray> --root ${CMAKE_SOURCE_DIR} TIMEOUT 300 PROCESSORS 4)
xray_script_test(spec_examples_self_test "spec;docs" tests/meta/test_spec_examples.py
    ARGS --xray $<TARGET_FILE:xray>)

# Refused programs and their messages.
xray_script_test(compile_error_tests "" tests/compile_errors/run_compile_error_tests.py
    PROCESSORS 2 ENVIRONMENT XRAY=$<TARGET_FILE:xray>)
xray_script_test(expected_format_self_test ""
        tests/compile_errors/test_expected_format.py)
xray_script_test(error_code_coverage "" tests/compile_errors/check_error_code_coverage.py)

# Random programs.
xray_script_test(random_program_diff "cross" tests/diff/fuzz_backend_diff.py
    ARGS --xray $<TARGET_FILE:xray> --seed 1 --count 300 --jobs ${XRAY_CTEST_DIFF_JOBS} TIMEOUT 600 PROCESSORS
        ${XRAY_CTEST_DIFF_PROCESSORS} ENVIRONMENT XRAY_TOOLCHAIN_PROBE_SCALE=4)
xray_script_test(random_program_diff_contract "cross" tests/diff/check_fuzz_backend_diff_contract.py)
# Values of random types under every comparison, against the rules worked out in the script
# and against Python tuples.
xray_script_test(random_comparisons "cross" tests/diff/random_comparisons.py
    ARGS --xray $<TARGET_FILE:xray> --seed 1 --count 60 --native 20 TIMEOUT 600
    ENVIRONMENT XRAY_TOOLCHAIN_PROBE_SCALE=4)
# Random callbacks, closures and stored functions. The script works out which of them wait.
xray_script_test(random_callbacks "cross" tests/diff/random_callbacks.py
    ARGS --xray $<TARGET_FILE:xray> --seed 1 --count 60 --native 6 --illegal 5 TIMEOUT 600
    ENVIRONMENT XRAY_TOOLCHAIN_PROBE_SCALE=4)

# Commands and products.
xray_script_test(install_public_surface "aot;link" tests/install/run_install_public_surface_tests.py
    ARGS --project-root ${CMAKE_SOURCE_DIR} --build-dir ${CMAKE_BINARY_DIR} --binary $<TARGET_FILE:xray> PROCESSORS 2)
xray_script_test(command_line "toolchain" tests/cli/run_command_line.py ARGS --xray $<TARGET_FILE:xray>)
xray_script_test(embedded_library "stdlib;vm;native" tests/cli/run_embedded_library.py
    ARGS --xray $<TARGET_FILE:xray>)
xray_script_test(package_lock "" tests/cli/run_package_lock.py ARGS --xray $<TARGET_FILE:xray>)
xray_script_test(canonical_program_test_cli "vm"
        tests/cli/run_program_test_entry_tests.py
    ARGS --xray $<TARGET_FILE:xray>)

xray_script_test(example_programs "docs" scripts/check_example_programs.py)
xray_script_test(http_server_demo "docs;vm;native" tests/cli/run_http_server_demo.py
    ARGS --compiler $<TARGET_FILE:xray>)
foreach(vectors gen_xir_decimal_vectors gen_xir_float_vectors gen_xir_float_arithmetic_vectors gen_xir_float_format_vectors)
    xray_script_test(${vectors}_check "generator" scripts/${vectors}.py ARGS --check)
endforeach()

if(XRAY_WINDOWS_ASAN_RUNTIME_DIR)
    xray_script_test(windows_asan_runtime_path "runtime" scripts/check_windows_asan_runtime.py
        ARGS --expected-dir ${XRAY_WINDOWS_ASAN_RUNTIME_DIR} --staged-dir ${CMAKE_BINARY_DIR}
            --staged-dir ${CMAKE_BINARY_DIR}/tests/unit)
endif()

# Ninja must learn from the MSVC compiler which headers a source reads.
if(CMAKE_HOST_WIN32 AND MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
    set(probe "${CMAKE_BINARY_DIR}/CMakeFiles/XrayShowIncludesRegression")
    file(MAKE_DIRECTORY "${probe}")
    file(WRITE "${probe}/leaf.h" "#define XRAY_SHOWINCLUDES_REGRESSION_VALUE 1\n")
    file(WRITE "${probe}/bridge.h" "#include \"leaf.h\"\n")
    file(WRITE "${probe}/probe.c"
        "#include \"bridge.h\"\nint xray_showincludes_regression(void) { return XRAY_SHOWINCLUDES_REGRESSION_VALUE; }\n")
    add_library(xray_msvc_showincludes_transitive_probe OBJECT EXCLUDE_FROM_ALL "${probe}/probe.c")
    target_include_directories(xray_msvc_showincludes_transitive_probe PRIVATE "${probe}")
    add_test(NAME msvc_ninja_showincludes_dependency_gate COMMAND ${CMAKE_COMMAND}
        -DXRAY_BUILD_DIR=${CMAKE_BINARY_DIR} -DXRAY_C_COMPILER=${CMAKE_C_COMPILER}
        -DXRAY_PROBE_TARGET=xray_msvc_showincludes_transitive_probe -DXRAY_PROBE_HEADER=${probe}/leaf.h
        -DXRAY_PROBE_OBJECT_DIR=${CMAKE_BINARY_DIR}/CMakeFiles/xray_msvc_showincludes_transitive_probe.dir
        -P ${PROJECT_SOURCE_DIR}/tests/cmake/test_msvc_ninja_showincludes.cmake)
    # It starts Ninja in this build tree.
    set_tests_properties(msvc_ninja_showincludes_dependency_gate PROPERTIES RUN_SERIAL TRUE TIMEOUT 120)
endif()

# Tests of this directory and of tests/unit have different directory scopes;
# each scope gives its own tests the compiler's sanitizer runtime.
xray_prepend_windows_asan_runtime_to_directory_tests()
