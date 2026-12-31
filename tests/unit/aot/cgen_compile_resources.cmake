xray_c_test(test_cgen_compile_resources "${CMAKE_CURRENT_LIST_DIR}/test_cgen_compile_resources.c"
    "${PROJECT_SOURCE_DIR}/src/lir/xi_cgen_verify_output.c"
    LABELS "aot" TIMEOUT 120)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/check_cgen_compile_resources_ice.cmake" [=[
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef nonce)
set(dump_dir "${OUTPUT_ROOT}/cgen-ice-${nonce}")
file(MAKE_DIRECTORY "${dump_dir}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "XRAY_CGEN_ICE_DIR=${dump_dir}" "${PROGRAM}" --ice
    RESULT_VARIABLE result OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr TIMEOUT 120)
if(result STREQUAL "0" OR result STREQUAL "86")
    message(FATAL_ERROR "Malformed verification returned instead of aborting: ${result}")
endif()
if(NOT stderr MATCHES "\\[xi_cgen\\]\\[ICE\\]" OR NOT stderr MATCHES "W1_BALANCE" OR NOT stderr MATCHES "resource-fatal")
    message(FATAL_ERROR "Missing fatal diagnostic: ${result}; ${stderr}")
endif()
if(stderr MATCHES "ERROR: AddressSanitizer|runtime error:|UndefinedBehaviorSanitizer")
    message(FATAL_ERROR "Unexpected sanitizer failure before the required abort: ${stderr}")
endif()
file(GLOB dumps "${dump_dir}/xray_cgen_ice_resource_fatal_*.c")
list(LENGTH dumps count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "Expected one real source dump: ${dumps}")
endif()
list(GET dumps 0 dump)
file(READ "${dump}" contents)
if(NOT contents STREQUAL "void f(void) {\n")
    message(FATAL_ERROR "Fatal dump did not preserve all malformed input bytes")
endif()
message(STATUS "Fatal malformed child aborted and preserved complete source: ${dump}")
]=])
add_test(NAME test_cgen_compile_resources_fatal COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:test_cgen_compile_resources>"
    "-DOUTPUT_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_BINARY_DIR}/check_cgen_compile_resources_ice.cmake")
set_tests_properties(test_cgen_compile_resources_fatal PROPERTIES LABELS "aot" TIMEOUT 120)
