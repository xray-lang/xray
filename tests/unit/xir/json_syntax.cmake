add_test(NAME test_stdlib_json_syntax
    COMMAND ${XRAY_PYTHON} -B -X utf8
        "${CMAKE_CURRENT_LIST_DIR}/test_stdlib_json_syntax.py"
        "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_stdlib_json_syntax PROPERTIES
    TIMEOUT 150 LABELS "stdlib;json;native")
