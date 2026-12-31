add_executable(test_register_vm ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_register_vm.c)
target_link_libraries(test_register_vm PRIVATE xray_register_vm xray_xir_scalar)
add_test(NAME register_vm COMMAND test_register_vm)
set_tests_properties(register_vm PROPERTIES LABELS "vm" TIMEOUT 120)

add_test(NAME register_vm_print COMMAND test_register_vm --print)
set_tests_properties(register_vm_print PROPERTIES
    LABELS "vm" PASS_REGULAR_EXPRESSION "-9223372036854775808 true x -0\\.0\n" TIMEOUT 120)

xray_c_test(test_register_vm_alloc ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_register_vm_alloc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/vm/register/xrbc_encode.c NAME register_vm_alloc
    INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/src LINK xray_register_vm LABELS "vm" TIMEOUT 120)

add_executable(test_lir_bytecode ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_bytecode.c)
target_link_libraries(test_lir_bytecode PRIVATE xray_lir_bytecode)
xray_c_test(test_lir_bytecode_alloc ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_bytecode_alloc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/rbc_record_push_fixture.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/rbc_task_argument_fixture.c NAME lir_bytecode_alloc
    LINK xray_register_vm xray_lir_value_layout xray_native_runtime xray_lir_lower TIMEOUT 120)
add_test(NAME lir_bytecode COMMAND test_lir_bytecode)
add_test(NAME lir_bytecode_recursive_invoke COMMAND test_lir_bytecode --recursive-invoke)
set_tests_properties(lir_bytecode_recursive_invoke PROPERTIES LABELS "vm;lir" TIMEOUT 120)
set_tests_properties(lir_bytecode lir_bytecode_alloc PROPERTIES LABELS "vm;lir" TIMEOUT 120)
# It starts one process for each allocation that it lets fail. The complete sweep
# of XRAY_EVERY_ALLOCATION=1 can take more than 30 s on a loaded Windows machine.

xray_c_test(test_rbc_code_owner ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_rbc_code_owner.c
    NAME rbc_code_owner LINK xray_register_vm xray_lir_value_layout xray_native_runtime
    LABELS "vm;lir" TIMEOUT 120)
xray_c_test(test_rbc_package_bindings ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_rbc_package_bindings.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/lir_cli/native_package/fixture.c NAME rbc_package_bindings
    LINK xray_lir_bytecode xray_lir_lower xray_source_compile LABELS "vm" TIMEOUT 120)
xray_c_test(test_rbc_raw_values ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_rbc_raw_values.c
    NAME rbc_raw_values LINK xray_lir_bytecode LABELS "vm" TIMEOUT 120)

xray_c_test(test_rbc_value_homes ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_rbc_value_homes.c
    NAME rbc_value_homes LINK xray_lir_bytecode LABELS "vm;lir" TIMEOUT 120)
xray_c_test(test_rbc_value_code ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_rbc_value_code.c
    NAME rbc_value_code LINK xray_register_vm xray_lir_value_layout xray_native_runtime
    LABELS "vm;lir" TIMEOUT 120)

add_executable(lir_vm_run ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/lir_vm_run.c)
if(XR_APPKIT_BENCHMARK)
    find_library(XR_APPKIT_FRAMEWORK AppKit REQUIRED)
    find_library(XR_CORE_FOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
    add_library(lir_appkit_loop STATIC ${CMAKE_CURRENT_SOURCE_DIR}/tests/lir/lir_appkit_loop.m)
    target_include_directories(lir_appkit_loop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_options(lir_appkit_loop PRIVATE -fobjc-arc -Wall -Wextra -Werror)
    target_link_libraries(lir_appkit_loop PUBLIC ${XR_APPKIT_FRAMEWORK} ${XR_CORE_FOUNDATION_FRAMEWORK})

    add_executable(lir_vm_appkit ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/lir_vm_run.c)
    target_compile_definitions(lir_vm_appkit PRIVATE XR_LIR_APPKIT_LOOP=1)
    target_link_libraries(lir_vm_appkit PRIVATE xray_lir_bytecode xray_lir_lower lir_appkit_loop)
    target_compile_options(lir_vm_appkit PRIVATE -Wall -Wextra -Werror -pedantic)
    set_target_properties(lir_vm_appkit PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
endif()
add_executable(test_lir_bytecode_source
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_bytecode_source.c)
target_link_libraries(test_lir_bytecode_source PRIVATE xray_lir_c)
add_executable(test_lir_vm_output
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_vm_output.c)
foreach(target lir_vm_run test_lir_bytecode_source test_lir_vm_output)
    target_link_libraries(${target} PRIVATE xray_lir_bytecode xray_lir_lower)
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    xray_strict_warnings(${target})
endforeach()
if(UNIX)
    target_link_libraries(test_lir_bytecode_source PRIVATE m)
endif()
add_test(NAME lir_vm_scalar_task_lifetime COMMAND test_lir_bytecode_source --scalar-task-lifetime)
set_tests_properties(lir_vm_scalar_task_lifetime PROPERTIES TIMEOUT 120 LABELS "vm;concurrency" ENVIRONMENT "XRAY_WORKERS=8")
add_test(NAME lir_bytecode_source COMMAND test_lir_bytecode_source)
add_test(NAME lir_vm_json_owned_capture COMMAND test_lir_bytecode_source --json-owned-capture
    ${CMAKE_CURRENT_SOURCE_DIR}/stdlib)
set_tests_properties(lir_vm_json_owned_capture PROPERTIES TIMEOUT 120 LABELS "vm;lir")
add_test(NAME lir_vm_json_taken COMMAND test_lir_bytecode_source --json-taken
    ${CMAKE_CURRENT_SOURCE_DIR}/stdlib)
set_tests_properties(lir_vm_json_taken PROPERTIES TIMEOUT 120 LABELS "vm;lir")
set(lir_native_json_dir "${CMAKE_CURRENT_BINARY_DIR}/lir-native-json")
set(lir_native_json_value "${lir_native_json_dir}/value.c")
set(lir_native_json_panic "${lir_native_json_dir}/panic.c")
add_custom_command(OUTPUT "${lir_native_json_value}" "${lir_native_json_panic}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${lir_native_json_dir}"
    COMMAND $<TARGET_FILE:test_lir_bytecode_source> --native-json-result
        "${CMAKE_CURRENT_SOURCE_DIR}/stdlib" "${lir_native_json_value}" "${lir_native_json_panic}"
    DEPENDS test_lir_bytecode_source ${XRAY_STDLIB_METADATA_SOURCES}
    VERBATIM)
set_source_files_properties("${lir_native_json_panic}" PROPERTIES COMPILE_DEFINITIONS
    "xrt_standalone_source_map=xrt_alternate_source_map;xray_lir_take_json=xray_lir_take_other_json;xray_lir_receive_json=xray_lir_receive_other_json")
xray_c_test(test_lir_native_json_result ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_native_json_host.c
    "${lir_native_json_value}" "${lir_native_json_panic}" NAME lir_native_json_result
    INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/src" LINK xray_native_runtime LABELS "native;lir" TIMEOUT 120)
add_test(NAME lir_vm_source COMMAND ${XRAY_PYTHON} -X utf8
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_vm_run.py
    --driver $<TARGET_FILE:lir_vm_run> --scratch ${CMAKE_CURRENT_BINARY_DIR}/lir-vm-source)
set_tests_properties(lir_bytecode_source lir_vm_source PROPERTIES LABELS "vm;lir" TIMEOUT 120)
add_test(NAME lir_vm_output COMMAND ${XRAY_PYTHON} -X utf8
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_lir_vm_output.py
    --client $<TARGET_FILE:test_lir_vm_output> --logs ${CMAKE_CURRENT_BINARY_DIR}/lir-vm-output)
set_tests_properties(lir_vm_output PROPERTIES LABELS "vm;lir;native-runtime" TIMEOUT 120)

add_test(NAME rbc_opcode_reads COMMAND ${XRAY_PYTHON} -X utf8
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm/test_rbc_opcode_reads.py --root ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(rbc_opcode_reads PROPERTIES LABELS "vm" TIMEOUT 120)

# Unix register tests already link the native process and pipe providers.
if(WIN32)
    add_library(vm_test_process STATIC src/os/win/proc_win.c src/os/win/pipe_win.c)
    target_include_directories(vm_test_process PRIVATE "${PROJECT_SOURCE_DIR}/src")
    foreach(target test_register_vm test_register_vm_alloc test_lir_bytecode_alloc test_rbc_code_owner test_rbc_value_code test_lir_bytecode
            test_lir_bytecode_source test_lir_array test_lir_carriers test_lir_callable_bytecode test_lir_assertion
            test_lir_native_json_result test_lir_core)
        target_link_libraries(${target} PRIVATE vm_test_process)
    endforeach()
endif()
