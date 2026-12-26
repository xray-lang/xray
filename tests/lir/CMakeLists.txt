add_executable(test_lir_core test_lir_core.c)
add_executable(test_lir_assertion test_lir_assertion.c)
target_link_libraries(test_lir_assertion PRIVATE xray_lir_bytecode)
add_test(NAME lir_assertion COMMAND test_lir_assertion)
set_tests_properties(lir_assertion PROPERTIES LABELS "unit;lir;vm;ownership" TIMEOUT 30)
add_executable(test_lir_state test_lir_state.c)
add_executable(test_lir_state_projection test_lir_state_projection.c)
target_link_libraries(test_lir_state_projection PRIVATE xray_lir_value_layout)
add_test(NAME lir_state_projection COMMAND test_lir_state_projection)
set_tests_properties(lir_state_projection PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
add_executable(test_lir_value_layout test_lir_value_layout.c)
add_executable(test_lir_binding_homes test_lir_binding_homes.c)
target_link_libraries(test_lir_binding_homes PRIVATE xray_lir_value_layout)
add_test(NAME lir_binding_homes COMMAND test_lir_binding_homes)
set_tests_properties(lir_binding_homes PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
target_link_libraries(test_lir_value_layout PRIVATE xray_lir_value_layout)
add_test(NAME lir_value_layout COMMAND test_lir_value_layout)
set_tests_properties(lir_value_layout PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
add_executable(test_lir_value_image test_lir_value_image.c)
target_link_libraries(test_lir_value_image PRIVATE xray_lir_value_layout)
add_test(NAME lir_value_image COMMAND test_lir_value_image)
set_tests_properties(lir_value_image PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
add_executable(test_lir_array test_lir_array.c)
add_executable(test_lir_array_faults test_lir_array_faults.c)
add_executable(test_lir_array_hold test_lir_array_hold.c)
add_executable(test_lir_consumed test_lir_consumed.c)
add_executable(test_lir_ownership test_lir_ownership.c)
add_executable(test_lir_ownership_faults test_lir_ownership_faults.c)
target_link_libraries(test_lir_ownership PRIVATE xray_lir_value_layout)
target_link_libraries(test_lir_ownership_faults PRIVATE xray_lir_value_layout)
target_link_libraries(test_lir_array PRIVATE xray_lir_c xray_lir_bytecode)
target_link_libraries(test_lir_array_faults PRIVATE xray_lir)
target_link_libraries(test_lir_array_hold PRIVATE xray_lir)
target_link_libraries(test_lir_consumed PRIVATE xray_lir)
target_link_libraries(test_lir_state PRIVATE xray_lir)
add_executable(test_lir_carriers test_lir_carriers.c)
target_link_libraries(test_lir_carriers PRIVATE xray_lir_c xray_lir_bytecode)
add_executable(test_lir_callable_bytecode test_lir_callable_bytecode.c)
target_link_libraries(test_lir_callable_bytecode PRIVATE xray_lir_bytecode)
add_test(NAME lir_callable_bytecode COMMAND test_lir_callable_bytecode)
set_tests_properties(lir_callable_bytecode PROPERTIES LABELS "unit;lir;vm" TIMEOUT 30)
add_executable(test_lir_inline test_lir_inline.c)
target_link_libraries(test_lir_inline PRIVATE xray_lir_c xray_lir_bytecode)
add_dependencies(test_lir_inline xray_native_runtime)
add_executable(test_lir_inline_faults test_lir_inline_faults.c)
target_link_libraries(test_lir_inline_faults PRIVATE xray_lir)
add_executable(test_lir_sccp test_lir_sccp.c)
target_link_libraries(test_lir_sccp PRIVATE xray_lir_c xray_lir_bytecode)
add_dependencies(test_lir_sccp xray_native_runtime)
add_executable(test_lir_sccp_faults test_lir_sccp_faults.c)
target_link_libraries(test_lir_sccp_faults PRIVATE xray_lir)
add_executable(test_lir_rebuild test_lir_rebuild.c)
target_link_libraries(test_lir_rebuild PRIVATE xray_lir_c xray_lir_bytecode)
add_executable(test_lir_rebuild_faults test_lir_rebuild_faults.c)
target_link_libraries(test_lir_rebuild_faults PRIVATE xray_lir)
add_executable(test_lir_owner_elide test_lir_owner_elide.c)
target_link_libraries(test_lir_owner_elide PRIVATE xray_lir xray_lir_bytecode)
add_executable(test_lir_c test_lir_c.c)
add_executable(test_lir_c_value_types test_lir_c_value_types.c)
target_link_libraries(test_lir_c_value_types PRIVATE xray_lir_c)
add_executable(test_lir_c_value_transfers test_lir_c_value_transfers.c)
target_link_libraries(test_lir_c_value_transfers PRIVATE xray_lir_c)
target_link_libraries(test_lir_c PRIVATE xray_lir_c)
add_dependencies(test_lir_c xray_native_runtime)
add_executable(lir_c_run lir_c_run.c)
target_link_libraries(lir_c_run PRIVATE xray_lir_c xray_lir_lower)
add_executable(lir_test_suite_vm lir_test_suite_vm.c)
target_link_libraries(lir_test_suite_vm PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(test_lir_test_deadline test_lir_test_deadline.c)
target_link_libraries(test_lir_test_deadline PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(lir_pipeline_eval lir_pipeline_eval.c)
target_link_libraries(lir_pipeline_eval PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(lir_catalog_root_driver lir_catalog_root_driver.c)
target_link_libraries(lir_catalog_root_driver PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(test_lir_written_library test_lir_written_library.c)
target_link_libraries(test_lir_written_library PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(lir_host_stat_control lir_host_stat_control.c)
target_link_libraries(lir_host_stat_control PRIVATE xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_dependencies(lir_host_stat_control xray)
add_executable(lir_host_remove_control lir_host_remove_control.c)
target_link_libraries(lir_host_remove_control PRIVATE xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_dependencies(lir_host_remove_control xray)
add_executable(test_lir_c_faults test_lir_c_faults.c "${PROJECT_SOURCE_DIR}/src/lir/xi_cgen_verify_output.c")
target_include_directories(test_lir_c_faults PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(test_lir_c_faults PRIVATE xray_lir_value_layout xray_compile_resources)
target_link_libraries(test_lir_core PRIVATE xray_lir xray_lir_bytecode)
add_executable(test_lir_source_input test_lir_source_input.c)
target_link_libraries(test_lir_source_input PRIVATE xray_xir_source)
add_executable(test_lir_net_tls_checked test_lir_net_tls_checked.c)
target_link_libraries(test_lir_net_tls_checked PRIVATE xray_xir_source)
add_executable(test_lir_lower test_lir_lower.c)
add_executable(test_lir_array_hold_source test_lir_array_hold_source.c)
target_link_libraries(test_lir_array_hold_source PRIVATE xray_lir_lower xray_lir_value_layout)
target_link_libraries(test_lir_lower PRIVATE xray_lir_lower xray_lir_value_layout xray_lir_bytecode)
add_executable(test_lir_lower_allocations test_lir_lower_allocations.c)
target_link_libraries(test_lir_lower_allocations PRIVATE xray_lir xray_xir_source)
add_executable(test_lir_lower_allocations_l3 test_lir_lower_allocations_l3.c)
target_link_libraries(test_lir_lower_allocations_l3 PRIVATE xray_lir xray_xir_source)
add_executable(test_lir_allocations test_lir_allocations.c
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_verify.c" "${PROJECT_SOURCE_DIR}/src/lir/xlir_scope_error.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_part.c")
add_executable(test_lir_allocations_l3 test_lir_allocations_l3.c
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_verify.c" "${PROJECT_SOURCE_DIR}/src/lir/xlir_scope_error.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_part.c")
add_executable(test_lir_block_facts_faults test_lir_block_facts_faults.c
    "${PROJECT_SOURCE_DIR}/src/lir/xlir.c" "${PROJECT_SOURCE_DIR}/src/lir/xlir_scope_error.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_part.c")
add_executable(test_lir_print test_lir_print.c)
target_link_libraries(test_lir_print PRIVATE xray_lir)
add_executable(test_lir_print_allocations test_lir_print_allocations.c)
target_link_libraries(test_lir_print_allocations PRIVATE xray_lir)
set(lir_math_archive_driver)
if(TARGET xray_stdlib_scalar_export AND XRAY_STDLIB_CHECKED_INTERFACE_C)
    set(lir_math_archive_driver test_lir_math_archive)
    add_executable(test_lir_math_archive test_lir_math_archive.c)
    target_link_libraries(test_lir_math_archive PRIVATE xray_cli_lir xray_lir_bytecode xray_stdlib_scalar_export)
    if(MINGW)
        target_link_options(test_lir_math_archive PRIVATE -municode)
    endif()
    add_dependencies(test_lir_c test_lir_math_archive)
endif()
foreach(target test_lir_assertion test_lir_binding_homes test_lir_callable_bytecode test_lir_carriers test_lir_inline test_lir_inline_faults test_lir_sccp test_lir_sccp_faults test_lir_rebuild test_lir_rebuild_faults test_lir_owner_elide lir_c_run lir_pipeline_eval test_lir_c test_lir_c_faults test_lir_core test_lir_source_input test_lir_lower test_lir_lower_allocations test_lir_lower_allocations_l3
        ${lir_math_archive_driver}
        test_lir_allocations test_lir_allocations_l3 test_lir_block_facts_faults test_lir_print test_lir_print_allocations test_lir_state test_lir_state_projection test_lir_value_layout test_lir_value_image test_lir_array test_lir_array_faults test_lir_array_hold test_lir_array_hold_source test_lir_consumed
        test_lir_ownership test_lir_ownership_faults test_lir_c_value_types test_lir_c_value_transfers lir_host_stat_control lir_host_remove_control lir_test_suite_vm test_lir_test_deadline lir_catalog_root_driver test_lir_written_library test_lir_net_tls_checked)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(${target} PRIVATE c_std_11)
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
        if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(${target} PRIVATE /experimental:c11atomics)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endforeach()
# These failure-injection units compile the owning implementation directly.
foreach(target test_lir_allocations test_lir_allocations_l3 test_lir_block_facts_faults test_lir_array_faults test_lir_rebuild_faults)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/include")
endforeach()
foreach(target test_lir_allocations test_lir_allocations_l3 test_lir_block_facts_faults)
    target_link_libraries(${target} PRIVATE xray_native_registry)
endforeach()
add_test(NAME test_lir_core COMMAND test_lir_core)
add_test(NAME test_lir_state COMMAND test_lir_state)
add_test(NAME test_lir_array COMMAND test_lir_array)
add_test(NAME test_lir_array_faults COMMAND test_lir_array_faults)
add_test(NAME test_lir_array_hold COMMAND test_lir_array_hold)
add_test(NAME test_lir_consumed COMMAND test_lir_consumed)
add_test(NAME test_lir_array_hold_source COMMAND test_lir_array_hold_source)
add_test(NAME test_lir_ownership COMMAND test_lir_ownership)
add_test(NAME test_lir_ownership_faults COMMAND test_lir_ownership_faults)
set_tests_properties(test_lir_ownership test_lir_ownership_faults PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
set_tests_properties(test_lir_array test_lir_array_faults test_lir_array_hold test_lir_array_hold_source test_lir_consumed PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
add_test(NAME test_lir_carriers COMMAND test_lir_carriers)
add_test(NAME test_lir_inline COMMAND test_lir_inline)
add_test(NAME test_lir_inline_faults COMMAND test_lir_inline_faults)
add_test(NAME test_lir_rebuild COMMAND test_lir_rebuild)
add_test(NAME test_lir_rebuild_faults COMMAND test_lir_rebuild_faults)
add_test(NAME test_lir_owner_elide COMMAND test_lir_owner_elide)
add_test(NAME test_lir_sccp COMMAND test_lir_sccp)
add_test(NAME test_lir_sccp_faults COMMAND test_lir_sccp_faults)
add_test(NAME test_lir_c COMMAND test_lir_c)
add_test(NAME test_lir_c_faults COMMAND test_lir_c_faults)
add_test(NAME lir_c_value_types COMMAND test_lir_c_value_types)
set_tests_properties(lir_c_value_types PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
add_test(NAME lir_c_value_transfers COMMAND test_lir_c_value_transfers)
set_tests_properties(lir_c_value_transfers PROPERTIES LABELS "unit;lir;ownership" TIMEOUT 30)
if(MSVC)
    set(lir_c_provider_kind msvc)
else()
    set(lir_c_provider_kind gnu)
endif()
set(lir_c_native_options ${XRAY_NATIVE_TEST_SANITIZERS})
set(lir_c_transfer_options ${lir_c_native_options})
if(ENABLE_ASAN AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_LINKER MATCHES "lld-link")
    list(APPEND lir_c_transfer_options --lld-no-tail-merge)
endif()
add_test(NAME lir_c_value_transfers_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_c_value_transfers_native.py"
    --driver $<TARGET_FILE:test_lir_c_value_transfers>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/value-transfers" ${lir_c_transfer_options})
set_tests_properties(lir_c_value_transfers_native PROPERTIES LABELS "unit;lir;native;ownership" TIMEOUT 30)
set(lir_c_managed_strings_options ${lir_c_transfer_options})
if(ENABLE_TSAN)
    list(APPEND lir_c_managed_strings_options --tsan)
endif()
add_test(NAME lir_c_managed_strings_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_c_managed_strings_native.py"
    --driver $<TARGET_FILE:lir_c_run> --faults $<TARGET_FILE:test_lir_c_faults>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/managed-strings" ${lir_c_managed_strings_options})
set_tests_properties(lir_c_managed_strings_native PROPERTIES LABELS "unit;lir;native;ownership" TIMEOUT 30)
add_test(NAME lir_pipe_family_shapes COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/test_pipe_family_shapes.py"
    --xray $<TARGET_FILE:xray> --family "${PROJECT_SOURCE_DIR}/bench/perf-families/pipe"
    --work "${CMAKE_CURRENT_BINARY_DIR}/pipe-family")
set_tests_properties(lir_pipe_family_shapes PROPERTIES LABELS "lir;native;ownership" TIMEOUT 300 PROCESSORS 2)
add_test(NAME lir_step_call_shapes COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/test_step_call_shapes.py"
    --xray $<TARGET_FILE:xray> --work "${CMAKE_CURRENT_BINARY_DIR}/step-calls")
set_tests_properties(lir_step_call_shapes PROPERTIES LABELS "lir;native" TIMEOUT 120)
add_test(NAME lir_c_value_types_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_c_value_types_native.py"
    --driver $<TARGET_FILE:test_lir_c_value_types>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --work "${CMAKE_CURRENT_BINARY_DIR}/value-types")
set_tests_properties(lir_c_value_types_native PROPERTIES LABELS "unit;lir;native" TIMEOUT 30)
set(lir_c_native_command ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_c_native.py")
if(TARGET xray_stdlib_scalar_export)
    set(stdlib_export_sanitizers ${XRAY_NATIVE_TEST_SANITIZERS})
    set(stdlib_export_interface)
    if(XRAY_STDLIB_CHECKED_INTERFACE_C)
        list(APPEND stdlib_export_interface --interface "${XRAY_STDLIB_CHECKED_INTERFACE_C}"
            --bytecode $<TARGET_FILE:test_lir_math_archive>)
    endif()
    if(ENABLE_TSAN)
        list(APPEND stdlib_export_sanitizers --tsan)
    endif()
    set(lir_c_native_command ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_stdlib_scalar_export.py"
        --producer $<TARGET_FILE:xray_stdlib_scalar_producer>
        --xray $<TARGET_FILE:xray>
        --archive $<TARGET_FILE:xray_stdlib_scalar_export>
        --generated "${XRAY_STDLIB_SCALAR_EXPORT_C}"
        ${stdlib_export_interface} --internal-include "${PROJECT_SOURCE_DIR}/src"
        --stdlib "${PROJECT_SOURCE_DIR}/stdlib"
        --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
        --msvc-runtime "$<TARGET_GENEX_EVAL:xray_stdlib_scalar_export,$<TARGET_PROPERTY:xray_stdlib_scalar_export,MSVC_RUNTIME_LIBRARY>>"
        --work "${CMAKE_CURRENT_BINARY_DIR}/native" ${stdlib_export_sanitizers}
        -- ${lir_c_native_command})
endif()
add_test(NAME test_lir_c_native COMMAND ${lir_c_native_command}
    --driver $<TARGET_FILE:test_lir_c> --faults $<TARGET_FILE:test_lir_c_faults>
    --source-driver $<TARGET_FILE:lir_c_run> --binary $<TARGET_FILE:xray>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --work "${CMAKE_CURRENT_BINARY_DIR}/native" ${lir_c_native_options})
set_tests_properties(test_lir_c_native PROPERTIES LABELS "unit;lir;native" TIMEOUT 120)
set(lir_array_native_options ${lir_c_native_options})
if(ENABLE_ASAN AND NOT MSVC AND CMAKE_C_COMPILER_ID MATCHES "^(Apple)?Clang$")
    # Keep symbolized sanitizer locations without full debug records for spill fixtures.
    list(APPEND lir_array_native_options --line-tables-only)
endif()
set(lir_native_compile_processors 1)
if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "MSVC" AND CMAKE_BUILD_TYPE STREQUAL "Release"
   AND NOT (ENABLE_ASAN OR ENABLE_UBSAN OR ENABLE_TSAN OR ENABLE_MSAN OR ENABLE_SANITIZERS))
    set(lir_native_compile_processors 2)
    list(APPEND lir_array_native_options --jobs ${lir_native_compile_processors})
endif()
add_test(NAME test_lir_array_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_array_native.py"
    --driver $<TARGET_FILE:test_lir_array> --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/array-native" ${lir_array_native_options})
set_tests_properties(test_lir_array_native PROPERTIES LABELS "unit;lir;native;ownership" TIMEOUT 120 PROCESSORS ${lir_native_compile_processors})
add_test(NAME test_lir_c_runtime COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_c_runtime.py"
    --driver $<TARGET_FILE:lir_c_run> --fixture-driver $<TARGET_FILE:test_lir_c>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/runtime" ${lir_c_native_options})
set_tests_properties(test_lir_c_runtime PROPERTIES LABELS "unit;lir;native" TIMEOUT 120)
set(lir_host_loop_options ${lir_c_transfer_options})
if(ENABLE_TSAN)
    list(APPEND lir_host_loop_options --tsan)
endif()
add_test(NAME test_lir_host_loop COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_host_loop.py"
    --c-driver $<TARGET_FILE:lir_c_run> --vm-driver $<TARGET_FILE:lir_vm_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/host-loop" ${lir_host_loop_options})
set_tests_properties(test_lir_host_loop PROPERTIES LABELS "unit;lir;vm;native;coroutine" TIMEOUT 90)
add_test(NAME test_lir_divrem COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_divrem.py"
    --driver $<TARGET_FILE:lir_c_run> --vm-driver $<TARGET_FILE:lir_vm_run> --fixture-driver $<TARGET_FILE:test_lir_c>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/divrem" ${lir_c_native_options})
set_tests_properties(test_lir_divrem PROPERTIES LABELS "unit;lir;native" TIMEOUT 120)
add_test(NAME test_lir_test_role_startup COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_test_role_startup.py"
    --driver $<TARGET_FILE:lir_c_run> --vm-driver $<TARGET_FILE:lir_vm_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/test-role" ${lir_c_native_options})
set_tests_properties(test_lir_test_role_startup PROPERTIES LABELS "unit;lir;vm;native;test-role" TIMEOUT 120)
set(lir_test_suite_args
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    ${lir_c_native_options})
set(XRAY_LIR_TEST_SUITE_ARGS "${lir_test_suite_args}" PARENT_SCOPE)
add_test(NAME test_lir_test_suite_catalog COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_test_suite_catalog.py"
    --vm-driver $<TARGET_FILE:lir_test_suite_vm>
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/test-suite" ${lir_test_suite_args})
set_tests_properties(test_lir_test_suite_catalog PROPERTIES LABELS "unit;lir;vm;native;test-role" TIMEOUT 120)
add_test(NAME test_lir_json_regression_catalogs COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_test_suite_catalog.py" --migrated-json
    --vm-driver $<TARGET_FILE:lir_test_suite_vm>
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/json-regression-catalogs" ${lir_test_suite_args})
set_tests_properties(test_lir_json_regression_catalogs PROPERTIES LABELS "unit;lir;vm;native;test-role" TIMEOUT 180)
set(lir_test_deadline_args ${lir_test_suite_args})
if(ENABLE_TSAN)
    list(APPEND lir_test_deadline_args --tsan)
endif()
add_test(NAME test_lir_written_library COMMAND test_lir_written_library
    "${CMAKE_CURRENT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/stdlib")
set_tests_properties(test_lir_written_library PROPERTIES LABELS "unit;lir;vm" TIMEOUT 60)
add_test(NAME test_lir_test_deadline COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_test_deadline.py" --driver $<TARGET_FILE:test_lir_test_deadline>
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/test-deadline" ${lir_test_deadline_args})
set_tests_properties(test_lir_test_deadline PROPERTIES LABELS "unit;lir;vm;native;test-role" TIMEOUT 120)
foreach(catalog_group IN ITEMS root record_map_calls ordinary_bool_map ordinary_f64_map json_read json_read_require json_read_required_classes
        json_f64_matrix_path json_bool_matrix_path json_string_matrix
        json_lexical_record_map json_parse json_parse_with_rest json_throwing_callbacks
        json_generic_lexical_record_map
        json_generic_lexical_nullable_record_map
        json_nested_lexical_record_map
        json_nested_array_parse json_lexical_nested_array_field json_indexed_nested_array_field
        json_lexical_scalar_map_array
        json_indexed_record_map_field json_indexed_float_map_field json_indexed_scalar_matrix_field
        json_generic_decode json_generic_collections json_float_map_parse json_nullable_scalar_array_parse
        json_class_array_parse json_class_array_decode json_class_array_path json_generic_class_array json_generic_lexical_class_array_fields
        json_generic_class_array_third_module json_generic_class_array_materialized json_generic_class_array_materialized_third_module
        json_generic_nullable_materialized
        json_generic_optional_record_materialized json_generic_imported_record_materialized
        json_generic_object_targets json_nullable_nominal_invoke json_materialized_record_array json_materialized_record_map
        json_materialized_bool_map json_materialized_f64_map
        json_generic_materialized_record_map
        json_materialized_nested_array json_materialized_scalar_map_array
        json_materialized_nested_array_field
        json_generic_encode json_generic_union_encode json_generic_float_map_union_encode
        json_generic_text_integer_map_union_encode json_generic_named_record_map_union_encode
        json_generic_named_record_union_encode json_generic_object_union_encode
        json_generic_numeric_array_union_encode json_generic_nested_array_union_encode
        json_generic_nested_float_array_encode json_generic_nested_bool_array_encode
        json_generic_record_encode json_generic_class_encode
        json_write json_encode json_merge json_generic_merge
        json_class json_class_forwarder json_lexical_reader_authority json_named_struct_array json_generic_rest
        json_generic_readonly_f64_map_class_rest json_generic_readonly_bool_map_class_rest
        json_generic_nullable_lexical json_generic_record_array json_lexical_nested_record_array
        json_lexical_scalar_matrix_fields json_lexical_record_third_module
        json_generic_nested_integer_array json_generic_nested_scalar_array json_generic_nullable_nested_integer_array
        json_generic_materialized_nested_integer_array json_generic_materialized_nested_scalar_array
        json_public json_public_parse json_public_records json_public_classes json_public_class_defaults
        json_public_encode
        json_public_aggregate_encode json_public_write)
    set(catalog_native_build_options)
    if((MSVC AND catalog_group MATCHES "^json_(read_require|materialized_record_array|generic_union_encode|public)$") OR
            (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
             ((CMAKE_C_COMPILER_ID STREQUAL "GNU" AND
               catalog_group MATCHES "^json_(read_require|materialized_record_(array|map)|public_(records|classes))$") OR
              (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$" AND
               catalog_group MATCHES "^json_(read_require|read_required_classes|materialized_record_(array|map)|public_(records|classes|class_defaults))$"))))
        # Time C compilation separately from the Xray product commands.
        set(catalog_native_build_options --host-c-compile-timeout 60)
    endif()
    add_test(NAME test_lir_catalog_${catalog_group} COMMAND ${XRAY_PYTHON} -X utf8
        "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_catalog_root.py"
        --driver $<TARGET_FILE:lir_catalog_root_driver> --binary $<TARGET_FILE:xray>
        --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
        --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
        --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
        --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/catalog-root" --group "${catalog_group}" ${lir_c_native_options} ${catalog_native_build_options})
    # Each command keeps its own watchdog. The aggregate allows for sequential
    # host builds, including all 14 parse-with-rest programs on macOS.
    set(catalog_timeout 120)
    if((WIN32 AND NOT catalog_group STREQUAL "root") OR
            (CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND catalog_group STREQUAL "json_parse_with_rest"))
        set(catalog_timeout 240)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
            (catalog_group MATCHES "^json_read($|_)" OR catalog_group STREQUAL "json_public_records" OR
             catalog_group STREQUAL "json_public_classes"))
        # Each group compiles several large C translation units. On two-slot
        # Linux runners, leave both slots available and budget the full group.
        set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES PROCESSORS 2)
        set(catalog_timeout 240)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND catalog_group STREQUAL "json_public_class_defaults")
        # Each class-default native fixture compiles a large generated C source.
        set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES PROCESSORS 2)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND catalog_group STREQUAL "json_public_records")
        # This group builds its warm/cold record fixtures sequentially.
        set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES PROCESSORS 2)
    endif()
    if(catalog_native_build_options)
        set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES PROCESSORS 2)
        set(catalog_timeout 240)
    endif()
    if(MSVC AND catalog_group STREQUAL "json_generic_union_encode")
        # Six sequential warm/cold fixture pairs each need about 45-49s on hosted MSVC.
        math(EXPR catalog_timeout "6 * 60")
    endif()
    if(WIN32 AND (catalog_group STREQUAL "json_read" OR catalog_group STREQUAL "json_public_classes"))
        # Cold typed readers and derived classes build large MSVC translation units.
        set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES PROCESSORS 2)
    endif()
    if(MSVC AND catalog_group STREQUAL "json_indexed_nested_array_field")
        # The sequential native builds for scalar and record rows take about 103s.
        set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES COST 103)
    endif()
    set_tests_properties(test_lir_catalog_${catalog_group} PROPERTIES
        LABELS "unit;lir;vm;native;module" TIMEOUT ${catalog_timeout})
endforeach()
add_test(NAME test_lir_owned_string COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_owned_string.py"
    --driver $<TARGET_FILE:lir_pipeline_eval> --source-driver $<TARGET_FILE:lir_c_run>
    --result-driver $<TARGET_FILE:test_lir_bytecode_source>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/owned-string"
    --jobs ${lir_native_compile_processors} ${lir_c_native_options})
set_tests_properties(test_lir_owned_string PROPERTIES LABELS "unit;lir;native;ownership"
    TIMEOUT 180 COST 140 PROCESSORS ${lir_native_compile_processors})
add_test(NAME test_lir_cli_buffer_storage COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_buffer_storage.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_buffer_storage PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 150)
add_test(NAME test_lir_cli_unsafe_fn COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_unsafe_fn.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_unsafe_fn PROPERTIES LABELS "unit;lir;vm;native" TIMEOUT 150)
add_test(NAME test_lir_cli_net_connect COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_connect.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_connect PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency" TIMEOUT 100)
add_test(NAME test_lir_cli_net_tcp_read COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_tcp_read.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_tcp_read PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency;ownership" TIMEOUT 100)
add_test(NAME test_lir_cli_net_read_into COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_read_into.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_read_into PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency;ownership" TIMEOUT 100)
add_test(NAME test_lir_cli_net_last_errno COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_last_errno.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_last_errno PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency" TIMEOUT 100)
add_test(NAME test_lir_cli_net_udp_bind COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_udp_bind.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_udp_bind PROPERTIES LABELS "unit;lir;vm;native;native-runtime;ownership" TIMEOUT 100)
foreach(family IN ITEMS 4 6)
    add_test(NAME test_lir_cli_net_udp_receive_ipv${family} COMMAND ${XRAY_PYTHON}
        "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_udp_receive.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" ${family})
    set_tests_properties(test_lir_cli_net_udp_receive_ipv${family} PROPERTIES LABELS "unit;lir;vm;native;native-runtime;ownership" TIMEOUT 100)
endforeach()
add_test(NAME test_lir_cli_net_tcp_write COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_tcp_write.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_tcp_write PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency;ownership" TIMEOUT 100)
add_test(NAME test_lir_cli_net_tcp_shutdown COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_tcp_shutdown.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_tcp_shutdown PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency" TIMEOUT 75)
add_test(NAME test_lir_cli_net_accept COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_accept.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_net_accept PROPERTIES LABELS "unit;lir;vm;native;native-runtime;concurrency" TIMEOUT 100)
add_test(NAME test_lir_cli_net_task_transfer
    COMMAND ${XRAY_PYTHON} -X utf8 ${PROJECT_SOURCE_DIR}/tests/cli/run_net_task_transfer.py
        --binary $<TARGET_FILE:xray> --root ${PROJECT_SOURCE_DIR}
        --compiler "${CMAKE_C_COMPILER}"
        --output ${PROJECT_BINARY_DIR}/lir-cli-net-task-transfer)
set_tests_properties(test_lir_cli_net_task_transfer PROPERTIES TIMEOUT 480 PROCESSORS 2
    LABELS "cli;lir;native;concurrency;ownership;net")
add_test(NAME test_lir_cli_http2_duplex COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_http2_duplex.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_http2_duplex PROPERTIES TIMEOUT 100 LABELS "lir;vm;native;net")
add_test(NAME test_lir_cli_cluster_peers COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_cluster_peers.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_cluster_peers PROPERTIES TIMEOUT 200 LABELS "lir;vm;native;net")
add_test(NAME test_lir_cli_http2_frames COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_http2_frames.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_http2_frames PROPERTIES TIMEOUT 200 LABELS "lir;vm;native;net")
add_test(NAME test_lir_cli_http1_exchange COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_http1_exchange.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_http1_exchange PROPERTIES TIMEOUT 200 LABELS "lir;vm;native;net")
add_test(NAME test_lir_cli_ws_frames COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_ws_frames.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_ws_frames PROPERTIES TIMEOUT 200 LABELS "lir;vm;native;net")
if(TARGET xray_native_tls_sdk)
    set(tls_identity_driver $<TARGET_FILE:test_os_tls_client>)
    add_test(NAME test_lir_cli_http2_request COMMAND ${XRAY_PYTHON}
        "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_http2_request.py"
        $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" ${tls_identity_driver})
    set_tests_properties(test_lir_cli_http2_request PROPERTIES TIMEOUT 150 LABELS "lir;vm;native;tls;concurrency;ownership")
    add_test(NAME test_lir_cli_net_tls_transfer COMMAND ${XRAY_PYTHON}
        "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_tls_transfer.py"
        $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" ${tls_identity_driver})
    set_tests_properties(test_lir_cli_net_tls_transfer PROPERTIES TIMEOUT 90 LABELS "lir;vm;native;tls;concurrency")
    add_test(NAME test_lir_cli_net_tls_server_context COMMAND ${XRAY_PYTHON}
        "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_tls_server_context.py"
        $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" ${tls_identity_driver})
    set_tests_properties(test_lir_cli_net_tls_server_context PROPERTIES TIMEOUT 90 LABELS "lir;vm;native;tls;ownership;concurrency")
endif()
add_test(NAME test_lir_cli_net_tls_checked COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_net_tls_checked.py"
    $<TARGET_FILE:test_lir_net_tls_checked> $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" ${tls_identity_driver})
set_tests_properties(test_lir_cli_net_tls_checked PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 60)
add_test(NAME test_lir_cli_sync_slot COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_sync_slot.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_sync_slot PROPERTIES LABELS "lir;vm;native;ownership;concurrency" TIMEOUT 60)
add_test(NAME test_lir_cli_type_reexports COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_type_reexports.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_type_reexports PROPERTIES LABELS "lir;hir;vm;native;module" TIMEOUT 90)
add_test(NAME test_lir_cli_dependency_edits COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_dependency_edits.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_dependency_edits PROPERTIES LABELS "lir;cli;vm;native;module" TIMEOUT 90)
set(stdlib_products "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_stdlib_products.py")
add_test(NAME test_lir_cli_record_array_products COMMAND ${XRAY_PYTHON} "${stdlib_products}"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" record_arrays)
set_tests_properties(test_lir_cli_record_array_products PROPERTIES LABELS "lir;vm;native;stdlib;ownership" TIMEOUT 90)
add_test(NAME test_lir_cli_sync_products COMMAND ${XRAY_PYTHON} "${stdlib_products}"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" sync)
set_tests_properties(test_lir_cli_sync_products PROPERTIES LABELS "lir;vm;native;concurrency" TIMEOUT 90)
add_test(NAME test_lir_cli_parallel_batches COMMAND ${XRAY_PYTHON} "${stdlib_products}"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" parallel)
set_tests_properties(test_lir_cli_parallel_batches PROPERTIES LABELS "lir;vm;native;concurrency" TIMEOUT 90)
add_test(NAME test_lir_cli_sys_products COMMAND ${XRAY_PYTHON} "${stdlib_products}"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" sys)
set_tests_properties(test_lir_cli_sys_products PROPERTIES LABELS "lir;vm;native;stdlib;concurrency" TIMEOUT 90)
add_test(NAME test_lir_cli_stdlib_products COMMAND ${XRAY_PYTHON} "${stdlib_products}"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" portable)
set_tests_properties(test_lir_cli_stdlib_products PROPERTIES LABELS "lir;vm;native;stdlib" TIMEOUT 180)
# TOML and XML import io even when the original case only parses text.
if(XR_STDLIB_FULL OR (XR_STDLIB_DATA AND XR_STDLIB_FILESYSTEM))
    add_test(NAME test_lir_cli_embedded_formats COMMAND ${XRAY_PYTHON} "${stdlib_products}"
        $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" embedded_formats)
    set_tests_properties(test_lir_cli_embedded_formats PROPERTIES LABELS "lir;vm;native;stdlib;embed" TIMEOUT 120)
endif()
add_test(NAME test_lir_cli_standard_streams COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_standard_streams.py"
    $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_standard_streams PROPERTIES LABELS "lir;vm;native;stdlib;host" TIMEOUT 120)
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR
   (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND XR_XIR_POSIX_SDK_ARCHITECTURE))
    add_test(NAME test_lir_cli_io_path_products COMMAND ${XRAY_PYTHON} "${stdlib_products}"
        $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}" temp)
    set_tests_properties(test_lir_cli_io_path_products PROPERTIES LABELS "lir;vm;native;stdlib;host" TIMEOUT 90)
endif()
add_test(NAME lir_class_union_is COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_class_union_is.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/class-union-is" ${lir_c_native_options})
set_tests_properties(lir_class_union_is PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_unused_inline_array_field COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/unused-inline-array-field.xr --expect "7"
    --c-absent "xrt_native_array_inline_create"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/unused-inline-array-field" ${lir_c_native_options})
set_tests_properties(lir_unused_inline_array_field PROPERTIES LABELS "unit;lir;vm;native" TIMEOUT 120)
add_test(NAME lir_class_field_edits COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/class-field-edits.xr --expect "4"
    --c-contains "xrt_array_field_set(,xrt_array_field_push(,xrt_native_array_update_field("
    --c-absent "xrl_cell_,xrt_native_array_held_update_owner("
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/class-field-edits" ${lir_c_native_options})
set_tests_properties(lir_class_field_edits PROPERTIES LABELS "unit;lir;vm;native" TIMEOUT 120)
add_test(NAME lir_sum_types COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/sum-types.xr --expect "0,1,2,9,16,0,25,0"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-types" ${lir_c_native_options})
set_tests_properties(lir_sum_types PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_suspending_array_ref COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/suspending-array-ref.xr
    --expect "14,3 1 3 2,30,a0 b1 a2 b3 a4 b5,14,3 1 3 2"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/suspending-array-ref" ${lir_c_native_options})
set_tests_properties(lir_suspending_array_ref PROPERTIES LABELS "unit;lir;vm;native;coroutine;ownership" TIMEOUT 180)
add_test(NAME lir_sum_solo COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/sum-solo.xr --expect "41,42"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-solo" ${lir_c_native_options})
set_tests_properties(lir_sum_solo PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_payloadless_enum_tuple COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/payloadless-enum-tuple.xr --expect "true,雪!,true,true,712,false,猫!,true,true,712,雪!,true"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/payloadless-enum-tuple" ${lir_c_native_options})
set_tests_properties(lir_payloadless_enum_tuple PROPERTIES LABELS "unit;lir;vm;native" TIMEOUT 120)
add_test(NAME lir_scalar_enum_array COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/scalar-enum-array.xr --expect "4,2,empty,-7,true,513,2.5,17,false"
    --c-contains "xrt_native_array_inline_aggregate_append"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/scalar-enum-array" ${lir_c_native_options})
set_tests_properties(lir_scalar_enum_array PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_string_enum_array COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/string-enum-array.xr
    --expect "5,2,empty,entry-17-雪,true,entry-21-雪,false,34,entry-0-雪,true,entry-99-雪,true,,false"
    --c-contains "xrt_native_array_inline_aggregate_append"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/string-enum-array" ${lir_c_native_options})
set_tests_properties(lir_string_enum_array PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_array_enum_array COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/array-enum-array.xr --expect "4,2,empty,2,3,5,2,8,13,2,1,2"
    --c-contains "xrt_native_array_inline_aggregate_append"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/array-enum-array" ${lir_c_native_options})
set_tests_properties(lir_array_enum_array PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_enum_array COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-enum-array.xr --expect "27,52"
    --c-contains "xrt_native_array_inline_aggregate_append"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-enum-array" ${lir_c_native_options})
set_tests_properties(lir_recursive_enum_array PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_enum_class_leaf COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-enum-class-leaf.xr --expect "1,nested-owned,2,nested-owned,latest-owned"
    --c-contains "xrt_native_array_inline_aggregate_append"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-enum-class-leaf" ${lir_c_native_options})
set_tests_properties(lir_recursive_enum_class_leaf PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_enum_class_array COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/enum-class-array.xr
    --expect "17,module,2,local-changed,23,4,local-changed,23,empty,local-last,17,module,empty"
    --c-contains "xrt_native_array_inline_aggregate_append,xrt_module_copy"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/enum-class-array" ${lir_c_native_options})
set_tests_properties(lir_enum_class_array PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_enum_class_array COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-enum-class-array.xr --expect "2,2,1,first,1,first:first-owned,2,first,1,first:first-owned,second,1,second:second-owned"
    --c-contains "xrt_native_array_inline_aggregate_append"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-enum-class-array" ${lir_c_native_options})
set_tests_properties(lir_recursive_enum_class_array PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_enum_state COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-enum-state.xr --expect "first,first,second,third"
    --c-contains "xrt_module_copy"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-enum-state" ${lir_c_native_options})
set_tests_properties(lir_recursive_enum_state PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_nullable_class COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-nullable-class.xr --expect "absent,1,first-owned,second-owned,absent,1,first-owned"
    --c-contains "xrt_native_class_create"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-nullable-class" ${lir_c_native_options})
set_tests_properties(lir_recursive_nullable_class PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_array_class COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-array-class.xr --expect "1,2,2,inside-owned,snapshot"
    --c-contains "xrt_native_class_create"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-array-class" ${lir_c_native_options})
set_tests_properties(lir_recursive_array_class PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_recursive_array_class_backedge COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/recursive-array-class-backedge.xr
    --refuse "class without a proven acyclic allocation layout"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/recursive-array-class-backedge" ${lir_c_native_options})
set_tests_properties(lir_recursive_array_class_backedge PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
add_test(NAME lir_payloaded_enum_tuple COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/payloaded-enum-tuple.xr --expect "true,雪,normal"
    --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/payloaded-enum-tuple" ${lir_c_native_options})
set_tests_properties(lir_payloaded_enum_tuple PROPERTIES LABELS "unit;lir;vm;native" TIMEOUT 120)
add_test(NAME lir_sum_layout COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/sum-layout.xr --expect "7,8,9,10,23,26,-1"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-layout" ${lir_c_native_options})
set_tests_properties(lir_sum_layout PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_sum_u16 COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/sum-carrier-gate.xr --expect "0"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-u16" ${lir_c_native_options})
set_tests_properties(lir_sum_u16 PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_sum_carrier_gate COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/sum-no-carrier.xr
    --refuse "enum payload field type is not supported by LIR lowering yet"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-carrier-gate" ${lir_c_native_options})
set_tests_properties(lir_sum_carrier_gate PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
# A ref parameter names the caller's place. The owners program appends 200000
# times through such a parameter, so a copy of the backing at each call would
# exceed the command budget.
set(lir_value_record-scalar-widths "-128 65535 -2147483648 4294967295 18446744073709551615 1.5 255 -32768 true z -1,127 0 2147483647 0 0 3.0 0 32767 true z -1,-1 11 6 8 70,-65537 65535 255 4")
set(lir_value_value-ref-parameters "2 2.5 1 1.5,12 6 true 12,20 10 10,big 21 99 2 true 21,small false 7.0,17 17,0 0.5 2,21 0.5,2 65535 false,3 65535 false,4 0 true,true 4 four")
set(lir_value_value-ref-owners "3 30 n4 44,4 4 3 1,2 gb gbk3k2k1. 5,2 1 2,2 1 a 1,0 2 12,1 3 12,3 3 13,1 a,4 4 2 1,0 1 7,0 3,1 0 x,x1-0 2 1,x1-2 2 1,x1k2k1. x,200000")
set(lir_value_value-ref-cleanup "done 1,1 1,0 1 10 p,1 11 110 p1,2 2 1140 p12,1144 p12.. 0 p,1 7 1 2 0")
set(lir_value_value-ref-suspends "2")
set(lir_value_value-ref-throws "2")
foreach(program IN ITEMS record-scalar-widths value-ref-parameters value-ref-owners value-ref-cleanup
        value-ref-suspends value-ref-throws)
    string(REPLACE "-" "_" case "lir_${program}")
    add_test(NAME ${case} COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
        --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
        --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
        --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
        --program tests/lir/programs/${program}.xr --expect "${lir_value_${program}}" --command-timeout 30
        --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
        --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/${program}" ${lir_c_native_options})
    set_tests_properties(${case} PROPERTIES LABELS "unit;lir;vm;native;ownership" TIMEOUT 120)
endforeach()
set(program value-ref-capture-reject)
add_test(NAME lir_value_ref_capture_reject COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/${program}.xr --refuse "captured binding without a reference carrier" --command-timeout 30
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/${program}" ${lir_c_native_options})
set_tests_properties(lir_value_ref_capture_reject PROPERTIES LABELS "unit;lir;vm;native" TIMEOUT 120)
add_test(NAME test_lir_cli_value_refs COMMAND ${XRAY_PYTHON}
    "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_cli_value_refs.py" $<TARGET_FILE:xray> "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_lir_cli_value_refs PROPERTIES LABELS "lir;cli;vm;native" TIMEOUT 120)
add_test(NAME lir_sum_tag_width COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_tag_width.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --variants 257
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-tag-width" ${lir_c_native_options})
set_tests_properties(lir_sum_tag_width PROPERTIES LABELS "unit;lir;native" TIMEOUT 300)
# The four-byte tag needs more than 65536 variants, which is a slow program in a
# Debug sanitizer build, so it gets its own lane with a matching command budget.
add_test(NAME lir_sum_tag_width_wide COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_tag_width.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --variants 65537 --command-timeout 1800
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-tag-width-wide" ${lir_c_native_options})
set_tests_properties(lir_sum_tag_width_wide PROPERTIES LABELS "unit;lir;native" TIMEOUT 3600)
add_test(NAME lir_enum_variant_duplicate COMMAND ${XRAY_PYTHON} -c [=[
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary, source, stdlib = sys.argv[1:]
environment = dict(os.environ, XRAY_STDLIB_PATH=stdlib, NO_COLOR="1")
with tempfile.TemporaryDirectory(prefix="enum-variant-duplicate-") as work:
    generated = Path(work) / "invalid.c"
    vm = subprocess.run([binary, "run", source], cwd=work, env=environment,
                        capture_output=True, timeout=30)
    native = subprocess.run([binary, "build", "--c-only", "-o", str(generated), source],
                            cwd=work, env=environment, capture_output=True, timeout=30)
    assert (vm.returncode, vm.stdout) == (1, b""), vm
    assert (native.returncode, native.stdout) == (1, b""), native
    assert vm.stderr == native.stderr, (vm.stderr, native.stderr)
    assert b"one of these declarations uses a type in a place that does not allow it" in vm.stderr, vm.stderr
    assert not generated.exists(), generated
]=] $<TARGET_FILE:xray> "${CMAKE_CURRENT_SOURCE_DIR}/programs/enum_variant_duplicate.xr"
    "${PROJECT_SOURCE_DIR}/stdlib")
set_tests_properties(lir_enum_variant_duplicate PROPERTIES LABELS "unit;lir;native" TIMEOUT 120)
# A data union is a compiler-synthesized enum: same-member-set identity,
# same-family members, aliases, and the `is`/`match` variant tests. Every case
# runs through the register VM and the generated native C program.
add_test(NAME lir_union_same_family COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-same-family.xr --expect "i16,i32,f32,f64,1.5,1.5,2.5,0.0"
    --c-contains "UINT64_C(1069547520),UINT64_C(1075838976)" --c-absent "(float)UINT64_C(0)"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-same-family" ${lir_c_native_options})
set_tests_properties(lir_union_same_family PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_i8_i64 COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-i8-i64.xr --expect "i8,true,false,i64,false,true"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-i8-i64" ${lir_c_native_options})
set_tests_properties(lir_union_i8_i64 PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_identity COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-identity.xr --expect "i16,i16,i16 | i32,i16 | i32"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-identity" ${lir_c_native_options})
set_tests_properties(lir_union_identity PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_alias COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-alias.xr --expect "i16,i16,i16 | i32"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-alias" ${lir_c_native_options})
set_tests_properties(lir_union_alias PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_binding COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-binding.xr
    --expect "5,3,i64:5,f64:2.5,str:x,yes,owned!,9,3,1004"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-binding" ${lir_c_native_options})
set_tests_properties(lir_union_binding PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_narrowing COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-narrowing.xr
    --expect "int:42,str:3,4,42,3,4,i64:2,str:x,s:t,other,5,-1"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-narrowing" ${lir_c_native_options})
set_tests_properties(lir_union_narrowing PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_members COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-members.xr
    --expect "array:3,green,optional:7,optional:-1,no,15,-1"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-members" ${lir_c_native_options})
set_tests_properties(lir_union_members PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_members_managed COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-members-managed.xr
    --expect "anon:3,ada:36,map:2,none,ada,yes"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-members-managed" ${lir_c_native_options})
set_tests_properties(lir_union_members_managed PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_union_member_tuple COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/union-member-tuple.xr
    --expect "t2,flag,3,anon1,x2,34,-1"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/union-member-tuple" ${lir_c_native_options})
set_tests_properties(lir_union_member_tuple PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME lir_sum_optional_owner COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sum_types.py"
    --vm-driver $<TARGET_FILE:lir_vm_run> --source-driver $<TARGET_FILE:lir_c_run>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --program tests/lir/programs/sum-optional-owner.xr
    --expect "none,ada,anon:3,ada:36,empty"
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/sum-optional-owner" ${lir_c_native_options})
set_tests_properties(lir_sum_optional_owner PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME test_lir_pipeline_eval COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_pipeline_eval.py"
    --driver $<TARGET_FILE:lir_pipeline_eval>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --helper "${CMAKE_CURRENT_SOURCE_DIR}/programs/source-eval-helper.xr"
    --work "${CMAKE_CURRENT_BINARY_DIR}/pipeline" ${lir_c_native_options})
set_tests_properties(test_lir_pipeline_eval PROPERTIES LABELS "unit;lir;native;readiness" TIMEOUT 180)
add_test(NAME test_lir_host_stat_control COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_host_stat_control.py"
    --binary $<TARGET_FILE:xray> --driver $<TARGET_FILE:lir_host_stat_control>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/host-stat-control" ${lir_c_transfer_options})
set_tests_properties(test_lir_host_stat_control PROPERTIES LABELS "unit;lir;native;ownership" TIMEOUT 120)
set(lir_host_remove_options ${lir_c_transfer_options})
if(ENABLE_TSAN)
    list(APPEND lir_host_remove_options --tsan)
endif()
add_test(NAME test_lir_host_remove_control COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_host_remove_control.py"
    --binary $<TARGET_FILE:xray> --driver $<TARGET_FILE:lir_host_remove_control>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --source-root "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/host-remove-control" ${lir_host_remove_options})
set_tests_properties(test_lir_host_remove_control PROPERTIES LABELS "unit;lir;native;ownership" TIMEOUT 120)
add_test(NAME test_lir_rebuild_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_rebuild_native.py"
    --driver $<TARGET_FILE:test_lir_rebuild>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/rebuild" ${lir_c_native_options})
set_tests_properties(test_lir_rebuild_native PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME test_lir_sccp_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_sccp_native.py"
    --driver $<TARGET_FILE:test_lir_sccp>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/sccp" ${lir_c_native_options})
set_tests_properties(test_lir_sccp_native PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME test_lir_inline_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_inline_native.py"
    --driver $<TARGET_FILE:test_lir_inline>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/inline" ${lir_c_native_options})
set_tests_properties(test_lir_inline_native PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
add_test(NAME test_lir_carriers_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_lir_carriers_native.py"
    --driver $<TARGET_FILE:test_lir_carriers>
    --compiler "${CMAKE_C_COMPILER}" --kind "${lir_c_provider_kind}"
    --include "${PROJECT_SOURCE_DIR}/include" --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    --work "${CMAKE_CURRENT_BINARY_DIR}/carriers" ${lir_c_native_options})
set_tests_properties(test_lir_carriers_native PROPERTIES LABELS "unit;lir;native" TIMEOUT 180)
set_tests_properties(test_lir_carriers PROPERTIES LABELS "unit;lir;fast" TIMEOUT 30)
set_tests_properties(test_lir_inline test_lir_inline_faults PROPERTIES LABELS "unit;lir;fast" TIMEOUT 30)
set_tests_properties(test_lir_sccp test_lir_sccp_faults PROPERTIES LABELS "unit;lir;fast" TIMEOUT 30)
set_tests_properties(test_lir_rebuild test_lir_rebuild_faults test_lir_owner_elide PROPERTIES LABELS "unit;lir;fast" TIMEOUT 30)
add_test(NAME test_lir_allocations COMMAND test_lir_allocations)
add_test(NAME lir_block_facts_faults COMMAND test_lir_block_facts_faults)
set_tests_properties(lir_block_facts_faults PROPERTIES LABELS "unit;lir;allocation;ownership" TIMEOUT 30)
add_test(NAME test_lir_source_input COMMAND test_lir_source_input "${PROJECT_SOURCE_DIR}/stdlib")
add_test(NAME test_lir_lower COMMAND test_lir_lower "${CMAKE_CURRENT_SOURCE_DIR}/programs" "${CMAKE_CURRENT_SOURCE_DIR}/golden")
add_test(NAME test_lir_lower_allocations COMMAND test_lir_lower_allocations)
add_test(NAME test_lir_print COMMAND test_lir_print "${CMAKE_CURRENT_SOURCE_DIR}/golden")
add_test(NAME test_lir_print_allocations COMMAND test_lir_print_allocations)
add_test(NAME l3_lir_allocations COMMAND test_lir_allocations_l3)
add_test(NAME l3_lir_lower_allocations COMMAND test_lir_lower_allocations_l3)
set_tests_properties(l3_lir_allocations l3_lir_lower_allocations PROPERTIES LABELS "l3;lir;allocation" TIMEOUT 30)
add_test(NAME test_lir_ownership_inventory_scope
    COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_inventory_scope.py"
        "${PROJECT_SOURCE_DIR}/scripts/check_meta_ownership.py" "${CMAKE_CURRENT_BINARY_DIR}/scratch")
set_tests_properties(test_lir_c test_lir_c_faults test_lir_core test_lir_allocations test_lir_source_input test_lir_lower
    test_lir_lower_allocations test_lir_ownership_inventory_scope test_lir_print test_lir_print_allocations
    PROPERTIES LABELS "unit;lir;fast" TIMEOUT 30)

add_subdirectory(failure_matrix)

xray_prepend_windows_asan_runtime_to_directory_tests()
