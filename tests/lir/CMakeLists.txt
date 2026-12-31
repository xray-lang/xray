xray_c_test(test_lir_core test_lir_core.c LINK xray_lir xray_lir_bytecode)
xray_c_test(test_lir_assertion test_lir_assertion.c NAME lir_assertion LINK xray_lir_bytecode
    LABELS "lir;vm" TIMEOUT 120)
xray_c_test(test_lir_state test_lir_state.c LINK xray_lir)
xray_c_test(test_lir_state_projection test_lir_state_projection.c NAME lir_state_projection
    LINK xray_lir_value_layout LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_value_layout test_lir_value_layout.c NAME lir_value_layout LINK xray_lir_value_layout
    LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_binding_homes test_lir_binding_homes.c NAME lir_binding_homes
    LINK xray_lir_value_layout LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_value_image test_lir_value_image.c NAME lir_value_image LINK xray_lir_value_layout
    LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_array test_lir_array.c LINK xray_lir_c xray_lir_bytecode)
xray_c_test(test_lir_array_faults test_lir_array_faults.c LINK xray_lir)
xray_c_test(test_lir_array_hold test_lir_array_hold.c LINK xray_lir)
xray_c_test(test_lir_consumed test_lir_consumed.c LINK xray_lir)
xray_c_test(test_lir_ownership test_lir_ownership.c LINK xray_lir_value_layout)
xray_c_test(test_lir_ownership_faults test_lir_ownership_faults.c LINK xray_lir_value_layout)
xray_c_test(test_lir_carriers test_lir_carriers.c LINK xray_lir_c xray_lir_bytecode LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_callable_bytecode test_lir_callable_bytecode.c NAME lir_callable_bytecode
    LINK xray_lir_bytecode LABELS "lir;vm" TIMEOUT 120)
xray_c_test(test_lir_inline test_lir_inline.c LINK xray_lir_c xray_lir_bytecode)
add_dependencies(test_lir_inline xray_native_runtime)
xray_c_test(test_lir_inline_faults test_lir_inline_faults.c LINK xray_lir)
xray_c_test(test_lir_sccp test_lir_sccp.c LINK xray_lir_c xray_lir_bytecode)
add_dependencies(test_lir_sccp xray_native_runtime)
xray_c_test(test_lir_sccp_faults test_lir_sccp_faults.c LINK xray_lir)
xray_c_test(test_lir_rebuild test_lir_rebuild.c LINK xray_lir_c xray_lir_bytecode)
xray_c_test(test_lir_rebuild_faults test_lir_rebuild_faults.c LINK xray_lir)
xray_c_test(test_lir_owner_elide test_lir_owner_elide.c LINK xray_lir xray_lir_bytecode)
xray_c_test(test_lir_c test_lir_c.c LINK xray_lir_c)
xray_c_test(test_lir_c_value_types test_lir_c_value_types.c NAME lir_c_value_types LINK xray_lir_c
    LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_c_value_transfers test_lir_c_value_transfers.c NAME lir_c_value_transfers
    LINK xray_lir_c LABELS "lir" TIMEOUT 120)
add_dependencies(test_lir_c xray_native_runtime)
add_executable(lir_c_run lir_c_run.c)
target_link_libraries(lir_c_run PRIVATE xray_lir_c xray_lir_lower)
add_executable(lir_test_suite_vm lir_test_suite_vm.c)
target_link_libraries(lir_test_suite_vm PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(test_lir_test_deadline test_lir_test_deadline.c)
target_link_libraries(test_lir_test_deadline PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(lir_pass_run lir_pass_run.c)
target_link_libraries(lir_pass_run PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
add_executable(lir_catalog_root_driver lir_catalog_root_driver.c)
target_link_libraries(lir_catalog_root_driver PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
xray_c_test(test_lir_written_library test_lir_written_library.c
    ARGS "${CMAKE_CURRENT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/stdlib"
    LINK xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime LABELS "lir;vm" TIMEOUT 120)
add_executable(lir_host_control lir_host_control.c)
target_link_libraries(lir_host_control PRIVATE xray_lir_lower xray_lir_bytecode xray_native_runtime)
xray_c_test(test_lir_c_faults test_lir_c_faults.c "${PROJECT_SOURCE_DIR}/src/lir/xi_cgen_verify_output.c"
    LINK xray_lir_value_layout xray_compile_resources)
xray_c_test(test_lir_source_input test_lir_source_input.c ARGS "${PROJECT_SOURCE_DIR}/stdlib"
    LINK xray_xir_source)
xray_c_test(test_lir_net_tls_checked test_lir_net_tls_checked.c
    ARGS "${PROJECT_SOURCE_DIR}/tests/fixtures/net_checked"
    "${PROJECT_SOURCE_DIR}/tests/fixtures/net_checked/handshake.xr" "${PROJECT_SOURCE_DIR}/stdlib"
    LINK xray_xir_source LABELS "lir" TIMEOUT 120)
xray_c_test(test_lir_lower test_lir_lower.c
    ARGS "${CMAKE_CURRENT_SOURCE_DIR}/programs" "${CMAKE_CURRENT_SOURCE_DIR}/golden"
    "${PROJECT_SOURCE_DIR}/tests/fixtures/lir_cli/scalar_code"
    LINK xray_lir_lower xray_lir_value_layout xray_lir_bytecode)
xray_c_test(test_lir_array_hold_source test_lir_array_hold_source.c
    LINK xray_lir_lower xray_lir_value_layout)
xray_c_test(test_lir_lower_allocations test_lir_lower_allocations.c LINK xray_lir xray_xir_source)
xray_c_test(test_lir_lower_allocations_l3 test_lir_lower_allocations_l3.c NAME l3_lir_lower_allocations
    LINK xray_lir xray_xir_source)
xray_c_test(test_lir_allocations test_lir_allocations.c "${PROJECT_SOURCE_DIR}/src/lir/xlir_verify.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_scope_error.c" "${PROJECT_SOURCE_DIR}/src/lir/xlir_part.c" LINK xray_native_registry)
xray_c_test(test_lir_allocations_l3 test_lir_allocations_l3.c "${PROJECT_SOURCE_DIR}/src/lir/xlir_verify.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_scope_error.c" "${PROJECT_SOURCE_DIR}/src/lir/xlir_part.c"
    NAME l3_lir_allocations LINK xray_native_registry)
xray_c_test(test_lir_block_facts_faults test_lir_block_facts_faults.c "${PROJECT_SOURCE_DIR}/src/lir/xlir.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xlir_scope_error.c" "${PROJECT_SOURCE_DIR}/src/lir/xlir_part.c"
    NAME lir_block_facts_faults LABELS "lir" TIMEOUT 120 LINK xray_native_registry)
xray_c_test(test_lir_print test_lir_print.c ARGS "${CMAKE_CURRENT_SOURCE_DIR}/golden" LINK xray_lir)
xray_c_test(test_lir_print_allocations test_lir_print_allocations.c LINK xray_lir)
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
foreach(target lir_c_run lir_pass_run ${lir_math_archive_driver} lir_host_control lir_test_suite_vm test_lir_test_deadline lir_catalog_root_driver)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    xray_strict_warnings(${target})
endforeach()
include("${PROJECT_SOURCE_DIR}/tests/lib/xraytest/generated_c.cmake")
# Tests that join generated C in one executable. ARGN names their drivers.
function(add_generated_c_test name script)
    add_test(NAME ${name} COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/${script}.py"
        ${XRAY_GENERATED_C_ARGS} --work "${CMAKE_CURRENT_BINARY_DIR}/output/${script}" ${ARGN})
    set_tests_properties(${name} PROPERTIES LABELS "lir;native" TIMEOUT 180 PROCESSORS 2)
endfunction()
add_generated_c_test(test_lir_c_native test_lir_c_native
    --driver $<TARGET_FILE:test_lir_c> --sccp $<TARGET_FILE:test_lir_sccp> --inline $<TARGET_FILE:test_lir_inline>
    --rebuild $<TARGET_FILE:test_lir_rebuild> --value-types $<TARGET_FILE:test_lir_c_value_types>
    --value-transfers $<TARGET_FILE:test_lir_c_value_transfers> --faults $<TARGET_FILE:test_lir_c_faults>)
add_generated_c_test(test_lir_array_native test_lir_array_native --driver $<TARGET_FILE:test_lir_array>)
add_generated_c_test(test_lir_carriers_native test_lir_carriers_native
    --driver $<TARGET_FILE:test_lir_carriers> --source-driver $<TARGET_FILE:test_lir_bytecode_source>)
add_generated_c_test(test_lir_owned_string test_lir_owned_string
    --source-driver $<TARGET_FILE:lir_c_run> --result-driver $<TARGET_FILE:test_lir_bytecode_source>
    --faults $<TARGET_FILE:test_lir_c_faults>)
add_generated_c_test(test_lir_passes test_lir_passes --driver $<TARGET_FILE:lir_pass_run>)
add_generated_c_test(test_lir_test_role_startup test_lir_test_role_startup
    --driver $<TARGET_FILE:lir_c_run> --vm-driver $<TARGET_FILE:lir_vm_run>)
add_generated_c_test(test_lir_test_suite_catalog test_lir_test_suite_catalog
    --vm-driver $<TARGET_FILE:lir_test_suite_vm>)
add_generated_c_test(test_lir_test_deadline test_lir_test_deadline --driver $<TARGET_FILE:test_lir_test_deadline>)
add_generated_c_test(test_lir_catalog_root test_lir_catalog_root --driver $<TARGET_FILE:lir_catalog_root_driver>)
add_generated_c_test(test_lir_host_control test_lir_host_control
    --xray $<TARGET_FILE:xray> --driver $<TARGET_FILE:lir_host_control>
    --c-driver $<TARGET_FILE:lir_c_run> --vm-driver $<TARGET_FILE:lir_vm_run>)
add_generated_c_test(test_lir_native_shapes test_lir_native_shapes --xray $<TARGET_FILE:xray>)
if(TARGET xray_stdlib_scalar_export)
    set(stdlib_export_interface)
    if(XRAY_STDLIB_CHECKED_INTERFACE_C)
        set(stdlib_export_interface --interface "${XRAY_STDLIB_CHECKED_INTERFACE_C}"
            --bytecode $<TARGET_FILE:test_lir_math_archive>)
    endif()
    add_generated_c_test(test_stdlib_scalar_export test_stdlib_scalar_export
        --producer $<TARGET_FILE:xray_stdlib_scalar_producer> --xray $<TARGET_FILE:xray>
        --archive $<TARGET_FILE:xray_stdlib_scalar_export> --generated "${XRAY_STDLIB_SCALAR_EXPORT_C}"
        ${stdlib_export_interface})
endif()
# A TLS product gets the certificates of its peers from the driver of the TLS tests.
set(peer_identity)
if(TARGET xray_native_tls_sdk)
    set(peer_identity --identity $<TARGET_FILE:test_os_tls_client>)
endif()
xray_script_test(network_peers "lir;vm;native;concurrency" tests/peers/run_peers.py
    ARGS --binary $<TARGET_FILE:xray> --output ${PROJECT_BINARY_DIR}/peers ${peer_identity}
    TIMEOUT 240 PROCESSORS 4)
# The four-byte tag needs more than 65536 variants, which is a slow program in a
# Debug sanitizer build, so it gets its own lane with a matching command budget.
set_tests_properties(test_lir_inline test_lir_inline_faults PROPERTIES LABELS "lir" TIMEOUT 120)
set_tests_properties(test_lir_sccp test_lir_sccp_faults PROPERTIES LABELS "lir" TIMEOUT 120)
set_tests_properties(test_lir_rebuild test_lir_rebuild_faults test_lir_owner_elide PROPERTIES LABELS "lir" TIMEOUT 120)
set_tests_properties(l3_lir_allocations l3_lir_lower_allocations PROPERTIES LABELS "lir" TIMEOUT 120)
set_tests_properties(test_lir_c test_lir_c_faults test_lir_core test_lir_allocations test_lir_source_input test_lir_lower
        test_lir_lower_allocations test_lir_print test_lir_print_allocations
    PROPERTIES LABELS "lir" TIMEOUT 120)

add_subdirectory(failure_matrix)

xray_prepend_windows_asan_runtime_to_directory_tests()
