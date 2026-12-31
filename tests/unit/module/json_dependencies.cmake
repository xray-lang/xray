add_executable(json_dependency_driver "${CMAKE_CURRENT_LIST_DIR}/json_dependencies/driver.c")
target_link_libraries(json_dependency_driver PRIVATE xray_lir_c xray_lir_lower xray_lir_bytecode xray_native_runtime)
include("${PROJECT_SOURCE_DIR}/tests/lib/xraytest/generated_c.cmake")
add_test(NAME test_json_stdlib_dependencies
    COMMAND ${XRAY_PYTHON} -B -X utf8 "${CMAKE_CURRENT_LIST_DIR}/json_dependencies/verify.py"
        --driver $<TARGET_FILE:json_dependency_driver> ${XRAY_GENERATED_C_ARGS}
        --work "${CMAKE_CURRENT_BINARY_DIR}/json-dependencies")
set_tests_properties(test_json_stdlib_dependencies PROPERTIES LABELS "stdlib" TIMEOUT 180)
