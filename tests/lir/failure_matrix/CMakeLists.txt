# The instrumented targets are built only when requested explicitly.
# Both the VM executable and the CLI's generated guests get the same
# observer object *before* the ordinary runtime archive. Archive selection
# then leaves the uninstrumented managed/output members unextracted.
add_library(task362_observer OBJECT EXCLUDE_FROM_ALL "${CMAKE_CURRENT_LIST_DIR}/observer.c")
target_include_directories(task362_observer PRIVATE
    "$<TARGET_PROPERTY:xray_native_runtime_objects,INCLUDE_DIRECTORIES>")
target_compile_definitions(task362_observer PRIVATE
    "$<TARGET_PROPERTY:xray_native_runtime_objects,COMPILE_DEFINITIONS>")
target_compile_options(task362_observer PRIVATE
    "$<TARGET_PROPERTY:xray_native_runtime_objects,COMPILE_OPTIONS>")
set_target_properties(task362_observer PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
add_dependencies(task362_observer gen-native-type-defs gen-target-query-registry)

set(probe_include "${CMAKE_CURRENT_BINARY_DIR}/private")
string(REPLACE "XRT_NATIVE_LIBRARY_COUNT 1" "XRT_NATIVE_LIBRARY_COUNT 2"
    probe_header "${_native_link_header}")
string(REPLACE "$<TARGET_FILE:xray>" "$<TARGET_FILE:xray_task362>"
    probe_header "${probe_header}")
string(REPLACE "xrt_native_development_libraries[] = {"
    "xrt_native_development_libraries[] = {\n    \"$<TARGET_OBJECTS:task362_observer>\","
    probe_header "${probe_header}")
string(REPLACE "xrt_native_library_names[] = {"
    "xrt_native_library_names[] = {\n    \"task362_observer\","
    probe_header "${probe_header}")
file(GENERATE OUTPUT "${probe_include}/xray_native_link_paths.h" CONTENT "${probe_header}")

set(matrix_cli ${XRAY_CLI_SOURCES})
list(REMOVE_ITEM matrix_cli "${XRAY_CLI_ROOT}/xcmd_run.c")
add_executable(xray_task362 EXCLUDE_FROM_ALL ${matrix_cli}
    "${CMAKE_CURRENT_LIST_DIR}/compile.c" "${CMAKE_CURRENT_LIST_DIR}/embedded_vm.c"
    "${XRAY_CLI_ROOT}/xcli_lir_native.c" $<TARGET_OBJECTS:task362_observer>)
# These sources are compiled in this directory instead of being taken
# from the ordinary CLI and archive. Keep the archive's strict diagnostics.
set_source_files_properties("${CMAKE_CURRENT_LIST_DIR}/compile.c" "${CMAKE_CURRENT_LIST_DIR}/embedded_vm.c"
    "${XRAY_CLI_ROOT}/xcli_lir_native.c" PROPERTIES
    COMPILE_OPTIONS "$<TARGET_PROPERTY:xray_cli_lir,COMPILE_OPTIONS>")
target_include_directories(xray_task362 BEFORE PRIVATE "${probe_include}" ${XRAY_CLI_INCLUDES})
target_compile_definitions(xray_task362 PRIVATE "$<TARGET_PROPERTY:xray_cli_lir,COMPILE_DEFINITIONS>")
target_link_options(xray_task362 PRIVATE "$<TARGET_PROPERTY:xray,LINK_OPTIONS>")
target_link_libraries(xray_task362 PRIVATE "$<TARGET_PROPERTY:xray,LINK_LIBRARIES>")
set_target_properties(xray_task362 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

if(TARGET xray_native_tls_sdk)
    add_dependencies(xray_task362 xray_native_tls_sdk)
endif()

add_test(NAME test_lir_failure_matrix_driver
    COMMAND ${XRAY_PYTHON} -B -X utf8 "${CMAKE_CURRENT_LIST_DIR}/test_matrix.py")
set_tests_properties(test_lir_failure_matrix_driver PROPERTIES LABELS "unit;lir;fast" TIMEOUT 30)

add_test(NAME test_lir_step_failure_owners
    COMMAND ${XRAY_PYTHON} -B -X utf8 "${CMAKE_CURRENT_LIST_DIR}/test_step_owners.py"
        "$<TARGET_FILE:xray>")
set_tests_properties(test_lir_step_failure_owners PROPERTIES LABELS "unit;lir;ownership;fast" TIMEOUT 30)
