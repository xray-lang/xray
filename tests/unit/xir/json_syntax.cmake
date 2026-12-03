foreach(suite IN ITEMS json_syntax json_numbers)
    add_test(NAME test_stdlib_${suite}
        COMMAND ${XRAY_PYTHON} -B -X utf8
            "${CMAKE_CURRENT_LIST_DIR}/test_stdlib_json_module.py"
            "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}" "${CMAKE_CURRENT_LIST_DIR}/${suite}")
    set_tests_properties(test_stdlib_${suite} PROPERTIES
        TIMEOUT 150 LABELS "stdlib;json;native")
endforeach()
