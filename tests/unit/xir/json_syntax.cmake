foreach(suite IN ITEMS json_syntax json_numbers json_quote json_unquote)
    set(fixtures "${CMAKE_CURRENT_LIST_DIR}/${suite}")
    if(suite STREQUAL "json_numbers")
        list(APPEND fixtures "${CMAKE_CURRENT_LIST_DIR}/json_float_encoding")
    elseif(suite STREQUAL "json_syntax")
        list(APPEND fixtures "${CMAKE_CURRENT_LIST_DIR}/json_objects"
                             "${CMAKE_CURRENT_LIST_DIR}/json_object_fields"
                             "${CMAKE_CURRENT_LIST_DIR}/json_dynamic_document")
    endif()
    add_test(NAME test_stdlib_${suite}
        COMMAND ${XRAY_PYTHON} -B -X utf8
            "${CMAKE_CURRENT_LIST_DIR}/test_stdlib_json_module.py"
            "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}" ${fixtures})
    set_tests_properties(test_stdlib_${suite} PROPERTIES
        TIMEOUT 150 LABELS "stdlib;json;native")
endforeach()

add_test(NAME test_json_isvalid COMMAND ${XRAY_PYTHON} -B -X utf8
    "${CMAKE_CURRENT_LIST_DIR}/json_isvalid/verify.py" "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_json_isvalid PROPERTIES TIMEOUT 180 LABELS "stdlib;json;vm;native")
