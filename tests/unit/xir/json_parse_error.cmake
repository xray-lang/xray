add_test(NAME test_json_parse_error
    COMMAND ${XRAY_PYTHON} -B -X utf8
        "${CMAKE_CURRENT_LIST_DIR}/json_parse_error/verify.py"
        "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_json_parse_error PROPERTIES TIMEOUT 180 LABELS "stdlib;json;native")

add_executable(test_json_parse_error_owner "${CMAKE_CURRENT_LIST_DIR}/json_parse_error/owner.c")
target_link_libraries(test_json_parse_error_owner PRIVATE xray_xir_source)
target_include_directories(test_json_parse_error_owner PRIVATE ${XRAY_COMMON_INCLUDES} ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(test_json_parse_error_owner PRIVATE XR_JSON_STDLIB_ROOT="${PROJECT_SOURCE_DIR}/stdlib")
add_test(NAME test_json_parse_error_owner COMMAND test_json_parse_error_owner)
set_tests_properties(test_json_parse_error_owner PROPERTIES TIMEOUT 30 LABELS "unit;xir;stdlib;json")
